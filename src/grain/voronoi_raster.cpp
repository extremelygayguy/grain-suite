#include "grain/voronoi_raster.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <vector>

namespace grain {

void rasterizeVoronoi(const VoronoiRasterParams& rp, int slots,
                      const WindowSiteField& settled,
                      const std::vector<CellRadii>& radii,
                      const RenderRegion& r, float* out) {
    const int w = r.width, h = r.height;
    const int m = r.lumaMargin;
    const int stride = r.lumaStride;
    const double s = rp.spacing;
    const float maxR = rp.maxRadius;
    const WindowGeometry& g = settled.geometry();
    const int64_t cx0 = g.cx0, cy0 = g.cy0;
    const int64_t cx1 = g.cx0 + g.cw - 1, cy1 = g.cy0 + g.ch - 1;
    const int cw = g.cw;
    const size_t nCells = g.cellCount();
    const size_t nSites = nCells * slots;
    const int64_t px0 = r.x0 - m, py0 = r.y0 - m;
    const int pw = w + 2 * m, ph = h + 2 * m;
    // Flat site index i = cell * slots + slot, as in the original.
    auto site = [&](size_t i) -> const SiteState& {
        const size_t c = i / static_cast<size_t>(slots);
        return settled.cell(CellId{g.cx0 + static_cast<int64_t>(c % cw),
                                   g.cy0 + static_cast<int64_t>(c / cw)})
            .slot[i % static_cast<size_t>(slots)];
    };
    auto act = [&](size_t i) { return site(i).active; };
    auto X = [&](size_t i) { return site(i).x; };
    auto Y = [&](size_t i) { return site(i).y; };
    auto R = [&](size_t i) {
        return radii[i / static_cast<size_t>(slots)]
            .radius[i % static_cast<size_t>(slots)];
    };

    // Bucket final positions for per-pixel lookup (lookup structure only;
    // has no effect on values).
    std::vector<std::vector<int32_t>> buckets(nCells);
    for (size_t i = 0; i < nSites; ++i) {
        if (!act(i) || R(i) <= 0.0f) continue;
        const int64_t bx = static_cast<int64_t>(std::floor(X(i) / s));
        const int64_t by = static_cast<int64_t>(std::floor(Y(i) / s));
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
                const double dx = X(static_cast<size_t>(i)) - gx;
                const double dy = Y(static_cast<size_t>(i)) - gy;
                const double d2 = dx * dx + dy * dy;
                const double rr = R(static_cast<size_t>(i)) + 0.5;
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
            float ink[3] = {rp.ink[0], rp.ink[1], rp.ink[2]};
            if (rp.imageInk && covSite >= 0) {
                // The dot inherits the image color under its site.
                const int64_t sx = std::clamp<int64_t>(
                    static_cast<int64_t>(
                        std::floor(X(static_cast<size_t>(covSite)))) -
                        px0,
                    0, pw - 1);
                const int64_t sy = std::clamp<int64_t>(
                    static_cast<int64_t>(
                        std::floor(Y(static_cast<size_t>(covSite)))) -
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
                const float paper = rp.overpaint ? img[c] : rp.paper[c];
                const float canvas = paper + (ink[c] - paper) * cov;
                out[o + c] = canvas - img[c];
            }
        }
    }
}

} // namespace grain
