#include "grain/stochastic.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "core/rng.h"

namespace grain {

namespace {
constexpr float kPi = 3.14159265358979323846f;
constexpr float kBaseStd = 0.04f; // encoded-domain std at amplitude 1
} // namespace

Stochastic::Stochastic(StochasticParams p) : p_(std::move(p)) {
    p_.discMin = std::max(0.5f, p_.discMin);
    p_.discMax = std::max(p_.discMin, p_.discMax);
    float density = std::clamp(p_.density, 0.01f, 0.95f);

    // Boolean model: packing fraction rho = lambda_area * E[pi r^2].
    float a = p_.discMin, b = p_.discMax;
    float er2 = (a * a + a * b + b * b) / 3.0f; // E[r^2], r ~ U[a,b]
    float lambdaArea = density / (kPi * er2);   // discs per px^2

    cellSize_ = std::max(p_.discMax, 8.0f);
    discsPerCell_ = lambdaArea * cellSize_ * cellSize_;
    // Expected disc count covering a pixel equals the packing fraction; each
    // disc contributes +-1, so coverage variance ~ rho.
    norm_ = 1.0f / std::sqrt(std::max(density, 0.05f));
}

void Stochastic::render(const RenderRegion& r, const float* /*lumaEnc*/,
                        float* out) const {
    const int w = r.width, h = r.height;
    // Accumulation planes: luma plus two opponent-chroma axes.
    std::vector<float> vl(static_cast<size_t>(w) * h, 0.0f);
    std::vector<float> va, vb;
    if (p_.colorNoise) {
        va.assign(vl.size(), 0.0f);
        vb.assign(vl.size(), 0.0f);
    }

    // Discs are generated per fixed spatial cell from coordinate hashes, so
    // the same discs exist regardless of region/tile boundaries. Cells within
    // discMax of the region can splat into it.
    float margin = p_.discMax + 1.0f;
    auto c0x = static_cast<int64_t>(std::floor((static_cast<float>(r.x0) - margin) / cellSize_));
    auto c1x = static_cast<int64_t>(std::floor((static_cast<float>(r.x0 + w) + margin) / cellSize_));
    auto c0y = static_cast<int64_t>(std::floor((static_cast<float>(r.y0) - margin) / cellSize_));
    auto c1y = static_cast<int64_t>(std::floor((static_cast<float>(r.y0 + h) + margin) / cellSize_));

    int maxDiscs = static_cast<int>(discsPerCell_ * 4.0f) + 8;

    for (int64_t cy = c0y; cy <= c1y; ++cy) {
        for (int64_t cx = c0x; cx <= c1x; ++cx) {
            Pcg32 rng(hashCoords(p_.seed, cx, cy, 7));
            int n = std::min(poisson(rng, discsPerCell_), maxDiscs);
            for (int d = 0; d < n; ++d) {
                float dx = (static_cast<float>(cx) + rng.u01()) * cellSize_;
                float dy = (static_cast<float>(cy) + rng.u01()) * cellSize_;
                float rad = rng.range(p_.discMin, p_.discMax);
                float sign = rng.u01() < 0.5f ? -1.0f : 1.0f;
                float ca = 0.0f, cb = 0.0f;
                if (p_.colorNoise) {
                    ca = p_.colorNoiseAmount * rng.gauss();
                    cb = p_.colorNoiseAmount * rng.gauss();
                }

                // Splat the disc with a ~1px antialiased edge.
                int px0 = std::max(0, static_cast<int>(std::floor(dx - rad - 1.0f - static_cast<float>(r.x0))));
                int px1 = std::min(w - 1, static_cast<int>(std::ceil(dx + rad + 1.0f - static_cast<float>(r.x0))));
                int py0 = std::max(0, static_cast<int>(std::floor(dy - rad - 1.0f - static_cast<float>(r.y0))));
                int py1 = std::min(h - 1, static_cast<int>(std::ceil(dy + rad + 1.0f - static_cast<float>(r.y0))));
                for (int py = py0; py <= py1; ++py) {
                    float fy = static_cast<float>(r.y0 + py) - dy;
                    for (int px = px0; px <= px1; ++px) {
                        float fx = static_cast<float>(r.x0 + px) - dx;
                        float dist = std::sqrt(fx * fx + fy * fy);
                        float e = std::clamp(rad - dist + 0.5f, 0.0f, 1.0f);
                        if (e <= 0.0f) continue;
                        size_t i = static_cast<size_t>(py) * w + px;
                        vl[i] += sign * e;
                        if (p_.colorNoise) {
                            va[i] += sign * ca * e;
                            vb[i] += sign * cb * e;
                        }
                    }
                }
            }
        }
    }

    float amp = kBaseStd * p_.amplitude * norm_;
    for (size_t i = 0; i < vl.size(); ++i) {
        float nl = vl[i];
        float gr, gg, gb;
        if (p_.colorNoise) {
            gr = nl + 0.7071f * va[i] + 0.4082f * vb[i];
            gg = nl - 0.7071f * va[i] + 0.4082f * vb[i];
            gb = nl - 0.8165f * vb[i];
        } else {
            gr = gg = gb = nl;
        }
        out[i * 3 + 0] = amp * gr;
        out[i * 3 + 1] = amp * gg;
        out[i * 3 + 2] = amp * gb;
    }
}

} // namespace grain
