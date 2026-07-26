#include "grain/wavelet_noise.h"

#include <algorithm>
#include <cmath>

#include "core/rng.h"

namespace grain {

namespace {
constexpr float kBaseStd = 0.04f; // encoded-domain std at amplitude 1
constexpr int kARad = 16;

// Cook & DeRose's analysis (downsample) filter — a 32-tap approximation of
// the quadratic B-spline's dual, and the synthesis (upsample) filter.
const float kA[2 * kARad] = {
    0.000334f, -0.001528f, 0.000410f,  0.003545f,  -0.000938f, -0.008233f,
    0.002172f, 0.019120f,  -0.005040f, -0.044412f, 0.011655f,  0.103311f,
    -0.025936f, -0.243780f, 0.033979f, 0.655340f,  0.655340f,  0.033979f,
    -0.243780f, -0.025936f, 0.103311f, 0.011655f,  -0.044412f, -0.005040f,
    0.019120f, 0.002172f,  -0.008233f, -0.000938f, 0.003545f,  0.000410f,
    -0.001528f, 0.000334f};
const float kP[4] = {0.25f, 0.75f, 0.75f, 0.25f};

inline int mod(int x, int n) {
    int m = x % n;
    return m < 0 ? m + n : m;
}

// One row/column of length n, walking with `stride`.
void downsample(const float* from, float* to, int n, int stride) {
    const float* a = &kA[kARad];
    for (int i = 0; i < n / 2; ++i) {
        to[i * stride] = 0.0f;
        for (int k = 2 * i - kARad; k <= 2 * i + kARad; ++k)
            if (k - 2 * i + kARad >= 0 && k - 2 * i + kARad < 2 * kARad)
                to[i * stride] += a[k - 2 * i] * from[mod(k, n) * stride];
    }
}

void upsample(const float* from, float* to, int n, int stride) {
    const float* p = &kP[2];
    for (int i = 0; i < n; ++i) {
        to[i * stride] = 0.0f;
        for (int k = i / 2; k <= i / 2 + 1; ++k) {
            int idx = i - 2 * k + 2;
            if (idx >= 0 && idx < 4)
                to[i * stride] += p[i - 2 * k] * from[mod(k, n / 2) * stride];
        }
    }
}
} // namespace

WaveletNoise::WaveletNoise(WaveletNoiseParams p) : p_(std::move(p)) {
    p_.featureSize = std::max(0.5f, p_.featureSize);
    p_.octaves = std::clamp(p_.octaves, 1, 6);
    p_.lacunarity = std::clamp(p_.lacunarity, 1.2f, 4.0f);
    p_.gain = std::clamp(p_.gain, 0.1f, 0.95f);

    // --- build the band-limited tile (Cook & DeRose, section 3) ---------
    const int n = n_;
    const size_t sz = static_cast<size_t>(n) * n;
    tile_.assign(sz, 0.0f);
    std::vector<float> t1(sz, 0.0f), t2(sz, 0.0f);

    // 1. white noise, straight from the seed so the tile is reproducible
    for (size_t i = 0; i < sz; ++i)
        tile_[i] = gauss(hashCoords(p_.seed, static_cast<int64_t>(i), 0, 3));

    // 2-3. downsample then upsample, in each axis: the coarse approximation
    for (int y = 0; y < n; ++y) {
        downsample(&tile_[static_cast<size_t>(y) * n], &t1[static_cast<size_t>(y) * n], n, 1);
        upsample(&t1[static_cast<size_t>(y) * n], &t2[static_cast<size_t>(y) * n], n, 1);
    }
    for (int x = 0; x < n; ++x) {
        downsample(&t2[static_cast<size_t>(x)], &t1[static_cast<size_t>(x)], n, n);
        upsample(&t1[static_cast<size_t>(x)], &t2[static_cast<size_t>(x)], n, n);
    }

    // 4. what the coarse version could not represent IS the band.
    for (size_t i = 0; i < sz; ++i) tile_[i] -= t2[i];

    // 5. Cook & DeRose's fix for the variance differing between even and odd
    //    sample positions: fold in a half-tile-shifted copy of itself.
    int off = n / 2;
    if (off % 2 == 0) ++off;
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x)
            t1[static_cast<size_t>(y) * n + x] =
                tile_[static_cast<size_t>(mod(y + off, n)) * n + mod(x + off, n)];
    for (size_t i = 0; i < sz; ++i) tile_[i] += t1[i];

    // Normalise the SUMMED bands to ~unit std, measured deterministically so
    // the constant is identical on every machine and every tile.
    double sum2 = 0.0;
    const int probes = 4096;
    for (int i = 0; i < probes; ++i) {
        Pcg32 rng(hashCoords(0x5eedu, i, 17, 5));
        float px = rng.u01() * 512.0f, py = rng.u01() * 512.0f;
        float v = 0.0f, amp = 1.0f, fs = p_.featureSize;
        for (int o = 0; o < p_.octaves; ++o) {
            v += amp * evalTile(px / fs, py / fs);
            amp *= p_.gain;
            fs /= p_.lacunarity;
        }
        sum2 += static_cast<double>(v) * v;
    }
    float std = static_cast<float>(std::sqrt(sum2 / probes));
    norm_ = std > 1e-6f ? 1.0f / std : 1.0f;
}

float WaveletNoise::evalTile(float x, float y) const {
    // Quadratic B-spline basis over the 3x3 footprint, per the paper.
    const int n = n_;
    int mid[2];
    float w[2][3];
    const float p[2] = {x, y};
    for (int i = 0; i < 2; ++i) {
        mid[i] = static_cast<int>(std::ceil(p[i] - 0.5f));
        float t = static_cast<float>(mid[i]) - (p[i] - 0.5f);
        w[i][0] = t * t * 0.5f;
        w[i][2] = (1.0f - t) * (1.0f - t) * 0.5f;
        w[i][1] = 1.0f - w[i][0] - w[i][2];
    }
    float result = 0.0f;
    for (int fy = -1; fy <= 1; ++fy)
        for (int fx = -1; fx <= 1; ++fx) {
            const float weight = w[0][fx + 1] * w[1][fy + 1];
            const int cx = mod(mid[0] + fx, n);
            const int cy = mod(mid[1] + fy, n);
            result += weight * tile_[static_cast<size_t>(cy) * n + cx];
        }
    return result;
}

void WaveletNoise::render(const RenderRegion& r, const float* /*lumaEnc*/,
                          float* out) const {
    const int w = r.width, h = r.height;
    const float s = r.renderScale > 0.0f ? r.renderScale : 1.0f;
    // Feature size is in FULL-RES pixels, so a decimated draft shrinks it to
    // depict the same structure the exact render will.
    const float baseFs = std::max(0.25f, p_.featureSize * s);
    const float amp = kBaseStd * p_.amplitude * norm_;

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const auto gx = static_cast<float>(r.x0 + x);
            const auto gy = static_cast<float>(r.y0 + y);
            float v = 0.0f, a = 1.0f, fs = baseFs;
            for (int o = 0; o < p_.octaves; ++o) {
                // Offset each band so the bands do not share the tile's
                // phase and their repeats do not line up.
                const float ox = static_cast<float>(o) * 37.13f;
                const float oy = static_cast<float>(o) * 61.71f;
                v += a * evalTile(gx / fs + ox, gy / fs + oy);
                a *= p_.gain;
                fs /= p_.lacunarity;
            }
            const float g = v * amp;
            const size_t o = (static_cast<size_t>(y) * w + x) * 3;
            out[o + 0] = g;
            out[o + 1] = g;
            out[o + 2] = g;
        }
    }
}

} // namespace grain
