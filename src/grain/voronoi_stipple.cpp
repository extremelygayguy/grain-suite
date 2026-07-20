#include "grain/voronoi_stipple.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <vector>

#include "core/color.h"
#include "core/rng.h"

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

void VoronoiStipple::render(const RenderRegion& r, const float* lumaEnc,
                            float* out) const {
    const int w = r.width, h = r.height;
    const int m = r.lumaMargin;
    const int stride = r.lumaStride;
    const double s = p_.spacing;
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

    // Nearest active site to a point among the 5x5 candidate cells, from
    // the PREVIOUS iteration's state (Jacobi update: no in-pass ordering).
    // Ties resolve by lowest site index — cell-major scan order, so the
    // relative order is window-independent.
    auto nearestSite = [&](double x, double y, const std::vector<double>& X,
                           const std::vector<double>& Y,
                           const std::vector<uint8_t>& A) -> int64_t {
        const int64_t pcx = static_cast<int64_t>(std::floor(x / s));
        const int64_t pcy = static_cast<int64_t>(std::floor(y / s));
        int64_t best = -1;
        double bestD = 1e300;
        for (int64_t cy = pcy - 2; cy <= pcy + 2; ++cy) {
            if (cy < cy0 || cy > cy1) continue;
            for (int64_t cx = pcx - 2; cx <= pcx + 2; ++cx) {
                if (cx < cx0 || cx > cx1) continue;
                const size_t base =
                    (static_cast<size_t>(cy - cy0) * cw + (cx - cx0)) *
                    slots;
                for (int sl = 0; sl < slots; ++sl) {
                    const size_t i = base + sl;
                    if (!A[i]) continue;
                    const double dx = X[i] - x, dy = Y[i] - y;
                    const double d = dx * dx + dy * dy;
                    if (d < bestD ||
                        (d == bestD && static_cast<int64_t>(i) < best)) {
                        bestD = d;
                        best = static_cast<int64_t>(i);
                    }
                }
            }
        }
        return best;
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
            if (nearestSite(sx, sy, X, Y, A) != static_cast<int64_t>(i))
                continue;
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
        } else {
            st.cx = X[i];
            st.cy = Y[i];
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
        rad = std::clamp(rad, double(p_.minRadius), double(maxR_));
        return kPi * rad * rad;
    };

    std::vector<double> nextX(nSites), nextY(nSites);
    std::vector<uint8_t> nextAct(nSites);
    for (int it = 1; it <= effIterations_; ++it) {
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
    std::vector<float> radius(nSites, 0.0f);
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
                if (rad < p_.minRadius) rad = 0.0; // highlights stay open
                radius[i] = static_cast<float>(std::min(rad, double(maxR_)));
            }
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
    const int ring = static_cast<int>(std::ceil((maxR_ + 1.0) / s));

    // Rasterize: coverage with a 1px soft edge; nearest covering site
    // wins the ink color in image mode.
    const float* ctx = r.colorCtx;
    for (int y = 0; y < h; ++y) {
        const double gy = static_cast<double>(r.y0 + y) + 0.5;
        for (int x = 0; x < w; ++x) {
            const double gx = static_cast<double>(r.x0 + x) + 0.5;
            const int64_t pcx = static_cast<int64_t>(std::floor(gx / s));
            const int64_t pcy = static_cast<int64_t>(std::floor(gy / s));
            float cov = 0.0f;
            int32_t covSite = -1;
            for (int64_t cy = pcy - ring; cy <= pcy + ring; ++cy) {
                if (cy < cy0 || cy > cy1) continue;
                for (int64_t cx = pcx - ring; cx <= pcx + ring; ++cx) {
                    if (cx < cx0 || cx > cx1) continue;
                    const auto& b =
                        buckets[static_cast<size_t>(cy - cy0) * cw +
                                (cx - cx0)];
                    for (int32_t i : b) {
                        const double dx = posX[static_cast<size_t>(i)] - gx;
                        const double dy = posY[static_cast<size_t>(i)] - gy;
                        const double dist = std::sqrt(dx * dx + dy * dy);
                        const float c = static_cast<float>(std::clamp(
                            radius[static_cast<size_t>(i)] + 0.5 - dist, 0.0,
                            1.0));
                        if (c > cov) {
                            cov = c;
                            covSite = i;
                        }
                    }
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
