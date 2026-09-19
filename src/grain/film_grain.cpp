#include "grain/film_grain.h"

#include <algorithm>
#include <cmath>

#include "core/rng.h"

namespace grain {

namespace {

struct StockDef {
    const char* name;
    float sizeUm;
    float ampFactor;
    float colorSat;
    float tonePeak;
};

// Relative grain character per stock; amplitudes are normalized so Portra
// 400 at ISO 400 ~= 1.0.
constexpr StockDef kStocks[] = {
    {"kodakPortra400", 2.2f, 1.00f, 0.45f, 0.50f},
    {"kodakPortra800", 2.8f, 1.30f, 0.50f, 0.48f},
    {"kodakGold200",   2.0f, 1.10f, 0.60f, 0.50f},
    {"fujiSuperia400", 2.3f, 1.15f, 0.55f, 0.50f},
    {"ilfordHp5",      3.0f, 1.40f, 0.00f, 0.55f},
    {"kodakTriX",      3.2f, 1.55f, 0.00f, 0.55f},
};

// Smooth lattice value noise: gaussian values on an integer lattice,
// smoothstep-interpolated. Two octaves give slightly irregular blobs.
float latticeNoise(uint64_t seed, uint64_t stream, float u, float v) {
    float fu = std::floor(u), fv = std::floor(v);
    auto i = static_cast<int64_t>(fu);
    auto j = static_cast<int64_t>(fv);
    float tu = u - fu, tv = v - fv;
    tu = tu * tu * (3.0f - 2.0f * tu);
    tv = tv * tv * (3.0f - 2.0f * tv);
    float n00 = gauss(hashCoords(seed, i, j, stream));
    float n10 = gauss(hashCoords(seed, i + 1, j, stream));
    float n01 = gauss(hashCoords(seed, i, j + 1, stream));
    float n11 = gauss(hashCoords(seed, i + 1, j + 1, stream));
    float a = n00 + (n10 - n00) * tu;
    float b = n01 + (n11 - n01) * tu;
    return a + (b - a) * tv;
}

float grainField(uint64_t seed, uint64_t stream, float x, float y, float pitch) {
    float n = latticeNoise(seed, stream, x / pitch, y / pitch);
    n += 0.4f * latticeNoise(seed, stream + 100, 2.0f * x / pitch, 2.0f * y / pitch);
    return n * 0.928f; // 1/sqrt(1 + 0.4^2)
}

// Encoded-domain grain std at amplitude 1.0, ISO 400 (~3.5% at the peak).
constexpr float kBaseStd = 0.035f;

} // namespace

void FilmGrain::applyStockProfile(FilmGrainParams& p) {
    for (const StockDef& s : kStocks) {
        if (p.stockProfile == s.name) {
            p.grainSizeUm = s.sizeUm;
            p.amplitude *= s.ampFactor;
            p.colorSaturation = s.colorSat;
            if (p.toneCurve.empty()) p.toneCurve = Curve::midtonePeak(s.tonePeak);
            return;
        }
    }
}

FilmGrain::FilmGrain(FilmGrainParams p) : p_(std::move(p)) {
    if (p_.toneCurve.empty()) p_.toneCurve = Curve::midtonePeak(0.5f);
    // Pushed/pulled stock: amplitude grows with sqrt of ISO ratio, grain
    // diameter grows slowly.
    float isoRatio = std::max(p_.iso, 25.0f) / 400.0f;
    baseAmp_ = kBaseStd * p_.amplitude * std::sqrt(isoRatio);
}

void FilmGrain::render(const RenderRegion& r, const float* lumaEnc,
                       float* out) const {
    float pitch = p_.grainSizePx;
    if (pitch <= 0.0f) {
        // Treat the image as a 36mm-wide frame: um -> px at scan resolution.
        pitch = p_.grainSizeUm * static_cast<float>(r.physicalWidth()) /
                36000.0f;
        float isoRatio = std::max(p_.iso, 25.0f) / 400.0f;
        pitch *= std::pow(isoRatio, 0.15f);
    }
    if (r.draft) pitch *= r.renderScale;
    pitch = std::max(pitch, 0.75f);

    float sat = std::clamp(p_.colorSaturation, 0.0f, 1.0f);
    for (int yy = 0; yy < r.height; ++yy) {
        float gy = static_cast<float>(r.y0 + yy);
        for (int xx = 0; xx < r.width; ++xx) {
            float gx = static_cast<float>(r.x0 + xx);
            int idx = yy * r.width + xx;
            float w = baseAmp_ * p_.toneCurve.eval(lumaEnc[idx]);

            float nl = grainField(p_.seed, 0, gx, gy, pitch);
            float gr, gg, gb;
            if (sat > 0.0f) {
                float na = grainField(p_.seed, 1, gx, gy, pitch);
                float nb = grainField(p_.seed, 2, gx, gy, pitch);
                // Opponent chroma axes (orthonormal-ish) on top of luma grain.
                gr = nl + sat * (0.7071f * na + 0.4082f * nb);
                gg = nl + sat * (-0.7071f * na + 0.4082f * nb);
                gb = nl + sat * (-0.8165f * nb);
            } else {
                gr = gg = gb = nl;
            }
            out[idx * 3 + 0] = w * gr;
            out[idx * 3 + 1] = w * gg;
            out[idx * 3 + 2] = w * gb;
        }
    }
}

} // namespace grain
