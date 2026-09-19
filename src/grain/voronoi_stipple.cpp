#include "grain/voronoi_stipple.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <stdexcept>
#include <vector>

#include "core/color.h"
#include "core/rng.h"
#include "gpu/voronoi_gpu.h"
#include "grain/voronoi_global.h"

namespace grain {

namespace {

constexpr double kPi = 3.14159265358979323846;
// Sampling disc radius in spacings: must reach anywhere the site's cell
// can extend.
constexpr double kSampleReach = 1.6;
// Per-iteration site movement clamp, in spacings — bounds the light cone.
// Split children are placed within the same clamp of their parent.
constexpr double kMoveClamp = 0.7;
// Data distance one iteration adds to the cone, in spacings: movement +
// sampling reach + candidate ring. Used by lumaMarginFor.
constexpr double kConePerIter = 4.5;
constexpr int kMarginCap = 2800;
// Adaptive (LBG) mode: at most this many stipples per spacing cell.
constexpr int kMaxSlots = 4;

} // namespace

VoronoiInk voronoiInkFromString(const std::string& s) {
    if (s == "fixed") return VoronoiInk::Fixed;
    if (s == "image") return VoronoiInk::Image;
    throw std::runtime_error("voronoiStipple inkMode must be fixed|image");
}

VoronoiPlacement voronoiPlacementFromString(const std::string& s) {
    if (s == "relax" || s == "lloyd") return VoronoiPlacement::Relax;
    if (s == "adaptive" || s == "lbg") return VoronoiPlacement::Adaptive;
    throw std::runtime_error(
        "voronoiStipple placement must be relax|adaptive");
}

VoronoiStipple::VoronoiStipple(VoronoiStippleParams p) : p_(std::move(p)) {
    p_.spacing = std::clamp(p_.spacing, 4.0f, 64.0f);
    p_.iterations = std::clamp(p_.iterations, 0, 12);
    p_.samples = std::clamp(p_.samples, 8, 96);
    p_.jitter = std::clamp(p_.jitter, 0.0f, 1.0f);
    p_.gamma = std::clamp(p_.gamma, 0.25f, 4.0f);
    p_.hysteresis = std::clamp(p_.hysteresis, 0.05f, 1.5f);
    p_.hysteresisDelta = std::clamp(p_.hysteresisDelta, 0.0f, 0.5f);
    // Adaptive mode needs a real size cap: splitting only fires when a
    // dot pinned at max radius still can't carry its cell's mass.
    const float autoMax = p_.placement == VoronoiPlacement::Adaptive
                              ? p_.spacing * 0.25f
                              : p_.spacing;
    maxR_ = p_.maxRadius > 0 ? p_.maxRadius : autoMax;
    // Effective iterations must fit the margin cap so the cone is always
    // fully inside the padded window (a global constant — every tile
    // resolves the same value, keeping the field pure).
    const double perIter = kConePerIter * p_.spacing;
    const double fixed = 2.0 * p_.spacing + maxR_;
    effIterations_ = std::min(
        p_.iterations,
        static_cast<int>(std::floor((kMarginCap - fixed) / perIter)));
    effIterations_ = std::max(effIterations_, 0);
}

int VoronoiStipple::lumaMarginFor(int64_t /*imageWidth*/) const {
    const double m = effIterations_ * kConePerIter * p_.spacing +
                     2.0 * p_.spacing + maxR_;
    return static_cast<int>(std::ceil(std::min(m, double(kMarginCap))));
}

voronoi::SolverParams VoronoiStipple::solverParams(bool draft,
                                                   float renderScale) const {
    // Same resolution as render(): drafts scale FULL-RES pixel units.
    const double rs =
        (draft && renderScale > 0.0f && renderScale < 1.0f) ? renderScale : 1.0;
    voronoi::SolverParams sp;
    sp.seed = p_.seed;
    sp.spacing = std::max(3.0, p_.spacing * rs);
    sp.adaptive = p_.placement == VoronoiPlacement::Adaptive;
    sp.slots = sp.adaptive ? kMaxSlots : 1;
    sp.iterations = draft ? effIterations_ : p_.iterations;
    sp.samples = p_.samples;
    sp.jitter = p_.jitter;
    sp.dotScale = p_.dotScale;
    sp.minRadius = static_cast<float>(p_.minRadius * rs);
    sp.maxRadius = static_cast<float>(maxR_ * rs);
    sp.hysteresis = p_.hysteresis;
    sp.hysteresisDelta = p_.hysteresisDelta;
    sp.gamma = p_.gamma;
    sp.invertTone = p_.invertTone;
    return sp;
}

int VoronoiStipple::rasterMarginFor(int64_t /*imageWidth*/) const {
    // Rasterisation reads colour at a covering site's position: a site
    // covers a pixel only within radius + 0.5 <= maxR + 0.5, so this much
    // context around a tile is enough.
    return static_cast<int>(std::ceil(maxR_)) + 2;
}

GlobalSolveEstimate VoronoiStipple::estimateGlobalSolve(int64_t imageWidth,
                                                        int64_t imageHeight,
                                                        const GlobalSolveOptions& opt) const {
    return voronoi::GlobalVoronoi::estimate(solverParams(), imageWidth, imageHeight, opt);
}

std::shared_ptr<const GlobalSolution> VoronoiStipple::solveGlobal(
    const LumaSource& luma, int64_t imageWidth, int64_t imageHeight,
    const GlobalSolveOptions& opt) const {
    return voronoi::GlobalVoronoi::solve(solverParams(), imageWidth, imageHeight, luma, opt);
}

void VoronoiStipple::renderFromSolution(const RenderRegion& r, const GlobalSolution& gs,
                                        float* out) const {
    const auto& sol = dynamic_cast<const voronoi::GlobalVoronoi&>(gs);
    const voronoi::SolverParams& sp = sol.params();
    const int w = r.width, h = r.height;
    const int m = r.lumaMargin;
    const int stride = r.lumaStride;
    const double s = sp.spacing;
    const float maxR = sp.maxRadius;
    const int64_t px0 = r.x0 - m, py0 = r.y0 - m; // colour-context window origin
    const int pw = w + 2 * m, ph = h + 2 * m;
    const int ring = static_cast<int>(std::ceil((maxR + 1.0) / s));

    // Final dots near this tile, straight from the solved global state
    // (never a re-solve), bucketed by position cell in the legacy order.
    const int64_t pcxMin = static_cast<int64_t>(std::floor((static_cast<double>(r.x0) + 0.5) / s));
    const int64_t pcxMax = static_cast<int64_t>(
        std::floor((static_cast<double>(r.x0 + w - 1) + 0.5) / s));
    const int64_t pcyMin = static_cast<int64_t>(std::floor((static_cast<double>(r.y0) + 0.5) / s));
    const int64_t pcyMax = static_cast<int64_t>(
        std::floor((static_cast<double>(r.y0 + h - 1) + 0.5) / s));
    const std::vector<voronoi::Dot> dots =
        sol.dotsInBuckets(pcxMin - ring, pcyMin - ring, pcxMax + ring, pcyMax + ring);
    std::map<std::pair<int64_t, int64_t>, std::vector<int32_t>> buckets; // (y, x)
    for (size_t i = 0; i < dots.size(); ++i)
        buckets[{dots[i].bucketY, dots[i].bucketX}].push_back(static_cast<int32_t>(i));

    // Rasterize: coverage with a 1px soft edge; nearest covering site
    // wins the ink color in image mode.
    const float* ctx = r.colorCtx;
    std::vector<int32_t> rcand;
    rcand.reserve(64);
    int64_t curCX = INT64_MIN, curCY = INT64_MIN;
    for (int y = 0; y < h; ++y) {
        const double gy = static_cast<double>(r.y0 + y) + 0.5;
        for (int x = 0; x < w; ++x) {
            const double gx = static_cast<double>(r.x0 + x) + 0.5;
            const int64_t pcx = static_cast<int64_t>(std::floor(gx / s));
            const int64_t pcy = static_cast<int64_t>(std::floor(gy / s));
            if (pcx != curCX || pcy != curCY) {
                // All pixels of a spacing cell share one candidate list.
                curCX = pcx;
                curCY = pcy;
                rcand.clear();
                for (int64_t cy = pcy - ring; cy <= pcy + ring; ++cy)
                    for (int64_t cx = pcx - ring; cx <= pcx + ring; ++cx) {
                        auto it = buckets.find({cy, cx});
                        if (it == buckets.end()) continue;
                        rcand.insert(rcand.end(), it->second.begin(), it->second.end());
                    }
            }
            float cov = 0.0f;
            int32_t covSite = -1;
            for (int32_t i : rcand) {
                const voronoi::Dot& d = dots[static_cast<size_t>(i)];
                const double dx = d.x - gx;
                const double dy = d.y - gy;
                const double d2 = dx * dx + dy * dy;
                const double rr = d.radius + 0.5;
                if (d2 >= rr * rr) continue; // coverage would be zero
                const float c = static_cast<float>(
                    std::clamp(rr - std::sqrt(d2), 0.0, 1.0));
                if (c > cov) {
                    cov = c;
                    covSite = i;
                }
            }

            const float* img =
                ctx + ((static_cast<size_t>(y) + m) * stride +
                       (static_cast<size_t>(x) + m)) * 3;
            float ink[3] = {p_.ink[0], p_.ink[1], p_.ink[2]};
            if (p_.inkMode == VoronoiInk::Image && covSite >= 0) {
                // The dot inherits the image color under its site.
                const int64_t sx = std::clamp<int64_t>(
                    static_cast<int64_t>(std::floor(dots[static_cast<size_t>(covSite)].x)) - px0,
                    0, pw - 1);
                const int64_t sy = std::clamp<int64_t>(
                    static_cast<int64_t>(std::floor(dots[static_cast<size_t>(covSite)].y)) - py0,
                    0, ph - 1);
                const float* sc = ctx + (static_cast<size_t>(sy) * stride +
                                         static_cast<size_t>(sx)) * 3;
                ink[0] = sc[0];
                ink[1] = sc[1];
                ink[2] = sc[2];
            }
            const size_t o = (static_cast<size_t>(y) * w + x) * 3;
            for (int c = 0; c < 3; ++c) {
                const float paper = p_.overpaint ? img[c] : p_.paper[c];
                const float canvas = paper + (ink[c] - paper) * cov;
                out[o + c] = canvas - img[c];
            }
        }
    }
}

void VoronoiStipple::render(const RenderRegion& r, const float* lumaEnc,
                            float* out) const {
    const int w = r.width, h = r.height;
    const int m = r.lumaMargin;
    const int stride = r.lumaStride;
    // Drafts render on a decimated raster; spacing and radii are FULL-RES
    // pixel units, so scale them down so the draft depicts the structure
    // the exact render resolves to (floored to keep site counts sane).
    const double rs = (r.draft && r.renderScale > 0.0f &&
                       r.renderScale < 1.0f)
                          ? r.renderScale
                          : 1.0;
    const double s = std::max(3.0, p_.spacing * rs);
    const float minR = static_cast<float>(p_.minRadius * rs);
    const float maxR = static_cast<float>(maxR_ * rs);
    const bool adaptive = p_.placement == VoronoiPlacement::Adaptive;
    const int slots = adaptive ? kMaxSlots : 1;

    // Density of the padded window, from encoded luma. Samples are taken
    // at integer pixel centers; the cone bound keeps every *used* sample
    // inside the window (the clamp only fires for discarded far sites and
    // at true image borders, where edge-clamping is globally consistent).
    const int64_t px0 = r.x0 - m, py0 = r.y0 - m; // window origin, global
    const int pw = w + 2 * m, ph = h + 2 * m;
    auto density = [&](double gx, double gy) -> double {
        const int64_t ix =
            std::clamp<int64_t>(static_cast<int64_t>(std::floor(gx)) - px0,
                                0, pw - 1);
        const int64_t iy =
            std::clamp<int64_t>(static_cast<int64_t>(std::floor(gy)) - py0,
                                0, ph - 1);
        const float v = lumaEnc[iy * stride + ix];
        double d = 1.0 - srgbToLinear(std::clamp(v, 0.0f, 1.0f));
        if (p_.invertTone) d = 1.0 - d;
        return p_.gamma == 1.0f ? d : std::pow(d, double(p_.gamma));
    };

    // Site cells covering the padded window (global cell indices).
    const int64_t cx0 = static_cast<int64_t>(std::floor(px0 / s)) - 1;
    const int64_t cy0 = static_cast<int64_t>(std::floor(py0 / s)) - 1;
    const int64_t cx1 = static_cast<int64_t>(std::floor((px0 + pw) / s)) + 1;
    const int64_t cy1 = static_cast<int64_t>(std::floor((py0 + ph) / s)) + 1;
    const int cw = static_cast<int>(cx1 - cx0 + 1);
    const int ch = static_cast<int>(cy1 - cy0 + 1);
    const size_t nCells = static_cast<size_t>(cw) * ch;
    const size_t nSites = nCells * slots;

    // Initial state: slot 0 of every cell holds a hashed-jitter site.
    std::vector<double> posX(nSites, 0.0), posY(nSites, 0.0);
    std::vector<uint8_t> act(nSites, 0);
    for (int cy = 0; cy < ch; ++cy)
        for (int cx = 0; cx < cw; ++cx) {
            const int64_t gcx = cx0 + cx, gcy = cy0 + cy;
            const size_t i =
                (static_cast<size_t>(cy) * cw + cx) * slots;
            const double jx =
                (u01(hashCoords(p_.seed, gcx, gcy, 900)) - 0.5) * p_.jitter;
            const double jy =
                (u01(hashCoords(p_.seed, gcx, gcy, 901)) - 0.5) * p_.jitter;
            posX[i] = (static_cast<double>(gcx) + 0.5 + jx) * s;
            posY[i] = (static_cast<double>(gcy) + 0.5 + jy) * s;
            act[i] = 1;
        }

    // Draft tier: hand the whole relaxation to the GPU when allowed. The
    // fp32 solve reuses the exact hashed sample streams, so its dots land
    // within a fraction of a pixel of the CPU's doubles — draft-grade by
    // contract. Refines, bakes, exports and the CLI never set r.draft,
    // so the exact CPU solve below remains the only source of truth.
    std::vector<float> radius(nSites, 0.0f);
    bool gpuSolved = false;
    if (r.draft && effIterations_ > 0 && gpuVoronoiAvailable()) {
        GpuVoronoiDesc gd;
        gd.px0 = px0;
        gd.py0 = py0;
        gd.pw = pw;
        gd.ph = ph;
        gd.stride = stride;
        gd.cx0 = cx0;
        gd.cy0 = cy0;
        gd.cw = cw;
        gd.ch = ch;
        gd.slots = slots;
        gd.adaptive = adaptive;
        gd.spacing = static_cast<float>(s);
        gd.iterations = effIterations_;
        gd.samples = p_.samples;
        gd.seed = p_.seed;
        gd.gamma = p_.gamma;
        gd.invertTone = p_.invertTone;
        gd.jitter = p_.jitter;
        gd.dotScale = p_.dotScale;
        gd.minRadius = minR;
        gd.maxRadius = maxR;
        gd.sampleReach = static_cast<float>(kSampleReach);
        gd.moveClamp = static_cast<float>(kMoveClamp);
        gd.hysteresis = p_.hysteresis;
        gd.hysteresisDelta = p_.hysteresisDelta;
        gpuSolved = gpuVoronoiSolve(gd, lumaEnc, posX, posY, act, radius);
    }
    if (!gpuSolved) {
    // Per-cell extrema of encoded luma: pure-paper regions (density
    // identically zero over a site's whole sampling disc, i.e. encoded
    // luma pinned at 1) skip their Monte-Carlo work outright — the
    // computed result there is always "no mass, no move, no dot".
    std::vector<float> cellMin(nCells, 1.0f), cellMax(nCells, 0.0f);
    for (int y = 0; y < ph; ++y) {
        const double gy = static_cast<double>(py0 + y);
        int64_t cy = static_cast<int64_t>(std::floor(gy / s));
        cy = std::clamp(cy, cy0, cy1);
        const float* lrow = lumaEnc + static_cast<size_t>(y) * stride;
        float* mnRow = cellMin.data() + static_cast<size_t>(cy - cy0) * cw;
        float* mxRow = cellMax.data() + static_cast<size_t>(cy - cy0) * cw;
        for (int x = 0; x < pw; ++x) {
            const double gx = static_cast<double>(px0 + x);
            int64_t cx = static_cast<int64_t>(std::floor(gx / s));
            cx = std::clamp(cx, cx0, cx1);
            const float v = std::clamp(lrow[x], 0.0f, 1.0f);
            mnRow[cx - cx0] = std::min(mnRow[cx - cx0], v);
            mxRow[cx - cx0] = std::max(mxRow[cx - cx0], v);
        }
    }
    auto blankAround = [&](double x, double y) -> bool {
        const int64_t pcx = static_cast<int64_t>(std::floor(x / s));
        const int64_t pcy = static_cast<int64_t>(std::floor(y / s));
        for (int64_t cy = pcy - 2; cy <= pcy + 2; ++cy) {
            if (cy < cy0 || cy > cy1) continue;
            for (int64_t cx = pcx - 2; cx <= pcx + 2; ++cx) {
                if (cx < cx0 || cx > cx1) continue;
                const size_t c =
                    static_cast<size_t>(cy - cy0) * cw + (cx - cx0);
                if (p_.invertTone ? cellMax[c] > 0.0f : cellMin[c] < 1.0f)
                    return false;
            }
        }
        return true;
    };

    // Cell bounding boxes over the CURRENT live positions: the pruning
    // bound for nearest-site scans. Rebuilt before every pass so they
    // always describe exactly the state that pass reads.
    std::vector<double> bbMinX(nCells), bbMinY(nCells), bbMaxX(nCells),
        bbMaxY(nCells);
    std::vector<uint8_t> bbAny(nCells, 0);
    auto rebuildBB = [&](const std::vector<double>& X,
                         const std::vector<double>& Y,
                         const std::vector<uint8_t>& A) {
        for (size_t c = 0; c < nCells; ++c) {
            const size_t base = c * slots;
            bool any = false;
            double mnx = 0.0, mny = 0.0, mxx = 0.0, mxy = 0.0;
            for (int sl = 0; sl < slots; ++sl) {
                const size_t j = base + sl;
                if (!A[j]) continue;
                if (!any) {
                    mnx = mxx = X[j];
                    mny = mxy = Y[j];
                    any = true;
                } else {
                    mnx = std::min(mnx, X[j]);
                    mxx = std::max(mxx, X[j]);
                    mny = std::min(mny, Y[j]);
                    mxy = std::max(mxy, Y[j]);
                }
            }
            bbAny[c] = any ? 1 : 0;
            if (any) {
                bbMinX[c] = mnx;
                bbMaxX[c] = mxx;
                bbMinY[c] = mny;
                bbMaxY[c] = mxy;
            }
        }
    };


    // One Monte-Carlo pass over a site's sample disc: density mass,
    // weighted centroid, owned-area estimate, and second central moments
    // (for the LBG split axis). Sample sequence is coordinate-hashed —
    // pure — and distinct per (iteration, slot).
    const double sampleR = kSampleReach * s;
    const double discArea = kPi * sampleR * sampleR;
    const int N = p_.samples;
    struct SiteStats {
        double mass = 0.0, cx = 0.0, cy = 0.0, area = 0.0;
        double mxx = 0.0, mxy = 0.0, myy = 0.0;
    };
    auto sitePass = [&](size_t i, int64_t gcx, int64_t gcy, int slot,
                        uint64_t stream, const std::vector<double>& X,
                        const std::vector<double>& Y,
                        const std::vector<uint8_t>& A) -> SiteStats {
        SiteStats st;
        st.cx = X[i];
        st.cy = Y[i];
        if (blankAround(X[i], Y[i])) return st; // pure paper: nothing here
        double wsum = 0.0, xsum = 0.0, ysum = 0.0;
        double xx = 0.0, xy = 0.0, yy = 0.0;
        int hits = 0;
        for (int k = 0; k < N; ++k) {
            const uint64_t hsh = hashCoords(
                p_.seed, gcx, gcy,
                (stream * kMaxSlots + static_cast<uint64_t>(slot)) * 1024 +
                    static_cast<uint64_t>(k));
            const double rad = sampleR * std::sqrt(u01(hsh));
            const double ang = 2.0 * kPi * u01(splitmix64(hsh));
            const double sx = X[i] + rad * std::cos(ang);
            const double sy = Y[i] + rad * std::sin(ang);
            const int64_t pcx = static_cast<int64_t>(std::floor(sx / s));
            const int64_t pcy = static_cast<int64_t>(std::floor(sy / s));
            // Nearest site with cell-level pruning: the own ring first,
            // then cells whose live-site bounding box could still beat
            // bestD. Strictly-greater pruning can never discard an
            // equal-distance candidate, and argmin with the lowest-index
            // tie-break is order-independent — so the winner is
            // bit-identical to the exhaustive scan.
            static constexpr int kOff[25][2] = {
                {0, 0},  {-1, -1}, {0, -1}, {1, -1}, {-1, 0}, {1, 0},
                {-1, 1}, {0, 1},   {1, 1},  {-2, -2}, {-1, -2}, {0, -2},
                {1, -2}, {2, -2},  {-2, -1}, {2, -1}, {-2, 0}, {2, 0},
                {-2, 1}, {2, 1},   {-2, 2}, {-1, 2}, {0, 2}, {1, 2},
                {2, 2}};
            int64_t best = -1;
            double bestD = 1e300;
            // Seed with this site's own distance when its home cell is in
            // the candidate window (almost always): the sample lies within
            // 1.6 spacings of the site, so the bound starts tight and the
            // bbox pruning bites immediately. Re-encountering the same
            // candidate later can never displace it (not strictly closer,
            // not a lower index), so the argmin is unchanged.
            if (gcx >= pcx - 2 && gcx <= pcx + 2 && gcy >= pcy - 2 &&
                gcy <= pcy + 2) {
                const double dx0 = X[i] - sx, dy0 = Y[i] - sy;
                bestD = dx0 * dx0 + dy0 * dy0;
                best = static_cast<int64_t>(i);
            }
            for (int o = 0; o < 25; ++o) {
                const int64_t cx = pcx + kOff[o][0];
                const int64_t cy = pcy + kOff[o][1];
                if (cy < cy0 || cy > cy1 || cx < cx0 || cx > cx1) continue;
                const size_t c =
                    static_cast<size_t>(cy - cy0) * cw + (cx - cx0);
                if (!bbAny[c]) continue;
                if (o > 0) {
                    const double ddx = std::max(
                        std::max(bbMinX[c] - sx, sx - bbMaxX[c]), 0.0);
                    const double ddy = std::max(
                        std::max(bbMinY[c] - sy, sy - bbMaxY[c]), 0.0);
                    if (ddx * ddx + ddy * ddy > bestD) continue;
                }
                const size_t base = c * slots;
                for (int sl = 0; sl < slots; ++sl) {
                    const size_t j = base + sl;
                    if (!A[j]) continue;
                    const double dx = X[j] - sx, dy = Y[j] - sy;
                    const double d = dx * dx + dy * dy;
                    if (d < bestD ||
                        (d == bestD && static_cast<int64_t>(j) < best)) {
                        bestD = d;
                        best = static_cast<int64_t>(j);
                    }
                }
            }
            if (best != static_cast<int64_t>(i)) continue;
            ++hits;
            const double d = density(sx, sy);
            wsum += d;
            xsum += d * sx;
            ysum += d * sy;
            xx += d * sx * sx;
            xy += d * sx * sy;
            yy += d * sy * sy;
        }
        st.mass = wsum / N * discArea;
        st.area = static_cast<double>(hits) / N * discArea;
        if (wsum > 1e-9) {
            st.cx = xsum / wsum;
            st.cy = ysum / wsum;
            st.mxx = xx / wsum - st.cx * st.cx;
            st.mxy = xy / wsum - st.cx * st.cy;
            st.myy = yy / wsum - st.cy * st.cy;
        }
        return st;
    };
    auto clampMove = [&](double fromX, double fromY, double toX, double toY,
                         double* oX, double* oY) {
        double dx = toX - fromX, dy = toY - fromY;
        const double len = std::sqrt(dx * dx + dy * dy);
        const double lim = kMoveClamp * s;
        if (len > lim) {
            dx *= lim / len;
            dy *= lim / len;
        }
        *oX = fromX + dx;
        *oY = fromY + dy;
    };
    // Ink capacity of the dot a cell's mass would earn, with clamps —
    // the LBG thresholds hang off this (mass ~ capacity is self-
    // consistent for unclamped dots, so split/remove trip at the caps).
    auto dotCapacity = [&](double mass) -> double {
        double rad = p_.dotScale * std::sqrt(std::max(mass, 0.0) / kPi);
        rad = std::clamp(rad, double(minR), double(maxR));
        return kPi * rad * rad;
    };

    std::vector<double> nextX(nSites), nextY(nSites);
    std::vector<uint8_t> nextAct(nSites);
    for (int it = 1; it <= effIterations_; ++it) {
        rebuildBB(posX, posY, act);
        std::fill(nextAct.begin(), nextAct.end(), 0);
        const double band =
            p_.hysteresis / 2.0 + p_.hysteresisDelta * (it - 1);
        for (int cy = 0; cy < ch; ++cy)
            for (int cx = 0; cx < cw; ++cx) {
                const size_t base =
                    (static_cast<size_t>(cy) * cw + cx) * slots;
                for (int sl = 0; sl < slots; ++sl) {
                    const size_t i = base + sl;
                    if (!act[i]) continue;
                    const SiteStats st =
                        sitePass(i, cx0 + cx, cy0 + cy, sl,
                                 static_cast<uint64_t>(it), posX, posY, act);
                    if (adaptive) {
                        const double cap = dotCapacity(st.mass);
                        if (st.mass < (1.0 - band) * cap ||
                            st.area <= 0.0) // starved cell: remove
                            continue;
                        if (st.mass > (1.0 + band) * cap) {
                            // Split along the cell's principal axis at
                            // 0.5*sqrt(area/pi) from the centroid; claim
                            // the lowest slot free in BOTH states (prev
                            // and this pass) of the parent's cell.
                            int freeSl = -1;
                            for (int f = 0; f < slots; ++f) {
                                const size_t j = base + f;
                                if (!act[j] && !nextAct[j]) {
                                    freeSl = f;
                                    break;
                                }
                            }
                            if (freeSl >= 0) {
                                const double theta = 0.5 *
                                    std::atan2(2.0 * st.mxy,
                                               st.mxx - st.myy);
                                const double off = std::min(
                                    0.5 * std::sqrt(st.area / kPi),
                                    kMoveClamp * s * 0.9);
                                const double ox = std::cos(theta) * off;
                                const double oy = std::sin(theta) * off;
                                clampMove(posX[i], posY[i], st.cx + ox,
                                          st.cy + oy, &nextX[i], &nextY[i]);
                                nextAct[i] = 1;
                                const size_t j = base + freeSl;
                                clampMove(posX[i], posY[i], st.cx - ox,
                                          st.cy - oy, &nextX[j], &nextY[j]);
                                nextAct[j] = 1;
                                continue;
                            } // no free slot: fall through to a move
                        }
                    }
                    clampMove(posX[i], posY[i], st.cx, st.cy, &nextX[i],
                              &nextY[i]);
                    nextAct[i] = 1;
                }
            }
        posX.swap(nextX);
        posY.swap(nextY);
        act.swap(nextAct);
    }

    // Final mass pass at the settled positions -> dot radii.
    rebuildBB(posX, posY, act);
    for (int cy = 0; cy < ch; ++cy)
        for (int cx = 0; cx < cw; ++cx) {
            const size_t base = (static_cast<size_t>(cy) * cw + cx) * slots;
            for (int sl = 0; sl < slots; ++sl) {
                const size_t i = base + sl;
                if (!act[i]) continue;
                const SiteStats st = sitePass(
                    i, cx0 + cx, cy0 + cy, sl,
                    static_cast<uint64_t>(effIterations_) + 1, posX, posY,
                    act);
                double rad = p_.dotScale * std::sqrt(st.mass / kPi);
                if (rad < minR) rad = 0.0; // highlights stay open
                radius[i] = static_cast<float>(std::min(rad, double(maxR)));
            }
        }

    } // !gpuSolved
    if (std::getenv("GRAIN_VORONOI_DEBUG")) {
        size_t nAct = 0, nCore = 0;
        double sumR2 = 0.0, coreR2 = 0.0;
        for (size_t i = 0; i < nSites; ++i)
            if (act[i] && radius[i] > 0.0f) {
                ++nAct;
                sumR2 += double(radius[i]) * radius[i];
                if (posX[i] >= r.x0 && posX[i] < r.x0 + w &&
                    posY[i] >= r.y0 && posY[i] < r.y0 + h) {
                    ++nCore;
                    coreR2 += double(radius[i]) * radius[i];
                }
            }
        std::fprintf(stderr,
                     "[vdbg] %s dots=%zu sumR2=%.1f core=%zu coreR2=%.1f\n",
                     gpuSolved ? "GPU" : "CPU", nAct, sumR2, nCore, coreR2);
    }

    // Bucket final positions for per-pixel lookup (lookup structure only;
    // has no effect on values).
    std::vector<std::vector<int32_t>> buckets(nCells);
    for (size_t i = 0; i < nSites; ++i) {
        if (!act[i] || radius[i] <= 0.0f) continue;
        const int64_t bx = static_cast<int64_t>(std::floor(posX[i] / s));
        const int64_t by = static_cast<int64_t>(std::floor(posY[i] / s));
        if (bx < cx0 || bx > cx1 || by < cy0 || by > cy1) continue;
        buckets[static_cast<size_t>(by - cy0) * cw + (bx - cx0)].push_back(
            static_cast<int32_t>(i));
    }
    const int ring = static_cast<int>(std::ceil((maxR + 1.0) / s));

    // Rasterize: coverage with a 1px soft edge; nearest covering site
    // wins the ink color in image mode.
    const float* ctx = r.colorCtx;
    std::vector<int32_t> rcand;
    rcand.reserve(64);
    int64_t curCX = INT64_MIN, curCY = INT64_MIN;
    for (int y = 0; y < h; ++y) {
        const double gy = static_cast<double>(r.y0 + y) + 0.5;
        for (int x = 0; x < w; ++x) {
            const double gx = static_cast<double>(r.x0 + x) + 0.5;
            const int64_t pcx = static_cast<int64_t>(std::floor(gx / s));
            const int64_t pcy = static_cast<int64_t>(std::floor(gy / s));
            if (pcx != curCX || pcy != curCY) {
                // All pixels of a spacing cell share one candidate list.
                curCX = pcx;
                curCY = pcy;
                rcand.clear();
                for (int64_t cy = pcy - ring; cy <= pcy + ring; ++cy) {
                    if (cy < cy0 || cy > cy1) continue;
                    for (int64_t cx = pcx - ring; cx <= pcx + ring; ++cx) {
                        if (cx < cx0 || cx > cx1) continue;
                        const auto& b =
                            buckets[static_cast<size_t>(cy - cy0) * cw +
                                    (cx - cx0)];
                        rcand.insert(rcand.end(), b.begin(), b.end());
                    }
                }
            }
            float cov = 0.0f;
            int32_t covSite = -1;
            for (int32_t i : rcand) {
                const double dx = posX[static_cast<size_t>(i)] - gx;
                const double dy = posY[static_cast<size_t>(i)] - gy;
                const double d2 = dx * dx + dy * dy;
                const double rr = radius[static_cast<size_t>(i)] + 0.5;
                if (d2 >= rr * rr) continue; // coverage would be zero
                const float c = static_cast<float>(
                    std::clamp(rr - std::sqrt(d2), 0.0, 1.0));
                if (c > cov) {
                    cov = c;
                    covSite = i;
                }
            }

            const float* img =
                ctx + ((static_cast<size_t>(y) + m) * stride +
                       (static_cast<size_t>(x) + m)) * 3;
            float ink[3] = {p_.ink[0], p_.ink[1], p_.ink[2]};
            if (p_.inkMode == VoronoiInk::Image && covSite >= 0) {
                // The dot inherits the image color under its site.
                const int64_t sx = std::clamp<int64_t>(
                    static_cast<int64_t>(
                        std::floor(posX[static_cast<size_t>(covSite)])) -
                        px0,
                    0, pw - 1);
                const int64_t sy = std::clamp<int64_t>(
                    static_cast<int64_t>(
                        std::floor(posY[static_cast<size_t>(covSite)])) -
                        py0,
                    0, ph - 1);
                const float* sc = ctx + (static_cast<size_t>(sy) * stride +
                                         static_cast<size_t>(sx)) * 3;
                ink[0] = sc[0];
                ink[1] = sc[1];
                ink[2] = sc[2];
            }
            const size_t o = (static_cast<size_t>(y) * w + x) * 3;
            for (int c = 0; c < 3; ++c) {
                const float paper = p_.overpaint ? img[c] : p_.paper[c];
                const float canvas = paper + (ink[c] - paper) * cov;
                out[o + c] = canvas - img[c];
            }
        }
    }
}

} // namespace grain
