#include "grain/crystal.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "core/rng.h"

namespace grain {

namespace {
constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;

// Radial extent of a regular n-gon with circumradius m at polar angle theta
// (the "superellipse" crystal habit): rho in [m*cos(pi/n), m].
inline float polygonRadius(float theta, float rot, int nVerts, float m) {
    float seg = kTwoPi / static_cast<float>(nVerts);
    float t = std::fmod(theta - rot, seg);
    if (t < 0.0f) t += seg;
    return m * std::cos(kPi / static_cast<float>(nVerts)) /
           std::cos(t - seg * 0.5f);
}
} // namespace

Crystal::Crystal(CrystalParams p) : p_(std::move(p)) {
    p_.grainSize = std::clamp(p_.grainSize, 0.5f, 20.0f);
    p_.variability = std::clamp(p_.variability, 0.0f, 0.8f);
    p_.nLayers = std::clamp(p_.nLayers, 1, 12);
    p_.filling = std::clamp(p_.filling, 0.05f, 0.9f);

    maxRadius_ = std::min(p_.grainSize * std::exp(3.0f * p_.variability), 48.0f);
    cellSize_ = std::max(8.0f, 2.0f * maxRadius_);

    // Boolean coverage model: union coverage at exposure 1 equals `filling`
    // when crystal area * density = -ln(1 - filling).
    lambdaArea_ = -std::log(1.0f - p_.filling);
    // E[r^2] of a log-normal with median grainSize.
    float er2 = p_.grainSize * p_.grainSize *
                std::exp(2.0f * p_.variability * p_.variability);
    float meanArea = kPi * er2 * 0.85f; // polygons are ~85% of their disc
    float density = lambdaArea_ / meanArea;
    crystalsPerCell_ = density * cellSize_ * cellSize_;
}

void Crystal::render(const RenderRegion& r, const float* lumaEnc,
                     float* out) const {
    const int w = r.width, h = r.height;
    const size_t npx = static_cast<size_t>(w) * h;
    const int n = p_.nLayers;

    // Exposure map driving crystal development (EV-shifted luminance).
    float evScale = std::exp2(p_.sensitivity);
    std::vector<float> shifted(npx);
    for (size_t i = 0; i < npx; ++i)
        shifted[i] = std::clamp(lumaEnc[i] * evScale, 0.0f, 1.0f);

    // Developed-layer count per pixel. Each layer is the binary union of
    // its developed crystals (overlaps saturate, as the original's
    // per-layer cap effects).
    std::vector<uint8_t> developed(npx);
    std::vector<uint8_t> layerHits(npx);
    std::fill(developed.begin(), developed.end(), 0);

    float margin = maxRadius_ + 1.0f;
    auto c0x = static_cast<int64_t>(std::floor((static_cast<float>(r.x0) - margin) / cellSize_));
    auto c1x = static_cast<int64_t>(std::floor((static_cast<float>(r.x0 + w) + margin) / cellSize_));
    auto c0y = static_cast<int64_t>(std::floor((static_cast<float>(r.y0) - margin) / cellSize_));
    auto c1y = static_cast<int64_t>(std::floor((static_cast<float>(r.y0 + h) + margin) / cellSize_));
    int maxCrystals = static_cast<int>(crystalsPerCell_ * 4.0f) + 8;

    for (int layer = 0; layer < n; ++layer) {
        std::fill(layerHits.begin(), layerHits.end(), 0);
        for (int64_t cy = c0y; cy <= c1y; ++cy) {
            for (int64_t cx = c0x; cx <= c1x; ++cx) {
                Pcg32 rng(hashCoords(p_.seed, cx, cy,
                                     7000u + static_cast<uint64_t>(layer)));
                int count = std::min(poisson(rng, crystalsPerCell_), maxCrystals);
                for (int k = 0; k < count; ++k) {
                    float gx = (static_cast<float>(cx) + rng.u01()) * cellSize_;
                    float gy = (static_cast<float>(cy) + rng.u01()) * cellSize_;
                    float m = std::clamp(
                        p_.grainSize * std::exp(p_.variability * rng.gauss()),
                        0.5f, maxRadius_);
                    // Vertex count ~ Normal(6, 1.5) clamped to [3, 10]:
                    // weighted toward hexagonal silver-halide habits.
                    int nv = std::clamp(
                        static_cast<int>(std::lround(6.0f + 1.5f * rng.gauss())),
                        3, 10);
                    float rot = rng.u01() * kTwoPi;
                    float u = rng.u01(); // development threshold

                    int px0 = std::max(0, static_cast<int>(std::floor(gx - m - static_cast<float>(r.x0))));
                    int px1 = std::min(w - 1, static_cast<int>(std::ceil(gx + m - static_cast<float>(r.x0))));
                    int py0 = std::max(0, static_cast<int>(std::floor(gy - m - static_cast<float>(r.y0))));
                    int py1 = std::min(h - 1, static_cast<int>(std::ceil(gy + m - static_cast<float>(r.y0))));
                    float inradius2 = m * std::cos(kPi / static_cast<float>(nv));
                    inradius2 *= inradius2;
                    for (int py = py0; py <= py1; ++py) {
                        float fy = static_cast<float>(r.y0 + py) - gy;
                        for (int px = px0; px <= px1; ++px) {
                            float fx = static_cast<float>(r.x0 + px) - gx;
                            float d2 = fx * fx + fy * fy;
                            if (d2 > m * m) continue;
                            size_t i = static_cast<size_t>(py) * w + px;
                            // Developed only where exposure beats the
                            // crystal's threshold (more photons = more
                            // reduced silver).
                            if (u >= shifted[i]) continue;
                            if (d2 > inradius2) {
                                float rho = polygonRadius(
                                    std::atan2(fy, fx), rot, nv, m);
                                if (d2 > rho * rho) continue;
                            }
                            layerHits[i] = 1;
                        }
                    }
                }
            }
        }
        for (size_t i = 0; i < npx; ++i) developed[i] += layerHits[i];
    }

    // Reconstruction: each developed layer carries lum/N, normalized by the
    // expected developed coverage at that exposure, so the mean tone is
    // preserved exactly while texture contrast grows as exposure drops
    // (shadow grain, as in a silver print). The original normalizes by the
    // global reconstruction mean; this tone-local form is its streaming,
    // bias-free equivalent. The exposure floor bounds shadow specks.
    float invN = 1.0f / static_cast<float>(n);
    for (size_t i = 0; i < npx; ++i) {
        float lum = lumaEnc[i];
        float q = 1.0f - std::exp(-lambdaArea_ * std::max(shifted[i], 0.05f));
        float recon = std::clamp(
            lum * static_cast<float>(developed[i]) * invN / q, 0.0f, 1.0f);
        float mask = 1.0f - lum;
        float printed = mask * recon + (1.0f - mask) * lum;
        float g = p_.amplitude * (printed - lum);
        out[i * 3 + 0] = g;
        out[i * 3 + 1] = g;
        out[i * 3 + 2] = g;
    }
}

} // namespace grain
