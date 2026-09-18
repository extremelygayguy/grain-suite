#include "grain/blur_layer.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <vector>

namespace grain {

namespace {
constexpr float kPi = 3.14159265358979323846f;
} // namespace

BlurMode blurModeFromString(const std::string& s) {
    if (s == "gaussian") return BlurMode::Gaussian;
    if (s == "bokeh") return BlurMode::Bokeh;
    if (s == "motion") return BlurMode::Motion;
    if (s == "spin") return BlurMode::Spin;
    if (s == "zoom") return BlurMode::Zoom;
    if (s == "surface") return BlurMode::Surface;
    if (s == "kuwahara") return BlurMode::Kuwahara;
    throw std::runtime_error("unknown blur mode: " + s);
}

float effectiveBlurRadius(BlurMode mode, float radius) {
    float r = std::clamp(radius, 0.5f, 64.0f);
    if (mode == BlurMode::Surface || mode == BlurMode::Kuwahara)
        r = std::min(r, 16.0f); // O(r^2) kernels
    if (mode == BlurMode::Kuwahara)
        // Kuwahara's quadrant window is the only thing radius controls;
        // nothing downstream uses a fractional value, so the canonical
        // effective value is already the integer window it resolves to.
        r = std::clamp(std::ceil(r), 1.0f, 16.0f);
    return r;
}

BlurLayer::BlurLayer(BlurLayerParams p) : p_(p) {
    p_.radius = effectiveBlurRadius(p_.mode, p_.radius);
    p_.threshold = std::clamp(p_.threshold, 0.01f, 1.0f);
    p_.highlightBoost = std::clamp(p_.highlightBoost, 1.0f, 3.0f);
}

int BlurLayer::lumaMarginFor(int64_t /*imageWidth*/) const {
    int m;
    switch (p_.mode) {
    case BlurMode::Gaussian:
        m = static_cast<int>(std::ceil(1.5f * p_.radius)) + 2; // 3 sigma
        break;
    case BlurMode::Spin:
    case BlurMode::Zoom:
        m = 128; // path reach grows with distance from center; capped
        break;
    default:
        m = static_cast<int>(std::ceil(p_.radius)) + 2;
    }
    return std::clamp(m, 4, 384);
}

void BlurLayer::render(const RenderRegion& r, const float* /*lumaEnc*/,
                       float* out) const {
    const int w = r.width, h = r.height;
    const int m = r.lumaMargin;
    const int stride = r.lumaStride;
    const float* ctx = r.colorCtx;
    if (!ctx || m <= 0) {
        std::fill(out, out + static_cast<size_t>(w) * h * 3, 0.0f);
        return;
    }
    const int P = w + 2 * m, Q = h + 2 * m;
    // Offsets are capped at the layer's OWN margin request (a stack-level
    // constant), never the possibly-larger provided margin — this keeps
    // sampling identical for every tiling.
    const int cap = std::min(m, lumaMarginFor(r.imageWidth));

    auto sample = [&](int px, int py, int c) -> float {
        int x = std::clamp(px + m, 0, P - 1);
        int y = std::clamp(py + m, 0, Q - 1);
        return ctx[(static_cast<size_t>(y) * stride + x) * 3 + c];
    };
    auto writeDelta = [&](int x, int y, const float b[3]) {
        size_t o = (static_cast<size_t>(y) * w + x) * 3;
        for (int c = 0; c < 3; ++c)
            out[o + c] = b[c] - sample(x, y, c);
    };

    if (p_.mode == BlurMode::Gaussian) {
        float sigma = p_.radius * 0.5f;
        int K = std::min(cap, std::max(1, static_cast<int>(std::ceil(3.0f * sigma))));
        std::vector<float> kernel(static_cast<size_t>(K) + 1);
        float ksum = 0.0f;
        for (int i = 0; i <= K; ++i) {
            kernel[static_cast<size_t>(i)] =
                std::exp(-0.5f * i * i / (sigma * sigma));
            ksum += kernel[static_cast<size_t>(i)] * (i == 0 ? 1.0f : 2.0f);
        }
        for (float& k : kernel) k /= ksum;
        // horizontal pass over the rows the vertical pass needs
        std::vector<float> hpass(static_cast<size_t>(w) * (h + 2 * K) * 3);
        for (int y = -K; y < h + K; ++y)
            for (int x = 0; x < w; ++x)
                for (int c = 0; c < 3; ++c) {
                    float acc = kernel[0] * sample(x, y, c);
                    for (int i = 1; i <= K; ++i)
                        acc += kernel[static_cast<size_t>(i)] *
                               (sample(x - i, y, c) + sample(x + i, y, c));
                    hpass[((static_cast<size_t>(y + K)) * w + x) * 3 + c] = acc;
                }
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                float b[3];
                for (int c = 0; c < 3; ++c) {
                    float acc = kernel[0] *
                                hpass[((static_cast<size_t>(y + K)) * w + x) * 3 + c];
                    for (int i = 1; i <= K; ++i)
                        acc += kernel[static_cast<size_t>(i)] *
                               (hpass[((static_cast<size_t>(y + K - i)) * w + x) * 3 + c] +
                                hpass[((static_cast<size_t>(y + K + i)) * w + x) * 3 + c]);
                    b[c] = acc;
                }
                writeDelta(x, y, b);
            }
        return;
    }

    if (p_.mode == BlurMode::Bokeh) {
        int R = std::min(cap, static_cast<int>(std::ceil(p_.radius)));
        std::vector<std::pair<int, int>> taps;
        for (int dy = -R; dy <= R; ++dy)
            for (int dx = -R; dx <= R; ++dx)
                if (static_cast<float>(dx * dx + dy * dy) <=
                    p_.radius * p_.radius)
                    taps.push_back({dx, dy});
        // Deterministic thinning for very large discs.
        int strideTaps = 1 + static_cast<int>(taps.size()) / 240;
        float boost = p_.highlightBoost;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                float acc[3] = {0, 0, 0};
                int n = 0;
                for (size_t t = 0; t < taps.size();
                     t += static_cast<size_t>(strideTaps), ++n)
                    for (int c = 0; c < 3; ++c) {
                        float v = sample(x + taps[t].first,
                                         y + taps[t].second, c);
                        acc[c] += boost > 1.0f ? std::pow(v, 1.0f / boost) : v;
                    }
                float b[3];
                for (int c = 0; c < 3; ++c) {
                    float v = acc[c] / static_cast<float>(n);
                    b[c] = boost > 1.0f ? std::pow(v, boost) : v;
                }
                writeDelta(x, y, b);
            }
        return;
    }

    if (p_.mode == BlurMode::Motion) {
        float ca = std::cos(p_.angle * kPi / 180.0f);
        float sa = std::sin(p_.angle * kPi / 180.0f);
        int Lfloor = std::min(cap, static_cast<int>(std::floor(p_.radius)));
        int Lceil = std::min(cap, static_cast<int>(std::ceil(p_.radius)));
        float frac = p_.radius - std::floor(p_.radius);
        if (Lceil == Lfloor || frac <= 0.0f) {
            // Exact integer radius (or both ends clamped to the same cap):
            // the original single-kernel accumulation, unchanged, so an
            // integer radius keeps its exact prior output.
            int L = Lceil;
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x) {
                    float acc[3] = {0, 0, 0};
                    int n = 0;
                    for (int t = -L; t <= L; ++t, ++n) {
                        int dx = static_cast<int>(std::lround(ca * t));
                        int dy = static_cast<int>(std::lround(sa * t));
                        for (int c = 0; c < 3; ++c)
                            acc[c] += sample(x + dx, y + dy, c);
                    }
                    float b[3] = {acc[0] / n, acc[1] / n, acc[2] / n};
                    writeDelta(x, y, b);
                }
            return;
        }
        // Fractional radius: compute both the floor-length and
        // ceil-length kernel results — sampling the ceil kernel's taps
        // once and accumulating each into whichever kernel(s) it belongs
        // to — then linearly interpolate the two means by the fractional
        // part, so 6.01 and 6.99 consume visibly different support instead
        // of both truncating to the same ceil(radius) length.
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                float accFloor[3] = {0, 0, 0};
                float accCeil[3] = {0, 0, 0};
                int nFloor = 0, nCeil = 0;
                for (int t = -Lceil; t <= Lceil; ++t) {
                    int dx = static_cast<int>(std::lround(ca * t));
                    int dy = static_cast<int>(std::lround(sa * t));
                    float v[3];
                    for (int c = 0; c < 3; ++c) v[c] = sample(x + dx, y + dy, c);
                    for (int c = 0; c < 3; ++c) accCeil[c] += v[c];
                    ++nCeil;
                    if (t >= -Lfloor && t <= Lfloor) {
                        for (int c = 0; c < 3; ++c) accFloor[c] += v[c];
                        ++nFloor;
                    }
                }
                float b[3];
                for (int c = 0; c < 3; ++c) {
                    float bFloor = accFloor[c] / static_cast<float>(nFloor);
                    float bCeil = accCeil[c] / static_cast<float>(nCeil);
                    b[c] = bFloor + (bCeil - bFloor) * frac;
                }
                writeDelta(x, y, b);
            }
        return;
    }

    if (p_.mode == BlurMode::Spin || p_.mode == BlurMode::Zoom) {
        double cx = static_cast<double>(r.imageWidth) * 0.5;
        double cy = static_cast<double>(r.imageHeight) * 0.5;
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                double gx = static_cast<double>(r.x0 + x);
                double gy = static_cast<double>(r.y0 + y);
                double vx = gx - cx, vy = gy - cy;
                float acc[3] = {0, 0, 0};
                int n = 0;
                const int taps = 25;
                for (int t = 0; t < taps; ++t) {
                    double f = (static_cast<double>(t) / (taps - 1)) - 0.5;
                    double sxp, syp;
                    if (p_.mode == BlurMode::Spin) {
                        double phi = f * p_.radius * kPi / 180.0;
                        double cp = std::cos(phi), sp = std::sin(phi);
                        sxp = cx + vx * cp - vy * sp;
                        syp = cy + vx * sp + vy * cp;
                    } else {
                        double sc = 1.0 + f * (p_.radius / 100.0);
                        sxp = cx + vx * sc;
                        syp = cy + vy * sc;
                    }
                    int dx = static_cast<int>(std::lround(sxp - gx));
                    int dy = static_cast<int>(std::lround(syp - gy));
                    dx = std::clamp(dx, -cap, cap);
                    dy = std::clamp(dy, -cap, cap);
                    for (int c = 0; c < 3; ++c)
                        acc[c] += sample(x + dx, y + dy, c);
                    ++n;
                }
                float b[3] = {acc[0] / n, acc[1] / n, acc[2] / n};
                writeDelta(x, y, b);
            }
        return;
    }

    if (p_.mode == BlurMode::Surface) {
        int R = std::min(cap, static_cast<int>(std::ceil(p_.radius)));
        float sigma = p_.radius * 0.5f;
        float invT2 = 1.0f / (2.0f * p_.threshold * p_.threshold);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                float cLuma = 0.2126f * sample(x, y, 0) +
                              0.7152f * sample(x, y, 1) +
                              0.0722f * sample(x, y, 2);
                float acc[3] = {0, 0, 0};
                float wsum = 0.0f;
                for (int dy = -R; dy <= R; ++dy)
                    for (int dx = -R; dx <= R; ++dx) {
                        float sr = sample(x + dx, y + dy, 0);
                        float sg = sample(x + dx, y + dy, 1);
                        float sb = sample(x + dx, y + dy, 2);
                        float l = 0.2126f * sr + 0.7152f * sg + 0.0722f * sb;
                        float d = l - cLuma;
                        float wgt = std::exp(-0.5f * (dx * dx + dy * dy) /
                                             (sigma * sigma)) *
                                    std::exp(-d * d * invT2);
                        acc[0] += sr * wgt;
                        acc[1] += sg * wgt;
                        acc[2] += sb * wgt;
                        wsum += wgt;
                    }
                float b[3] = {acc[0] / wsum, acc[1] / wsum, acc[2] / wsum};
                writeDelta(x, y, b);
            }
        return;
    }

    // Kuwahara: mean color of the least-varying quadrant.
    int R = std::min(cap, std::max(1, static_cast<int>(std::ceil(p_.radius))));
    const int qx0[4] = {-R, 0, -R, 0};
    const int qy0[4] = {-R, -R, 0, 0};
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            float bestVar = 1e9f;
            float best[3] = {0, 0, 0};
            for (int q = 0; q < 4; ++q) {
                float sum[3] = {0, 0, 0};
                float lsum = 0.0f, l2sum = 0.0f;
                int n = 0;
                for (int dy = qy0[q]; dy <= qy0[q] + R; ++dy)
                    for (int dx = qx0[q]; dx <= qx0[q] + R; ++dx, ++n) {
                        float sr = sample(x + dx, y + dy, 0);
                        float sg = sample(x + dx, y + dy, 1);
                        float sb = sample(x + dx, y + dy, 2);
                        sum[0] += sr;
                        sum[1] += sg;
                        sum[2] += sb;
                        float l = 0.2126f * sr + 0.7152f * sg + 0.0722f * sb;
                        lsum += l;
                        l2sum += l * l;
                    }
                float inv = 1.0f / static_cast<float>(n);
                float var = l2sum * inv - (lsum * inv) * (lsum * inv);
                if (var < bestVar) {
                    bestVar = var;
                    best[0] = sum[0] * inv;
                    best[1] = sum[1] * inv;
                    best[2] = sum[2] * inv;
                }
            }
            writeDelta(x, y, best);
        }
}

} // namespace grain
