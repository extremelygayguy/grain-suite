#include "grain/voronoi_global.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

#include "core/color.h"
#include "core/parallel.h"

namespace grain {

namespace {

// Same encoded-luma expression the pipeline builds context planes with
// (pipeline.cpp::encodedLuma): Rec.709 weights on display-gamma values.
inline float encodedLumaPx(const float* px, int channels) {
    if (channels < 3) return px[0];
    return 0.2126f * px[0] + 0.7152f * px[1] + 0.0722f * px[2];
}

int64_t ceilDivPos(int64_t a, int64_t b) {
    return a / b + (a % b != 0 ? 1 : 0);
}

// Density + ink-presence over an ImagePlaneSource with the model params'
// tone mapping. Byte-identical math to VoronoiStipple::render's window
// density: 1-srgbToLinear(clamped luma), optional invert, gamma power.
// Reads serialise behind one mutex: RasterStore readRect pages through a
// mutable LRU cache and is not thread-safe; the store's own cache absorbs
// the locality (exactness first — a per-thread block cache can come later).
class PlaneDensity final : public DensityAccessor {
public:
    PlaneDensity(ImagePlaneSource& plane, const VoronoiStippleParams& p,
                 const VoronoiStateStore& store)
        : plane_(plane), p_(p), store_(store) {}

    double density(double gx, double gy) const override {
        const int64_t ix = static_cast<int64_t>(std::floor(gx));
        const int64_t iy = static_cast<int64_t>(std::floor(gy));
        float px[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        {
            std::lock_guard<std::mutex> lk(mu_);
            plane_.readRect(ix, iy, 1, 1, px);
        }
        const float v = std::clamp(encodedLumaPx(px, plane_.channels()), 0.0f, 1.0f);
        double d = 1.0 - srgbToLinear(v);
        if (p_.invertTone) d = 1.0 - d;
        return p_.gamma == 1.0f ? d : std::pow(d, static_cast<double>(p_.gamma));
    }

    // Legacy blankAround skipped a site whose whole 5x5 neighbourhood was
    // pure paper: encoded luma pinned at 1 (normal) or at 0 (inverted).
    // The persisted per-cell extrema answer the same question per cell;
    // the solver's blankAround folds the 5x5 neighbourhood itself.
    bool cellHasInk(CellId c) const override {
        float mn = 1.0f, mx = 0.0f;
        if (!store_.cellExtrema(c, &mn, &mx)) return false;
        return p_.invertTone ? (mx > 0.0f) : (mn < 1.0f);
    }

private:
    ImagePlaneSource& plane_;
    VoronoiStippleParams p_;
    const VoronoiStateStore& store_;
    mutable std::mutex mu_;
};

} // namespace

int64_t voronoiPaddingBound(double spacing, double maxRadius, int iterations) {
    if (!(spacing > 0.0) || !(maxRadius >= 0.0) || iterations < 0)
        throw std::invalid_argument("voronoiPaddingBound: non-positive geometry");
    // H = ceil(R + 4 + s*(n+2)*(6+0.7n)), all in double, overflow-checked
    // against int64 before the ceil.
    const double n = static_cast<double>(iterations);
    const double h = maxRadius + 4.0 + spacing * (n + 2.0) * (6.0 + 0.7 * n);
    if (!(h < static_cast<double>(std::numeric_limits<int64_t>::max())))
        throw std::invalid_argument("voronoiPaddingBound: unrepresentable");
    return static_cast<int64_t>(std::ceil(h));
}

CellDomain voronoiGlobalDomain(double spacing, int64_t imageWidth,
                               int64_t imageHeight, int64_t pad) {
    if (!(spacing >= 1.0) || imageWidth <= 0 || imageHeight <= 0 || pad < 0)
        throw std::invalid_argument("voronoiGlobalDomain: bad geometry");
    // Pixel span [-pad, W+pad) x [-pad, H+pad), in cells, plus one ring —
    // the same cover the region-local window builds around its crop.
    const double s = spacing;
    const int64_t cx0 =
        static_cast<int64_t>(std::floor(static_cast<double>(-pad) / s)) - 1;
    const int64_t cy0 =
        static_cast<int64_t>(std::floor(static_cast<double>(-pad) / s)) - 1;
    const int64_t cx1 =
        static_cast<int64_t>(std::floor(static_cast<double>(imageWidth + pad) / s)) + 1;
    const int64_t cy1 =
        static_cast<int64_t>(std::floor(static_cast<double>(imageHeight + pad) / s)) + 1;
    if (cx1 < cx0 || cy1 < cy0)
        throw std::invalid_argument("voronoiGlobalDomain: empty");
    return CellDomain{cx0, cy0, cx1, cy1};
}

VoronoiSolverParams
voronoiSolverParamsForExact(const VoronoiStippleParams& in, float resolvedMaxR) {
    VoronoiSolverParams p;
    p.seed = in.seed;
    p.spacing = std::clamp(static_cast<double>(in.spacing), 4.0, 64.0);
    p.samples = std::clamp(in.samples, 8, 96);
    p.dotScale = in.dotScale;
    p.minRadius = std::clamp(in.minRadius, 0.0f, resolvedMaxR);
    p.maxRadius = resolvedMaxR;
    p.jitter = std::clamp(in.jitter, 0.0f, 1.0f);
    p.adaptive = in.placement == VoronoiPlacement::Adaptive;
    p.hysteresis = std::clamp(in.hysteresis, 0.05f, 1.5f);
    p.hysteresisDelta = std::clamp(in.hysteresisDelta, 0.0f, 0.5f);
    // Note: iteration count and tone mapping (gamma/invert) are NOT solver
    // fields — iterations drive the schedule explicitly, and tone is folded
    // into the DensityAccessor (PlaneDensity below), exactly as the
    // solver's interface requires.
    return p;
}

void VoronoiGlobalSolution::checkMatches(const VoronoiStippleParams& p,
                                         float maxR, int64_t w,
                                         int64_t h) const {
    const VoronoiStippleParams& q = model;
    const bool same =
        p.spacing == q.spacing && p.iterations == q.iterations &&
        p.samples == q.samples && p.dotScale == q.dotScale &&
        p.minRadius == q.minRadius && p.maxRadius == q.maxRadius &&
        p.jitter == q.jitter && p.gamma == q.gamma &&
        p.invertTone == q.invertTone && p.placement == q.placement &&
        p.hysteresis == q.hysteresis &&
        p.hysteresisDelta == q.hysteresisDelta && p.inkMode == q.inkMode &&
        p.ink[0] == q.ink[0] && p.ink[1] == q.ink[1] &&
        p.ink[2] == q.ink[2] && p.paper[0] == q.paper[0] &&
        p.paper[1] == q.paper[1] && p.paper[2] == q.paper[2] &&
        p.overpaint == q.overpaint && p.seed == q.seed && maxR == resolvedMaxR &&
        w == imageWidth && h == imageHeight;
    if (!same)
        throw std::logic_error(
            "VoronoiGlobalSolution: solved for different params/seed/dimensions");
}

GlobalSolveEstimate
estimateVoronoiGlobalSolve(double spacing, double maxRadius, int iterations,
                           int64_t imageWidth, int64_t imageHeight,
                           const GlobalSolveOptions& opt) {
    const int64_t pad = voronoiPaddingBound(spacing, maxRadius, iterations);
    if (opt.pageEdge <= 0)
        throw std::invalid_argument(
            "estimateVoronoiGlobalSolve: pageEdge must be positive");
    const CellDomain dom =
        voronoiGlobalDomain(spacing, imageWidth, imageHeight, pad);
    GlobalSolveEstimate e;
    const StateStoreEstimate se =
        estimateStateStoreBytes(dom, opt.pageEdge, opt.cacheBytesPerPlane);
    e.scratchBytes = se.scratchBytes;
    // Resident while solving: the store caches, plus one peak tile-raster
    // field. Tiles are at most 1024 px on a side (the executor's hard tile
    // cap), grown by the padding on every side so every influencing home
    // cell is present.
    const uint64_t tileEdge = 1024;
    const uint64_t padU = static_cast<uint64_t>(pad);
    const uint64_t s = static_cast<uint64_t>(std::max<int64_t>(
        1, static_cast<int64_t>(std::ceil(spacing))));
    const uint64_t cellsSide = (tileEdge + 2 * padU) / s + 3;
    const uint64_t fieldCells = cellsSide * cellsSide;
    const uint64_t fieldBytes =
        fieldCells * (kStateRecordBytes + sizeof(CellRadii));
    e.residentBytes = se.residentBytes + fieldBytes;
    return e;
}

std::shared_ptr<VoronoiGlobalSolution>
solveVoronoiGlobal(const VoronoiStippleParams& params, float resolvedMaxR,
                   int64_t imageWidth, int64_t imageHeight,
                   ImagePlaneSource& plane, const GlobalSolveOptions& opt) {
    if (imageWidth <= 0 || imageHeight <= 0)
        throw std::invalid_argument("solveVoronoiGlobal: bad dimensions");
    if (plane.width() < imageWidth || plane.height() < imageHeight)
        throw std::invalid_argument(
            "solveVoronoiGlobal: context plane is smaller than the image");
    if (opt.pageEdge <= 0)
        throw std::invalid_argument("solveVoronoiGlobal: pageEdge must be positive");
    const VoronoiSolverParams sp =
        voronoiSolverParamsForExact(params, resolvedMaxR);
    // Requested generations, never the margin-capped effective count.
    const int n = std::clamp(params.iterations, 0, 12);
    const int64_t pad =
        voronoiPaddingBound(sp.spacing, sp.maxRadius, n);
    const CellDomain dom =
        voronoiGlobalDomain(sp.spacing, imageWidth, imageHeight, pad);

    StateStoreConfig cfg;
    cfg.pageEdge = opt.pageEdge;
    cfg.cacheBytesPerPlane = opt.cacheBytesPerPlane;
    cfg.backendFactory = opt.scratchBackend;
    auto store = std::make_unique<VoronoiStateStore>(dom, sp.slots(), cfg);
    store->fillInitial(sp);
    PlaneDensity dens(plane, params, *store);

    // Extrema streaming pass: one readRect per page-block of cells, then
    // per-pixel encoded luma folded into that block's cells. The block
    // pixel span maps exactly onto its cells (half-open spans), so no
    // cross-block writes and no domain clamp inside the fold; reads
    // outside the image edge-clamp in the plane (true image edges).
    const double s = sp.spacing;
    const int64_t nbx = ceilDivPos(dom.cx1 - dom.cx0 + 1, cfg.pageEdge);
    const int64_t nby = ceilDivPos(dom.cy1 - dom.cy0 + 1, cfg.pageEdge);
    const int ch = plane.channels();
    std::vector<float> px;
    std::vector<float> bmn, bmx;
    for (int64_t by = 0; by < nby; ++by) {
        for (int64_t bx = 0; bx < nbx; ++bx) {
            const int64_t cbx0 = dom.cx0 + bx * cfg.pageEdge;
            const int64_t cby0 = dom.cy0 + by * cfg.pageEdge;
            const int64_t cbx1 =
                std::min(cbx0 + cfg.pageEdge, dom.cx1 + 1);
            const int64_t cby1 =
                std::min(cby0 + cfg.pageEdge, dom.cy1 + 1);
            const int64_t bw = cbx1 - cbx0, bh = cby1 - cby0;
            const int64_t px0 = static_cast<int64_t>(
                std::floor(cbx0 * s));
            const int64_t py0 = static_cast<int64_t>(
                std::floor(cby0 * s));
            const int64_t px1 = static_cast<int64_t>(
                std::ceil(cbx1 * s));
            const int64_t py1 = static_cast<int64_t>(
                std::ceil(cby1 * s));
            const int64_t pw = px1 - px0, ph = py1 - py0;
            px.resize(static_cast<size_t>(pw) * ph * ch);
            plane.readRect(px0, py0, pw, ph, px.data());
            // Block-local extrema (blank sentinel start); one store write
            // per cell afterwards. Span-edge slivers mapping outside the
            // block are skipped: the owning neighbour block folds them.
            bmn.assign(static_cast<size_t>(bw) * bh, 1.0f);
            bmx.assign(static_cast<size_t>(bw) * bh, 0.0f);
            for (int64_t y = 0; y < ph; ++y) {
                for (int64_t x = 0; x < pw; ++x) {
                    const float* fp =
                        px.data() + (static_cast<size_t>(y) * pw + x) * ch;
                    const float v =
                        std::clamp(encodedLumaPx(fp, ch), 0.0f, 1.0f);
                    const int64_t cx = static_cast<int64_t>(
                        std::floor((px0 + x) / s));
                    const int64_t cy = static_cast<int64_t>(
                        std::floor((py0 + y) / s));
                    if (cx < cbx0 || cx >= cbx1 || cy < cby0 || cy >= cby1)
                        continue;
                    float& mn = bmn[static_cast<size_t>(cy - cby0) * bw +
                                    (cx - cbx0)];
                    float& mx = bmx[static_cast<size_t>(cy - cby0) * bw +
                                    (cx - cbx0)];
                    if (v < mn) mn = v;
                    if (v > mx) mx = v;
                }
            }
            for (int64_t cy = cby0; cy < cby1; ++cy)
                for (int64_t cx = cbx0; cx < cbx1; ++cx)
                    store->setCellExtrema(
                        {cx, cy},
                        bmn[static_cast<size_t>(cy - cby0) * bw + (cx - cbx0)],
                        bmx[static_cast<size_t>(cy - cby0) * bw + (cx - cbx0)]);
        }
    }

    // Generations: every domain cell solved from the current generation
    // and written to the next; swap only when complete. Page-blocked work
    // units on the worker pool; each cell written exactly once per pass.
    const int hw =
        static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));
    const int workers = opt.threads > 0 ? opt.threads : hw;
    const int64_t nBlocks = nbx * nby;
    auto sweep = [&](auto&& cellFn) {
        std::atomic<int64_t> next{0};
        runWorkers(workers, [&](std::stop_token) {
            std::vector<std::pair<int64_t, int64_t>> local;
            for (int64_t b = next.fetch_add(1); b < nBlocks;
                 b = next.fetch_add(1)) {
                const int64_t bx = b % nbx, by = b / nbx;
                const int64_t cbx0 = dom.cx0 + bx * cfg.pageEdge;
                const int64_t cby0 = dom.cy0 + by * cfg.pageEdge;
                const int64_t cbx1 =
                    std::min(cbx0 + cfg.pageEdge, dom.cx1 + 1);
                const int64_t cby1 =
                    std::min(cby0 + cfg.pageEdge, dom.cy1 + 1);
                for (int64_t cy = cby0; cy < cby1; ++cy)
                    for (int64_t cx = cbx0; cx < cbx1; ++cx)
                        cellFn(CellId{cx, cy});
            }
        });
    };
    for (int it = 1; it <= n; ++it) {
        sweep([&](CellId c) {
            store->writeNext(c, solveCell(sp, it, c, store->current(), dens));
        });
        store->swapGenerations();
    }
    sweep([&](CellId c) {
        store->writeRadii(
            c, finalMassForCell(sp, n, c, store->current(), dens));
    });

    auto sol = std::make_shared<VoronoiGlobalSolution>();
    sol->solver = sp;
    sol->model = params;
    sol->resolvedMaxR = resolvedMaxR;
    sol->imageWidth = imageWidth;
    sol->imageHeight = imageHeight;
    sol->domain = dom;
    sol->store = std::move(store);
    sol->iterations = n;
    sol->iterationsRun = n;
    return sol;
}

// ---- VoronoiStipple exact whole-image methods ----------------------------

GlobalSolveEstimate
VoronoiStipple::estimateGlobalSolve(int64_t w, int64_t h,
                                    const GlobalSolveOptions& opt) const {
    return estimateVoronoiGlobalSolve(p_.spacing, maxR_, p_.iterations, w, h,
                                      opt);
}

std::shared_ptr<GlobalSolution>
VoronoiStipple::solveGlobal(ImagePlaneSource& plane, int64_t w, int64_t h,
                            int /*channels*/,
                            const GlobalSolveOptions& opt) const {
    return solveVoronoiGlobal(p_, maxR_, w, h, plane, opt);
}

void VoronoiStipple::renderFromSolution(const GlobalSolution& sol,
                                        const RenderRegion& r,
                                        const float* /*lumaEnc*/,
                                        float* out) const {
    if (r.draft) { // drafts never take the global path; stay honest
        throw std::logic_error(
            "VoronoiStipple::renderFromSolution: draft regions use render()");
    }
    const auto* gs = dynamic_cast<const VoronoiGlobalSolution*>(&sol);
    if (!gs)
        throw std::logic_error(
            "VoronoiStipple::renderFromSolution: not a Voronoi solution");
    gs->checkMatches(p_, maxR_, r.imageWidth, r.imageHeight);
    const double s = gs->solver.spacing;
    const int slots = gs->solver.slots();
    // Home-cell range covering every dot that can influence the tile: the
    // tile grown by the solve padding on every side (a superset of the
    // drift + search-ring bound, hence safe), intersected with the domain.
    const int64_t pad = voronoiPaddingBound(s, maxR_, gs->iterations);
    const int64_t dcx0 = gs->domain.cx0, dcy0 = gs->domain.cy0;
    const int64_t dcx1 = gs->domain.cx1, dcy1 = gs->domain.cy1;
    const int64_t fx0 = std::max<int64_t>(
        dcx0, static_cast<int64_t>(std::floor((r.x0 - pad) / s)));
    const int64_t fy0 = std::max<int64_t>(
        dcy0, static_cast<int64_t>(std::floor((r.y0 - pad) / s)));
    const int64_t fx1 = std::min<int64_t>(
        dcx1, static_cast<int64_t>(std::floor((r.x0 + r.width - 1 + pad) / s)));
    const int64_t fy1 = std::min<int64_t>(
        dcy1, static_cast<int64_t>(std::floor((r.y0 + r.height - 1 + pad) / s)));
    if (fx1 < fx0 || fy1 < fy0)
        throw std::logic_error(
            "VoronoiStipple::renderFromSolution: tile outside the solved domain");
    WindowGeometry g{fx0, fy0, static_cast<int>(fx1 - fx0 + 1),
                     static_cast<int>(fy1 - fy0 + 1)};
    WindowSiteField field(g);
    std::vector<CellRadii> radii;
    radii.reserve(g.cellCount());
    for (int64_t cy = fy0; cy <= fy1; ++cy)
        for (int64_t cx = fx0; cx <= fx1; ++cx) {
            const CellId c{cx, cy};
            for (int sl = 0; sl < slots; ++sl)
                field.cell(c).slot[sl] = gs->store->current().site(c, sl);
            radii.push_back(gs->store->radii(c));
        }
    field.rebuildBounds(slots);
    VoronoiRasterParams rp;
    rp.spacing = s;
    rp.maxRadius = maxR_;
    rp.imageInk = p_.inkMode == VoronoiInk::Image;
    rp.ink[0] = p_.ink[0];
    rp.ink[1] = p_.ink[1];
    rp.ink[2] = p_.ink[2];
    rp.paper[0] = p_.paper[0];
    rp.paper[1] = p_.paper[1];
    rp.paper[2] = p_.paper[2];
    rp.overpaint = p_.overpaint;
    rasterizeVoronoi(rp, slots, field, radii, r, out);
}

} // namespace grain
