#include "grain/ink_stipple.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <vector>

#include "core/rng.h"

namespace grain {

namespace {

// Smooth lattice value noise for the ripple displacement field (uniform
// [-1,1]-ish, smoothstep-interpolated, pure function of coordinates).
float latticeNoise(uint64_t seed, uint64_t stream, float u, float v) {
    float fu = std::floor(u), fv = std::floor(v);
    auto i = static_cast<int64_t>(fu);
    auto j = static_cast<int64_t>(fv);
    float tu = u - fu, tv = v - fv;
    tu = tu * tu * (3.0f - 2.0f * tu);
    tv = tv * tv * (3.0f - 2.0f * tv);
    auto val = [&](int64_t a, int64_t b) {
        return u01(hashCoords(seed, a, b, stream)) * 2.0f - 1.0f;
    };
    float a = val(i, j) + (val(i + 1, j) - val(i, j)) * tu;
    float b = val(i, j + 1) + (val(i + 1, j + 1) - val(i, j + 1)) * tu;
    return a + (b - a) * tv;
}

void rgbToHsvLocal(const float* rgb, float* hsv) {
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

void hsvToRgbLocal(const float* hsv, float* rgb) {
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

} // namespace

InkColorMode inkColorModeFromString(const std::string& s) {
    if (s == "fixed") return InkColorMode::Fixed;
    if (s == "image") return InkColorMode::Image;
    if (s == "primaries") return InkColorMode::Primaries;
    if (s == "buckets") return InkColorMode::Primaries; // legacy alias
    throw std::runtime_error("unknown inkMode: " + s);
}

StippleNoise stippleNoiseFromString(const std::string& s) {
    if (s == "white") return StippleNoise::White;
    if (s == "blue") return StippleNoise::Blue;
    if (s == "pink") return StippleNoise::Pink;
    if (s == "value" || s == "lattice") return StippleNoise::Value;
    throw std::runtime_error("unknown noiseType: " + s);
}

InkStipple::InkStipple(InkStippleParams p) : p_(std::move(p)) {
    p_.blurRadius = std::clamp(p_.blurRadius, 0.0f, 12.0f); // 0 = pre-blur off
    p_.lift = std::clamp(p_.lift, 0.0f, 0.8f);
    p_.noiseAmount = std::clamp(p_.noiseAmount, 0.0f, 2.0f);
    p_.noiseScale = std::clamp(p_.noiseScale, 1.0f, 64.0f);
    p_.minRadius = std::clamp(p_.minRadius, 0.0f, 6.0f);
    p_.rippleAmount = std::clamp(p_.rippleAmount, 0.0f, 8.0f);
    p_.rippleScale = std::clamp(p_.rippleScale, 2.0f, 64.0f);
    p_.sharpen = std::clamp(p_.sharpen, 0.0f, 2.0f);
}

int InkStipple::lumaMarginFor(int64_t /*imageWidth*/) const {
    float sigma = p_.blurRadius * 0.5f;
    int m = static_cast<int>(std::ceil(3.0f * sigma)) +
            static_cast<int>(std::ceil(p_.minRadius)) +
            static_cast<int>(std::ceil(p_.rippleAmount)) + 3;
    return std::clamp(m, 6, 384);
}

void InkStipple::render(const RenderRegion& r, const float* lumaEnc,
                        float* out) const {
    const int w = r.width, h = r.height;
    const int m = r.lumaMargin;
    const int stride = r.lumaStride;
    const float* ctx = r.colorCtx;
    if (!ctx || m <= 0) {
        std::fill(out, out + static_cast<size_t>(w) * h * 3, 0.0f);
        return;
    }
    if (p_.inkMode == InkColorMode::Primaries) {
        renderPrimaries(r, out);
        return;
    }
    const int P = w + 2 * m, Q = h + 2 * m; // padded plane dims

    // 1. Gaussian blur of luma (separable) over the padded plane.
    //    Radius 0 = pre-blur off: the chain reads the source tone
    //    directly and both convolution passes are skipped.
    // Drafts render on a decimated raster; the pixel-unit stipple params
    // scale down so the draft depicts the structure the exact render
    // resolves to. Exact renders (rs==1) keep the values bit-exactly.
    const double rs = (r.draft && r.renderScale > 0.0f && r.renderScale < 1.0f)
                          ? r.renderScale
                          : 1.0;
    const float blurR = static_cast<float>(p_.blurRadius * rs);
    const float noiseSc = std::max(1.0f, static_cast<float>(p_.noiseScale * rs));
    const float minRad = static_cast<float>(p_.minRadius * rs);
    const float rippAmt = static_cast<float>(p_.rippleAmount * rs);
    const float rippSc = std::max(1.0f, static_cast<float>(p_.rippleScale * rs));
    float sigma = blurR * 0.5f;
    std::vector<float> blurred(static_cast<size_t>(P) * Q);
    if (sigma <= 0.0f) {
        for (int y = 0; y < Q; ++y)
            std::copy_n(lumaEnc + static_cast<size_t>(y) * stride, P,
                        blurred.data() + static_cast<size_t>(y) * P);
    } else {
        int K = std::max(1, static_cast<int>(std::ceil(3.0f * sigma)));
        std::vector<float> kernel(static_cast<size_t>(K) + 1);
        float ksum = 0.0f;
        for (int i = 0; i <= K; ++i) {
            kernel[static_cast<size_t>(i)] =
                std::exp(-0.5f * i * i / (sigma * sigma));
            ksum += kernel[static_cast<size_t>(i)] * (i == 0 ? 1.0f : 2.0f);
        }
        for (float& k : kernel) k /= ksum;

        std::vector<float> hpass(static_cast<size_t>(P) * Q);
        for (int y = 0; y < Q; ++y) {
            const float* lrow = lumaEnc + static_cast<size_t>(y) * stride;
            float* hrow = hpass.data() + static_cast<size_t>(y) * P;
            for (int x = 0; x < P; ++x) {
                float acc = kernel[0] * lrow[x];
                for (int i = 1; i <= K; ++i)
                    acc += kernel[static_cast<size_t>(i)] *
                           (lrow[std::max(x - i, 0)] +
                            lrow[std::min(x + i, P - 1)]);
                hrow[x] = acc;
            }
        }
        for (int y = 0; y < Q; ++y)
            for (int x = 0; x < P; ++x) {
                float acc = kernel[0] * hpass[static_cast<size_t>(y) * P + x];
                for (int i = 1; i <= K; ++i)
                    acc += kernel[static_cast<size_t>(i)] *
                           (hpass[static_cast<size_t>(std::max(y - i, 0)) * P + x] +
                            hpass[static_cast<size_t>(std::min(y + i, Q - 1)) * P + x]);
                blurred[static_cast<size_t>(y) * P + x] = acc;
            }
    }

    // 2-4. Output-black lift, seed noise, Hard Mix threshold. Ink mask:
    // 1 = ink. P(ink) rises as tone falls; the lift keeps deep shadows
    // dotted instead of solid. The noise field chosen here is the genesis
    // of the dot pattern.
    auto seedNoise = [&](int64_t gx, int64_t gy) -> float {
        switch (p_.noiseType) {
        case StippleNoise::White:
            return u01(hashCoords(p_.seed, gx, gy, 31)) - 0.5f;
        case StippleNoise::Blue: {
            // High-pass of white (center minus neighborhood mean): low
            // frequencies cancel, dots spread evenly.
            float c = u01(hashCoords(p_.seed, gx, gy, 31));
            float nb = 0.0f;
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx)
                    nb += u01(hashCoords(p_.seed, gx + dx, gy + dy, 31));
            return (c - nb / 9.0f) * 1.35f; // rescale to ~uniform spread
        }
        case StippleNoise::Pink: {
            // Octaves of smooth lattice noise ~ 1/f: dots drift together.
            float s = noiseSc;
            float v = latticeNoise(p_.seed, 41, gx / (4.0f * s), gy / (4.0f * s)) +
                      0.5f * latticeNoise(p_.seed, 42, gx / (2.0f * s), gy / (2.0f * s)) +
                      0.25f * latticeNoise(p_.seed, 43, gx / s, gy / s);
            return v * 0.45f;
        }
        case StippleNoise::Value:
            // Single-scale smooth cells: ink pools into soft blotches.
            return latticeNoise(p_.seed, 44, gx / noiseSc,
                                gy / noiseSc) * 0.5f;
        }
        return 0.0f;
    };
    std::vector<float> inkMask(static_cast<size_t>(P) * Q);
    for (int y = 0; y < Q; ++y) {
        int64_t gy = r.y0 - m + y;
        for (int x = 0; x < P; ++x) {
            int64_t gx = r.x0 - m + x;
            float tone = p_.lift +
                         blurred[static_cast<size_t>(y) * P + x] * (1.0f - p_.lift);
            float n = seedNoise(gx, gy) * p_.noiseAmount;
            inkMask[static_cast<size_t>(y) * P + x] =
                tone + n < 0.5f ? 1.0f : 0.0f;
        }
    }

    // 5. Minimum filter (roundness): dilate ink with a disc — specks
    // become round dots, adjacent dots merge organically.
    std::vector<float> grown = inkMask;
    int mr = static_cast<int>(std::ceil(minRad));
    if (mr > 0) {
        for (int y = 0; y < Q; ++y)
            for (int x = 0; x < P; ++x) {
                float best = 0.0f;
                for (int dy = -mr; dy <= mr && best < 1.0f; ++dy) {
                    int yy = std::clamp(y + dy, 0, Q - 1);
                    for (int dx = -mr; dx <= mr; ++dx) {
                        if (static_cast<float>(dx * dx + dy * dy) >
                            minRad * minRad)
                            continue;
                        int xx = std::clamp(x + dx, 0, P - 1);
                        if (inkMask[static_cast<size_t>(yy) * P + xx] > 0.5f) {
                            best = 1.0f;
                            break;
                        }
                    }
                }
                grown[static_cast<size_t>(y) * P + x] = best;
            }
    }

    // 6. Ripple: lattice-noise displacement turns circles into hand-inked
    // shapes. 7. Unsharp re-crisps the bilinear softening.
    std::vector<float> rippled(static_cast<size_t>(w + 2) * (h + 2));
    // Bilinear sampling in the GLOBAL frame: cell index and fraction are
    // derived from the global position (in double), so rounding is
    // bit-identical for any tiling; only then is the cell mapped to slice
    // indices.
    auto sampleGrown = [&](double gxp, double gyp) {
        double gi = std::floor(gxp), gj = std::floor(gyp);
        float tx = static_cast<float>(gxp - gi);
        float ty = static_cast<float>(gyp - gj);
        int x0i = std::clamp(
            static_cast<int>(gi - static_cast<double>(r.x0 - m)), 0, P - 1);
        int y0i = std::clamp(
            static_cast<int>(gj - static_cast<double>(r.y0 - m)), 0, Q - 1);
        int x1i = std::min(x0i + 1, P - 1), y1i = std::min(y0i + 1, Q - 1);
        float a = grown[static_cast<size_t>(y0i) * P + x0i];
        float b = grown[static_cast<size_t>(y0i) * P + x1i];
        float c = grown[static_cast<size_t>(y1i) * P + x0i];
        float d = grown[static_cast<size_t>(y1i) * P + x1i];
        return (a + (b - a) * tx) + ((c + (d - c) * tx) - (a + (b - a) * tx)) * ty;
    };
    for (int y = -1; y <= h; ++y) {
        int64_t gy = r.y0 + y;
        for (int x = -1; x <= w; ++x) {
            int64_t gx = r.x0 + x;
            float dx = 0.0f, dy = 0.0f;
            if (rippAmt > 0.0f) {
                dx = rippAmt *
                     latticeNoise(p_.seed, 71, gx / rippSc,
                                  gy / rippSc);
                dy = rippAmt *
                     latticeNoise(p_.seed, 72, gx / rippSc,
                                  gy / rippSc);
            }
            rippled[static_cast<size_t>(y + 1) * (w + 2) + (x + 1)] =
                sampleGrown(static_cast<double>(gx) + dx,
                            static_cast<double>(gy) + dy);
        }
    }

    // Composite: ink over paper (or over the photo), delta vs the image.
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            float v = rippled[static_cast<size_t>(y + 1) * (w + 2) + (x + 1)];
            if (p_.sharpen > 0.0f) {
                float nb = 0.0f;
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx)
                        nb += rippled[static_cast<size_t>(y + 1 + dy) * (w + 2) +
                                      (x + 1 + dx)];
                nb /= 9.0f;
                v = std::clamp(v + p_.sharpen * (v - nb), 0.0f, 1.0f);
            }
            const float* img = ctx + ((static_cast<size_t>(y) + m) * stride +
                                      static_cast<size_t>(x) + m) * 3;
            float ink[3] = {p_.ink[0], p_.ink[1], p_.ink[2]};
            if (p_.inkMode == InkColorMode::Image) {
                ink[0] = img[0];
                ink[1] = img[1];
                ink[2] = img[2];
            }
            size_t o = (static_cast<size_t>(y) * w + x) * 3;
            for (int c = 0; c < 3; ++c) {
                float paper = p_.overpaint ? img[c] : p_.paper[c];
                float canvas = paper + (ink[c] - paper) * v;
                out[o + c] = canvas - img[c];
            }
        }
    }
}

// Primaries: the full chain runs once per RGB channel with independent
// noise. Per-channel Hard Mix posterizes every pixel to an RGB-cube corner
// (R/G/B/C/M/Y/black/white); per-channel Minimum growth overlaps the three
// dot fields, fringing edges with secondaries — the local mixture of pure
// colors reconstructs the image, dither-style.
void InkStipple::renderPrimaries(const RenderRegion& r, float* out) const {
    const int w = r.width, h = r.height;
    const int m = r.lumaMargin;
    const int stride = r.lumaStride;
    const float* ctx = r.colorCtx;
    const int P = w + 2 * m, Q = h + 2 * m;

    // Drafts render on a decimated raster; the pixel-unit stipple params
    // scale down so the draft depicts the structure the exact render
    // resolves to. Exact renders (rs==1) keep the values bit-exactly.
    const double rs = (r.draft && r.renderScale > 0.0f && r.renderScale < 1.0f)
                          ? r.renderScale
                          : 1.0;
    const float blurR = static_cast<float>(p_.blurRadius * rs);
    const float noiseSc = std::max(1.0f, static_cast<float>(p_.noiseScale * rs));
    const float minRad = static_cast<float>(p_.minRadius * rs);
    const float rippAmt = static_cast<float>(p_.rippleAmount * rs);
    const float rippSc = std::max(1.0f, static_cast<float>(p_.rippleScale * rs));
    float sigma = blurR * 0.5f;
    int K = sigma <= 0.0f ? 0 : std::max(1, static_cast<int>(std::ceil(3.0f * sigma)));
    std::vector<float> kernel(static_cast<size_t>(K) + 1);
    if (K > 0) {
        float ksum = 0.0f;
        for (int i = 0; i <= K; ++i) {
            kernel[static_cast<size_t>(i)] =
                std::exp(-0.5f * i * i / (sigma * sigma));
            ksum += kernel[static_cast<size_t>(i)] * (i == 0 ? 1.0f : 2.0f);
        }
        for (float& k : kernel) k /= ksum;
    }

    auto seedNoiseCh = [&](int64_t gx, int64_t gy, int c) -> float {
        uint64_t s0 = 131 + static_cast<uint64_t>(c); // independent streams
        switch (p_.noiseType) {
        case StippleNoise::White:
            return u01(hashCoords(p_.seed, gx, gy, s0)) - 0.5f;
        case StippleNoise::Blue: {
            float cv = u01(hashCoords(p_.seed, gx, gy, s0));
            float nb = 0.0f;
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx)
                    nb += u01(hashCoords(p_.seed, gx + dx, gy + dy, s0));
            return (cv - nb / 9.0f) * 1.35f;
        }
        case StippleNoise::Pink: {
            float sc = noiseSc;
            uint64_t b = 400 + static_cast<uint64_t>(c) * 10;
            float v = latticeNoise(p_.seed, b + 1, gx / (4.0f * sc), gy / (4.0f * sc)) +
                      0.5f * latticeNoise(p_.seed, b + 2, gx / (2.0f * sc), gy / (2.0f * sc)) +
                      0.25f * latticeNoise(p_.seed, b + 3, gx / sc, gy / sc);
            return v * 0.45f;
        }
        case StippleNoise::Value:
            return latticeNoise(p_.seed, 440 + static_cast<uint64_t>(c),
                                gx / noiseSc, gy / noiseSc) * 0.5f;
        }
        return 0.0f;
    };

    std::vector<float> hpass(static_cast<size_t>(P) * Q);
    std::vector<float> blurred(static_cast<size_t>(P) * Q);
    std::vector<float> inkMask(static_cast<size_t>(P) * Q);
    std::array<std::vector<float>, 3> grown;
    int mr = static_cast<int>(std::ceil(minRad));

    for (int c = 0; c < 3; ++c) {
        if (K == 0) { // pre-blur off: read the channel directly
            for (int y = 0; y < Q; ++y) {
                const float* crow = ctx + static_cast<size_t>(y) * stride * 3;
                for (int x = 0; x < P; ++x)
                    blurred[static_cast<size_t>(y) * P + x] =
                        crow[static_cast<size_t>(x) * 3 + c];
            }
        } else {
        // blur channel c
        for (int y = 0; y < Q; ++y) {
            const float* crow = ctx + static_cast<size_t>(y) * stride * 3;
            float* hrow = hpass.data() + static_cast<size_t>(y) * P;
            for (int x = 0; x < P; ++x) {
                float acc = kernel[0] * crow[static_cast<size_t>(x) * 3 + c];
                for (int i = 1; i <= K; ++i)
                    acc += kernel[static_cast<size_t>(i)] *
                           (crow[static_cast<size_t>(std::max(x - i, 0)) * 3 + c] +
                            crow[static_cast<size_t>(std::min(x + i, P - 1)) * 3 + c]);
                hrow[x] = acc;
            }
        }
        for (int y = 0; y < Q; ++y)
            for (int x = 0; x < P; ++x) {
                float acc = kernel[0] * hpass[static_cast<size_t>(y) * P + x];
                for (int i = 1; i <= K; ++i)
                    acc += kernel[static_cast<size_t>(i)] *
                           (hpass[static_cast<size_t>(std::max(y - i, 0)) * P + x] +
                            hpass[static_cast<size_t>(std::min(y + i, Q - 1)) * P + x]);
                blurred[static_cast<size_t>(y) * P + x] = acc;
            }
        }
        // lift + independent noise + threshold
        for (int y = 0; y < Q; ++y) {
            int64_t gy = r.y0 - m + y;
            for (int x = 0; x < P; ++x) {
                int64_t gx = r.x0 - m + x;
                float tone = p_.lift +
                             blurred[static_cast<size_t>(y) * P + x] *
                                 (1.0f - p_.lift);
                float n = seedNoiseCh(gx, gy, c) * p_.noiseAmount;
                inkMask[static_cast<size_t>(y) * P + x] =
                    tone + n < 0.5f ? 1.0f : 0.0f;
            }
        }
        // per-channel dot growth
        grown[static_cast<size_t>(c)] = inkMask;
        if (mr > 0) {
            std::vector<float>& g = grown[static_cast<size_t>(c)];
            for (int y = 0; y < Q; ++y)
                for (int x = 0; x < P; ++x) {
                    float best = 0.0f;
                    for (int dy = -mr; dy <= mr && best < 1.0f; ++dy) {
                        int yy = std::clamp(y + dy, 0, Q - 1);
                        for (int dx = -mr; dx <= mr; ++dx) {
                            if (static_cast<float>(dx * dx + dy * dy) >
                                minRad * minRad)
                                continue;
                            int xx = std::clamp(x + dx, 0, P - 1);
                            if (inkMask[static_cast<size_t>(yy) * P + xx] > 0.5f) {
                                best = 1.0f;
                                break;
                            }
                        }
                    }
                    g[static_cast<size_t>(y) * P + x] = best;
                }
        }
    }

    // Shared ripple displacement (the composite is displaced as one), then
    // per-channel sharpen and corner compositing.
    std::array<std::vector<float>, 3> rippled;
    for (auto& v : rippled)
        v.resize(static_cast<size_t>(w + 2) * (h + 2));
    auto sampleGrown = [&](const std::vector<float>& g, double gxp,
                           double gyp) {
        double gi = std::floor(gxp), gj = std::floor(gyp);
        float tx = static_cast<float>(gxp - gi);
        float ty = static_cast<float>(gyp - gj);
        int x0i = std::clamp(
            static_cast<int>(gi - static_cast<double>(r.x0 - m)), 0, P - 1);
        int y0i = std::clamp(
            static_cast<int>(gj - static_cast<double>(r.y0 - m)), 0, Q - 1);
        int x1i = std::min(x0i + 1, P - 1), y1i = std::min(y0i + 1, Q - 1);
        float a = g[static_cast<size_t>(y0i) * P + x0i];
        float b = g[static_cast<size_t>(y0i) * P + x1i];
        float cc = g[static_cast<size_t>(y1i) * P + x0i];
        float d = g[static_cast<size_t>(y1i) * P + x1i];
        return (a + (b - a) * tx) +
               ((cc + (d - cc) * tx) - (a + (b - a) * tx)) * ty;
    };
    for (int y = -1; y <= h; ++y) {
        int64_t gy = r.y0 + y;
        for (int x = -1; x <= w; ++x) {
            int64_t gx = r.x0 + x;
            float dx = 0.0f, dy = 0.0f;
            if (rippAmt > 0.0f) {
                dx = rippAmt *
                     latticeNoise(p_.seed, 71, gx / rippSc,
                                  gy / rippSc);
                dy = rippAmt *
                     latticeNoise(p_.seed, 72, gx / rippSc,
                                  gy / rippSc);
            }
            for (int c = 0; c < 3; ++c)
                rippled[static_cast<size_t>(c)]
                       [static_cast<size_t>(y + 1) * (w + 2) + (x + 1)] =
                    sampleGrown(grown[static_cast<size_t>(c)],
                                static_cast<double>(gx) + dx,
                                static_cast<double>(gy) + dy);
        }
    }

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const float* img = ctx + ((static_cast<size_t>(y) + m) * stride +
                                      static_cast<size_t>(x) + m) * 3;
            size_t o = (static_cast<size_t>(y) * w + x) * 3;
            for (int c = 0; c < 3; ++c) {
                const std::vector<float>& rp = rippled[static_cast<size_t>(c)];
                float v = rp[static_cast<size_t>(y + 1) * (w + 2) + (x + 1)];
                if (p_.sharpen > 0.0f) {
                    float nb = 0.0f;
                    for (int dy = -1; dy <= 1; ++dy)
                        for (int dx = -1; dx <= 1; ++dx)
                            nb += rp[static_cast<size_t>(y + 1 + dy) * (w + 2) +
                                     (x + 1 + dx)];
                    nb /= 9.0f;
                    v = std::clamp(v + p_.sharpen * (v - nb), 0.0f, 1.0f);
                }
                float paper = p_.overpaint ? img[c] : p_.paper[c];
                float canvas = paper + (p_.ink[c] - paper) * v;
                out[o + c] = canvas - img[c];
            }
        }
    }
}

} // namespace grain
