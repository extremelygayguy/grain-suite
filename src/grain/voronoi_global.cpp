#include "grain/voronoi_global.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <exception>
#include <limits>
#include <thread>

#include "core/render_budget.h"

namespace grain::voronoi {

int64_t paddingBound(double spacing, double maxRadius, int iterations) {
    const double n = iterations;
    // 0.7n written as 7n/10 so the exact-integer cases (n=8, s=16, R=4 ->
    // 1864) are not pushed up by binary rounding of 0.7.
    const double v = maxRadius + 4.0 + spacing * (n + 2.0) * (60.0 + 7.0 * n) / 10.0;
    return static_cast<int64_t>(std::ceil(v));
}

CellDomain globalDomain(const SolverParams& p, int64_t W, int64_t H) {
    const double s = p.spacing;
    const int64_t pad = paddingBound(s, p.maxRadius, p.iterations);
    CellDomain d;
    d.cx0 = static_cast<int64_t>(std::floor(static_cast<double>(-pad) / s)) - 1;
    d.cy0 = static_cast<int64_t>(std::floor(static_cast<double>(-pad) / s)) - 1;
    d.cx1 = static_cast<int64_t>(std::floor(static_cast<double>(W + pad) / s)) + 1;
    d.cy1 = static_cast<int64_t>(std::floor(static_cast<double>(H + pad) / s)) + 1;
    return d;
}

namespace {

// Visits every cell of the domain, one page-row of cells per work unit, on
// `threads` workers. Cells of one generation are independent (each reads the
// previous generation only and writes its own next-generation record), so the
// result does not depend on the schedule. The first worker exception is
// rethrown after all workers stop.
template <class Fn>
void sweepDomain(const CellDomain& d, int pageEdge, int threads, const Fn& fn) {
    const int64_t E = pageEdge;
    const int64_t w = static_cast<int64_t>(d.width()), h = static_cast<int64_t>(d.height());
    const int64_t blocks = (h + E - 1) / E;
    int n = threads > 0 ? threads : static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));
    n = static_cast<int>(std::min<int64_t>(n, blocks));
    std::atomic<int64_t> next{0};
    std::atomic<bool> failed{false};
    std::exception_ptr error;
    std::mutex errorMu;
    auto worker = [&] {
        try {
            for (int64_t b = next.fetch_add(1); b < blocks && !failed.load(); b = next.fetch_add(1)) {
                const int64_t by = b * E;
                for (int64_t bx = 0; bx < w; bx += E)
                    for (int64_t iy = by; iy < std::min(by + E, h); ++iy)
                        for (int64_t ix = bx; ix < std::min(bx + E, w); ++ix)
                            fn(CellId{d.cx0 + ix, d.cy0 + iy});
            }
        } catch (...) {
            std::lock_guard<std::mutex> lock(errorMu);
            if (!error) error = std::current_exception();
            failed.store(true);
        }
    };
    if (n <= 1) {
        worker();
    } else {
        std::vector<std::thread> pool;
        pool.reserve(static_cast<size_t>(n));
        for (int i = 0; i < n; ++i) pool.emplace_back(worker);
        for (auto& t : pool) t.join();
    }
    if (error) std::rethrow_exception(error);
}

// Per-cell extrema of encoded luma over the (edge-clamped) context image,
// streamed row by row and flushed a page-row of cells at a time. Cells the
// pass never touches keep the store's "blank" default.
void fillExtrema(VoronoiStateStore& store, const SolverParams& p, const LumaSource& luma,
                 int pageEdge) {
    const CellDomain& d = store.domain();
    const double s = p.spacing;
    auto cellOf = [&](int64_t v) {
        return static_cast<int64_t>(std::floor(static_cast<double>(v) / s));
    };
    auto lowest = [&](int64_t cell) {
        int64_t x = static_cast<int64_t>(std::floor(static_cast<double>(cell) * s));
        while (cellOf(x) < cell) ++x;
        while (cellOf(x - 1) >= cell) --x;
        return x;
    };
    auto highest = [&](int64_t cell) {
        int64_t x = static_cast<int64_t>(std::floor(static_cast<double>(cell + 1) * s));
        while (cellOf(x) > cell) --x;
        while (cellOf(x + 1) <= cell) ++x;
        return x;
    };
    const int64_t xlo = lowest(d.cx0), xhi = highest(d.cx1);
    const int64_t ylo = lowest(d.cy0), yhi = highest(d.cy1);
    const size_t n = static_cast<size_t>(xhi - xlo + 1);
    const size_t cw = static_cast<size_t>(d.width());
    const size_t E = static_cast<size_t>(pageEdge);

    std::vector<float> row(n);
    std::vector<float> mn(E * cw, 1.0f), mx(E * cw, 0.0f);
    std::vector<uint8_t> touched(E * cw, 0);
    int64_t blockY = std::numeric_limits<int64_t>::min(); // first cell row of the block

    auto flush = [&] {
        if (blockY == std::numeric_limits<int64_t>::min()) return;
        for (size_t bx = 0; bx < cw; bx += E)
            for (size_t iy = 0; iy < E; ++iy)
                for (size_t ix = bx; ix < std::min(bx + E, cw); ++ix) {
                    const size_t i = iy * cw + ix;
                    if (!touched[i]) continue;
                    store.setCellExtrema(CellId{d.cx0 + static_cast<int64_t>(ix),
                                                blockY + static_cast<int64_t>(iy)},
                                         mn[i], mx[i]);
                }
        std::fill(mn.begin(), mn.end(), 1.0f);
        std::fill(mx.begin(), mx.end(), 0.0f);
        std::fill(touched.begin(), touched.end(), 0);
    };

    for (int64_t y = ylo; y <= yhi; ++y) {
        const int64_t cy = cellOf(y);
        const int64_t rel = cy - d.cy0;
        const int64_t bY = d.cy0 + (rel / static_cast<int64_t>(E)) * static_cast<int64_t>(E);
        if (bY != blockY) {
            flush();
            blockY = bY;
        }
        const size_t iy = static_cast<size_t>(cy - blockY);
        luma.lumaRow(y, xlo, static_cast<int>(n), row.data());
        for (size_t k = 0; k < n; ++k) {
            const int64_t cx = cellOf(xlo + static_cast<int64_t>(k));
            const size_t i = iy * cw + static_cast<size_t>(cx - d.cx0);
            const float v = std::clamp(row[k], 0.0f, 1.0f);
            mn[i] = std::min(mn[i], v);
            mx[i] = std::max(mx[i], v);
            touched[i] = 1;
        }
    }
    flush();
}

} // namespace

GlobalSolveEstimate GlobalVoronoi::estimate(const SolverParams& p, int64_t W, int64_t H,
                                            const GlobalSolveOptions& opt) {
    const CellDomain d = globalDomain(p, W, H);
    const StateStoreEstimate e = estimateStateStoreBytes(d, opt.pageEdge, opt.cacheBytesPerPlane);
    GlobalSolveEstimate out;
    out.scratchBytes = e.scratchBytes;
    // Extrema staging (one page-row of cells) and the luma block cache.
    const uint64_t staging = budgetMul(budgetMul(static_cast<uint64_t>(opt.pageEdge), d.width()), 9);
    const uint64_t lumaBlocks = 256ull * 64 * 64 * sizeof(float);
    out.residentBytes = budgetAdd(budgetAdd(e.residentBytes, staging), lumaBlocks);
    return out;
}

std::shared_ptr<GlobalVoronoi> GlobalVoronoi::solve(const SolverParams& p, int64_t W, int64_t H,
                                                    const LumaSource& luma,
                                                    const GlobalSolveOptions& opt) {
    const CellDomain dom = globalDomain(p, W, H);
    StateStoreConfig cfg;
    cfg.pageEdge = opt.pageEdge;
    cfg.cacheBytesPerPlane = opt.cacheBytesPerPlane;
    auto store = std::make_unique<VoronoiStateStore>(dom, p.slots, cfg);

    // Initial state, then the source extrema the blank-cell test needs.
    store->fillInitial(p);
    fillExtrema(*store, p, luma, opt.pageEdge);

    std::shared_ptr<GlobalVoronoi> g(new GlobalVoronoi(p, std::move(store)));
    VoronoiStateStore& st = *g->store_;
    const PagedDensity dens(st, [&luma, &p](double gx, double gy) {
        return densityOfLuma(luma.luma(static_cast<int64_t>(std::floor(gx)),
                                       static_cast<int64_t>(std::floor(gy))),
                             p);
    });

    // Synchronous generations: every cell of the domain is solved from the
    // current generation and written (active or not) to the next; the swap
    // happens only once the whole generation is complete.
    for (int it = 1; it <= p.iterations; ++it) {
        sweepDomain(dom, opt.pageEdge, opt.threads, [&](CellId c) {
            st.writeNext(c, solveCell(it, c, st.current(), dens, p));
        });
        st.swapGenerations();
        ++g->iterationsRun_;
    }
    // Final mass pass at the settled state (stream iterations + 1, also for
    // zero iterations). Reads the final generation only.
    sweepDomain(dom, opt.pageEdge, opt.threads, [&](CellId c) {
        st.writeRadii(c, finalMassForCell(c, st.current(), dens, p));
    });
    return g;
}

std::vector<Dot> GlobalVoronoi::dotsInBuckets(int64_t bx0, int64_t by0, int64_t bx1,
                                              int64_t by1) const {
    // A site sits within (0.5 + 0.7n) spacings of its home centre, so its
    // bucket is within ceil(0.7n)+1 cells of its home cell.
    const int64_t dc = static_cast<int64_t>(std::ceil(0.7 * p_.iterations)) + 2;
    const CellDomain& d = store_->domain();
    const int64_t hx0 = std::max(bx0 - dc, d.cx0), hx1 = std::min(bx1 + dc, d.cx1);
    const int64_t hy0 = std::max(by0 - dc, d.cy0), hy1 = std::min(by1 + dc, d.cy1);
    const double s = p_.spacing;
    std::vector<Dot> out;
    for (int64_t hy = hy0; hy <= hy1; ++hy)
        for (int64_t hx = hx0; hx <= hx1; ++hx) {
            const CellId c{hx, hy};
            const CellRadii radii = store_->radii(c);
            for (int sl = 0; sl < p_.slots; ++sl) {
                const SiteState st = store_->current().site(c, sl);
                if (!st.active || radii.radius[sl] <= 0.0f) continue;
                const int64_t bx = static_cast<int64_t>(std::floor(st.x / s));
                const int64_t by = static_cast<int64_t>(std::floor(st.y / s));
                if (bx < bx0 || bx > bx1 || by < by0 || by > by1) continue;
                out.push_back(Dot{st.x, st.y, radii.radius[sl], bx, by});
            }
        }
    return out;
}

// ---- RasterStoreLuma --------------------------------------------------------

namespace {
inline float lumaOf(const float* px, int ch) {
    if (ch < 3) return px[0];
    return 0.2126f * px[0] + 0.7152f * px[1] + 0.0722f * px[2];
}
} // namespace

namespace {
std::atomic<uint64_t> gLumaIds{0};
struct ThreadLumaCache {
    struct Block {
        std::vector<float> v;
        std::list<uint64_t>::iterator it;
    };
    uint64_t owner = 0;
    std::list<uint64_t> lru;
    std::unordered_map<uint64_t, Block> blocks;
};
} // namespace

RasterStoreLuma::RasterStoreLuma(const RasterStore& store, size_t maxBlocks)
    : store_(store), maxBlocks_(maxBlocks), id_(gLumaIds.fetch_add(1) + 1) {}

float RasterStoreLuma::luma(int64_t x, int64_t y) const {
    x = std::clamp<int64_t>(x, 0, store_.width() - 1);
    y = std::clamp<int64_t>(y, 0, store_.height() - 1);
    const int64_t bx = x / kBlock, by = y / kBlock;
    const uint64_t key = (static_cast<uint64_t>(by) << 32) | static_cast<uint64_t>(bx);
    thread_local ThreadLumaCache cache;
    if (cache.owner != id_) { // a different source: drop the other's blocks
        cache.blocks.clear();
        cache.lru.clear();
        cache.owner = id_;
    }
    auto it = cache.blocks.find(key);
    if (it == cache.blocks.end()) {
        const int ch = store_.channels();
        std::vector<float> raw(static_cast<size_t>(kBlock) * kBlock * ch);
        {
            std::lock_guard<std::mutex> lock(storeMu_);
            store_.readRect(Rect64{bx * kBlock, by * kBlock, kBlock, kBlock},
                            EdgePolicy::Clamp, raw.data());
        }
        ThreadLumaCache::Block b;
        b.v.resize(static_cast<size_t>(kBlock) * kBlock);
        for (size_t i = 0; i < b.v.size(); ++i) b.v[i] = lumaOf(raw.data() + i * ch, ch);
        cache.lru.push_front(key);
        b.it = cache.lru.begin();
        it = cache.blocks.emplace(key, std::move(b)).first;
        while (cache.blocks.size() > maxBlocks_ && cache.lru.size() > 1) {
            cache.blocks.erase(cache.lru.back());
            cache.lru.pop_back();
        }
    } else {
        cache.lru.erase(it->second.it);
        cache.lru.push_front(key);
        it->second.it = cache.lru.begin();
    }
    return it->second.v[static_cast<size_t>(y - by * kBlock) * kBlock +
                        static_cast<size_t>(x - bx * kBlock)];
}

void RasterStoreLuma::lumaRow(int64_t y, int64_t x0, int n, float* out) const {
    const int ch = store_.channels();
    std::vector<float> raw(static_cast<size_t>(n) * ch);
    {
        std::lock_guard<std::mutex> lock(storeMu_);
        store_.readRect(Rect64{x0, y, n, 1}, EdgePolicy::Clamp, raw.data());
    }
    for (int i = 0; i < n; ++i) out[i] = lumaOf(raw.data() + static_cast<size_t>(i) * ch, ch);
}

} // namespace grain::voronoi
