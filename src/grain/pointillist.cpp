#include "grain/pointillist.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <vector>

#include "core/rng.h"

namespace grain {

namespace {
constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;

// Regular n-gon radial extent (shared with the crystal model's habit).
inline float polygonRadius(float theta, float rot, int nVerts, float m) {
    float seg = kTwoPi / static_cast<float>(nVerts);
    float t = std::fmod(theta - rot, seg);
    if (t < 0.0f) t += seg;
    return m * std::cos(kPi / static_cast<float>(nVerts)) /
           std::cos(t - seg * 0.5f);
}

inline float dist2Segment(float px, float py, float ax, float ay, float bx,
                          float by) {
    float dx = bx - ax, dy = by - ay;
    float len2 = dx * dx + dy * dy;
    float t = len2 > 1e-6f ? ((px - ax) * dx + (py - ay) * dy) / len2 : 0.0f;
    t = std::clamp(t, 0.0f, 1.0f);
    float qx = ax + t * dx - px, qy = ay + t * dy - py;
    return qx * qx + qy * qy;
}

void rgbToHsv(const float* rgb, float* hsv) {
    float mx = std::max({rgb[0], rgb[1], rgb[2]});
    float mn = std::min({rgb[0], rgb[1], rgb[2]});
    float d = mx - mn;
    float h = 0.0f;
    if (d > 1e-6f) {
        if (mx == rgb[0])
            h = std::fmod((rgb[1] - rgb[2]) / d, 6.0f);
        else if (mx == rgb[1])
            h = (rgb[2] - rgb[0]) / d + 2.0f;
        else
            h = (rgb[0] - rgb[1]) / d + 4.0f;
        h /= 6.0f;
        if (h < 0.0f) h += 1.0f;
    }
    hsv[0] = h;
    hsv[1] = mx > 1e-6f ? d / mx : 0.0f;
    hsv[2] = mx;
}

void hsvToRgb(const float* hsv, float* rgb) {
    float h = hsv[0] * 6.0f, s = hsv[1], v = hsv[2];
    int i = static_cast<int>(std::floor(h)) % 6;
    float f = h - std::floor(h);
    float p = v * (1.0f - s);
    float q = v * (1.0f - s * f);
    float t = v * (1.0f - s * (1.0f - f));
    switch (i) {
    case 0: rgb[0] = v; rgb[1] = t; rgb[2] = p; break;
    case 1: rgb[0] = q; rgb[1] = v; rgb[2] = p; break;
    case 2: rgb[0] = p; rgb[1] = v; rgb[2] = t; break;
    case 3: rgb[0] = p; rgb[1] = q; rgb[2] = v; break;
    case 4: rgb[0] = t; rgb[1] = p; rgb[2] = v; break;
    default: rgb[0] = v; rgb[1] = p; rgb[2] = q; break;
    }
}

struct Canvas {
    float* rgb;   // region-sized RGB plane
    int w, h;
    int64_t x0, y0; // global origin

    // Alpha-composite `color` where coverage > 0.
    inline void blend(int gx, int gy, float cov, const float color[3]) {
        int lx = static_cast<int>(gx - x0), ly = static_cast<int>(gy - y0);
        if (lx < 0 || ly < 0 || lx >= w || ly >= h || cov <= 0.0f) return;
        float* px = rgb + (static_cast<size_t>(ly) * w + lx) * 3;
        for (int c = 0; c < 3; ++c)
            px[c] += (color[c] - px[c]) * cov;
    }
};

} // namespace

MarkType markTypeFromString(const std::string& s) {
    if (s == "dot" || s == "circle") return MarkType::Dot;
    if (s == "square") return MarkType::Square;
    if (s == "polygon") return MarkType::Polygon;
    if (s == "line" || s == "stroke") return MarkType::Line;
    throw std::runtime_error("unknown markType: " + s);
}

MarkColorMode markColorModeFromString(const std::string& s) {
    if (s == "image") return MarkColorMode::Image;
    if (s == "fixed") return MarkColorMode::Fixed;
    if (s == "jitter" || s == "random") return MarkColorMode::Jitter;
    if (s == "buckets") return MarkColorMode::Buckets;
    if (s == "primaries") return MarkColorMode::Primaries;
    throw std::runtime_error("unknown colorMode: " + s);
}

Pointillist::Pointillist(PointillistParams p) : p_(std::move(p)) {
    p_.sizeMin = std::clamp(p_.sizeMin, 0.5f, 64.0f);
    p_.sizeMax = std::clamp(std::max(p_.sizeMax, p_.sizeMin), 0.5f, 64.0f);
    p_.vertices = std::clamp(p_.vertices, 3, 12);
    p_.warpMin = std::clamp(p_.warpMin, 0.0f, 1.0f);
    p_.warpMax = std::clamp(std::max(p_.warpMax, p_.warpMin), 0.0f, 1.0f);
    p_.lengthMin = std::clamp(p_.lengthMin, 1.0f, 256.0f);
    p_.lengthMax = std::clamp(std::max(p_.lengthMax, p_.lengthMin), 1.0f, 256.0f);
    p_.segments = std::clamp(p_.segments, 1, 8);
    p_.spacingMin = std::clamp(p_.spacingMin, 1.0f, 128.0f);
    p_.spacingMax = std::clamp(std::max(p_.spacingMax, p_.spacingMin), 1.0f, 256.0f);
    p_.phases = std::clamp(p_.phases, 1, 4);
    p_.jitter = std::clamp(p_.jitter, 0.0f, 1.0f);
    p_.buckets = std::clamp(p_.buckets, 3, 12);
    p_.bucketSaturation = std::clamp(p_.bucketSaturation, 0.0f, 1.0f);

    cellSize_ = std::max(16.0f, p_.spacingMax);
    // Candidates at maximum density (one per spacingMin^2 cell area); each
    // candidate survives with probability density(tone)/densityMax.
    candidatesPerCell_ =
        cellSize_ * cellSize_ / (p_.spacingMin * p_.spacingMin);
}

float Pointillist::maxExtent() const {
    if (p_.markType == MarkType::Line)
        return p_.lengthMax + p_.sizeMax + 2.0f;
    return p_.sizeMax * (1.0f + p_.warpMax) + 2.0f;
}

int Pointillist::lumaMarginFor(int64_t /*imageWidth*/) const {
    return std::clamp(static_cast<int>(std::ceil(maxExtent())), 4, 384);
}

void Pointillist::render(const RenderRegion& r, const float* /*lumaEnc*/,
                         float* out) const {
    const int w = r.width, h = r.height;
    const int m = r.lumaMargin;
    const int stride = r.lumaStride;
    const float* ctx = r.colorCtx;
    if (!ctx || m <= 0) { // color context missing: emit no-op deltas
        std::fill(out, out + static_cast<size_t>(w) * h * 3, 0.0f);
        return;
    }
    auto ctxAt = [&](int64_t gx, int64_t gy) -> const float* {
        // Global pixel -> padded-plane sample (edge behavior handled by the
        // plane itself; indices here are clamped to the plane bounds).
        int64_t lx = std::clamp<int64_t>(gx - r.x0 + m, 0, stride - 1);
        int64_t ly = std::clamp<int64_t>(gy - r.y0 + m, 0,
                                         static_cast<int64_t>(h) + 2 * m - 1);
        return ctx + (ly * stride + lx) * 3;
    };

    // Canvas: paper color or the photo itself (overpaint).
    std::vector<float> canvas(static_cast<size_t>(w) * h * 3);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            float* px = canvas.data() + (static_cast<size_t>(y) * w + x) * 3;
            if (p_.overpaint) {
                const float* src = ctx + ((static_cast<size_t>(y) + m) * stride +
                                          static_cast<size_t>(x) + m) * 3;
                px[0] = src[0]; px[1] = src[1]; px[2] = src[2];
            } else {
                px[0] = p_.background[0];
                px[1] = p_.background[1];
                px[2] = p_.background[2];
            }
        }
    Canvas cv{canvas.data(), w, h, r.x0, r.y0};

    // Drafts render on a decimated raster; the pixel-unit placement params
    // (spacing, size, length) scale down so the draft depicts the same
    // stipple structure the exact render resolves to, floored to bound the
    // mark count. Exact renders (rs==1) keep the original values bit-exactly.
    const double rs = (r.draft && r.renderScale > 0.0f && r.renderScale < 1.0f)
                          ? r.renderScale
                          : 1.0;
    float spMin = p_.spacingMin, spMax = p_.spacingMax;
    float szMin = p_.sizeMin, szMax = p_.sizeMax;
    float lnMin = p_.lengthMin, lnMax = p_.lengthMax;
    float cell = cellSize_, cand = candidatesPerCell_;
    if (rs < 1.0) {
        const float f = static_cast<float>(rs);
        spMin = std::max(2.0f, p_.spacingMin * f);
        spMax = std::max(spMin, p_.spacingMax * f);
        szMin = std::max(0.6f, p_.sizeMin * f);
        szMax = std::max(szMin, p_.sizeMax * f);
        lnMin = std::max(2.0f, p_.lengthMin * f);
        lnMax = std::max(lnMin, p_.lengthMax * f);
        cell = std::max(8.0f, spMax);
        cand = cell * cell / (spMin * spMin);
    }
    const float ext = (p_.markType == MarkType::Line)
                          ? lnMax + szMax + 2.0f
                          : szMax * (1.0f + p_.warpMax) + 2.0f;
    auto c0x = static_cast<int64_t>(std::floor((static_cast<float>(r.x0) - ext) / cell));
    auto c1x = static_cast<int64_t>(std::floor((static_cast<float>(r.x0 + w) + ext) / cell));
    auto c0y = static_cast<int64_t>(std::floor((static_cast<float>(r.y0) - ext) / cell));
    auto c1y = static_cast<int64_t>(std::floor((static_cast<float>(r.y0 + h) + ext) / cell));
    int maxCand = std::min(static_cast<int>(cand) + 1, 512);
    float sMin2 = spMin * spMin;
    float imgCx = static_cast<float>(r.imageWidth) * 0.5f;
    float imgCy = static_cast<float>(r.imageHeight) * 0.5f;

    for (int phase = 0; phase < p_.phases; ++phase) {
        for (int64_t cy = c0y; cy <= c1y; ++cy) {
            for (int64_t cx = c0x; cx <= c1x; ++cx) {
                Pcg32 rng(hashCoords(p_.seed, cx, cy,
                                     9000u + static_cast<uint64_t>(phase)));
                int n = poisson(rng, cand);
                n = std::min(n, maxCand);
                for (int k = 0; k < n; ++k) {
                    float gx = (static_cast<float>(cx) + rng.u01()) * cell;
                    float gy = (static_cast<float>(cy) + rng.u01()) * cell;
                    float u = rng.u01();
                    float size = rng.range(szMin, szMax);
                    float rot = rng.u01() * kTwoPi;
                    float jr = rng.gauss(), jg = rng.gauss(), jb = rng.gauss();
                    float angJit = rng.range(-1.0f, 1.0f);
                    float lineLen = rng.range(lnMin, lnMax);
                    float markWarp = rng.range(p_.warpMin, p_.warpMax);
                    // Draw per-segment wobble up front so RNG consumption is
                    // identical regardless of acceptance (determinism).
                    float wobble[8];
                    for (int s = 0; s < 8; ++s) wobble[s] = rng.gauss();

                    // Tone-adaptive acceptance: local density interpolates
                    // 1/spacing^2 between max (dense) and min (sparse).
                    auto gxi = static_cast<int64_t>(gx);
                    auto gyi = static_cast<int64_t>(gy);
                    const float* cpx = ctxAt(gxi, gyi);
                    float tone = 0.2126f * cpx[0] + 0.7152f * cpx[1] +
                                 0.0722f * cpx[2];
                    float t = p_.invertTone ? 1.0f - tone : tone;
                    // Spacing interpolates linearly with tone (t=0 dark ->
                    // spacingMin); density is 1/spacing^2. Acceptance is the
                    // ratio to the maximum candidate density 1/spacingMin^2.
                    float s = spMin + (spMax - spMin) * t;
                    if (u >= sMin2 / (s * s)) continue;

                    // Mark color.
                    float color[3];
                    if (p_.colorMode == MarkColorMode::Fixed) {
                        color[0] = p_.markColor[0];
                        color[1] = p_.markColor[1];
                        color[2] = p_.markColor[2];
                    } else {
                        color[0] = cpx[0];
                        color[1] = cpx[1];
                        color[2] = cpx[2];
                        if (p_.colorMode == MarkColorMode::Jitter) {
                            color[0] += p_.jitter * 0.25f * jr;
                            color[1] += p_.jitter * 0.25f * jg;
                            color[2] += p_.jitter * 0.25f * jb;
                            for (float& c : color) c = std::clamp(c, 0.0f, 1.0f);
                        } else if (p_.colorMode == MarkColorMode::Primaries) {
                            // Per-mark channel dither: independent rolls
                            // against the local color put every mark on an
                            // RGB-cube corner. Hash-derived uniforms keyed
                            // to the mark, not the RNG stream, so other
                            // draws stay untouched.
                            uint64_t mh = hashCoords(
                                p_.seed ^ (static_cast<uint64_t>(k) *
                                           0x9E3779B97F4A7C15ull),
                                cx, cy, 500u + static_cast<uint64_t>(phase));
                            for (int c = 0; c < 3; ++c)
                                color[c] =
                                    u01(hashCoords(mh, c, 1)) < color[c]
                                        ? 1.0f
                                        : 0.0f;
                        } else if (p_.colorMode == MarkColorMode::Buckets) {
                            // Snap hue to the nearest bucket center and push
                            // saturation up, so a downstream B&W mixer can
                            // wash any bucket to white or crush it to black.
                            float hsv[3];
                            rgbToHsv(color, hsv);
                            float nb = static_cast<float>(p_.buckets);
                            hsv[0] = std::fmod(
                                std::floor(hsv[0] * nb + 0.5f) / nb, 1.0f);
                            hsv[1] = hsv[1] +
                                     (1.0f - hsv[1]) * p_.bucketSaturation;
                            hsvToRgb(hsv, color);
                        }
                    }

                    if (p_.markType == MarkType::Line) {
                        float dir;
                        if (p_.radial) {
                            dir = std::atan2(gy - imgCy, gx - imgCx) + kPi / 2.0f;
                        } else {
                            dir = p_.angleDeg * kPi / 180.0f;
                        }
                        dir += angJit * p_.angleRange * kPi / 180.0f;
                        float hw = size * 0.5f;
                        float segLen = lineLen / static_cast<float>(p_.segments);
                        float ax = gx, ay = gy, theta = dir;
                        for (int s = 0; s < p_.segments; ++s) {
                            theta += markWarp * wobble[s] * 0.6f;
                            float bx = ax + std::cos(theta) * segLen;
                            float by = ay + std::sin(theta) * segLen;
                            int px0 = static_cast<int>(std::floor(std::min(ax, bx) - hw - 1));
                            int px1 = static_cast<int>(std::ceil(std::max(ax, bx) + hw + 1));
                            int py0 = static_cast<int>(std::floor(std::min(ay, by) - hw - 1));
                            int py1 = static_cast<int>(std::ceil(std::max(ay, by) + hw + 1));
                            for (int py = py0; py <= py1; ++py)
                                for (int px = px0; px <= px1; ++px) {
                                    float d = std::sqrt(dist2Segment(
                                        static_cast<float>(px), static_cast<float>(py),
                                        ax, ay, bx, by));
                                    float cov = std::clamp(hw - d + 0.5f, 0.0f, 1.0f);
                                    cv.blend(px, py, cov, color);
                                }
                            ax = bx;
                            ay = by;
                        }
                    } else {
                        // Dot / square / polygon.
                        float reach = size * (1.0f + markWarp);
                        int px0 = static_cast<int>(std::floor(gx - reach - 1));
                        int px1 = static_cast<int>(std::ceil(gx + reach + 1));
                        int py0 = static_cast<int>(std::floor(gy - reach - 1));
                        int py1 = static_cast<int>(std::ceil(gy + reach + 1));
                        int nv = p_.markType == MarkType::Square ? 4 : p_.vertices;
                        float markRot =
                            p_.markType == MarkType::Dot
                                ? 0.0f
                                : p_.angleDeg * kPi / 180.0f +
                                      angJit * p_.angleRange * kPi / 180.0f;
                        for (int py = py0; py <= py1; ++py) {
                            float fy = static_cast<float>(py) - gy;
                            for (int px = px0; px <= px1; ++px) {
                                float fx = static_cast<float>(px) - gx;
                                float d = std::sqrt(fx * fx + fy * fy);
                                float radius;
                                if (p_.markType == MarkType::Dot) {
                                    radius = size;
                                } else {
                                    float theta = std::atan2(fy, fx);
                                    radius = polygonRadius(theta, markRot, nv, size);
                                }
                                if (markWarp > 0.0f && d > 1e-4f) {
                                    // Radial warble keyed to the mark, not
                                    // the pixel, so the outline is stable.
                                    float theta = std::atan2(fy, fx);
                                    float n1 = std::sin(theta * 3.0f + rot) +
                                               0.5f * std::sin(theta * 5.0f - rot);
                                    radius *= 1.0f + 0.25f * markWarp * n1;
                                }
                                float cov = std::clamp(radius - d + 0.5f, 0.0f, 1.0f);
                                cv.blend(px, py, cov, color);
                            }
                        }
                    }
                }
            }
        }
    }

    // Delta output: canvas minus the underlying image.
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            size_t i = static_cast<size_t>(y) * w + x;
            const float* img = ctx + ((static_cast<size_t>(y) + m) * stride +
                                      static_cast<size_t>(x) + m) * 3;
            for (int c = 0; c < 3; ++c)
                out[i * 3 + c] = canvas[i * 3 + c] - img[c];
        }
}

} // namespace grain
