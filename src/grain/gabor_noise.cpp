#include "grain/gabor_noise.h"

#include <algorithm>
#include <cmath>

#include "core/rng.h"

namespace grain {

namespace {
constexpr float kPi = 3.14159265358979323846f;
constexpr float kBaseStd = 0.04f;
constexpr int kMaxPerCell = 32;
} // namespace

GaborNoise::GaborNoise(GaborNoiseParams p) : p_(std::move(p)) {
    p_.featureSize = std::max(1.0f, p_.featureSize);
    p_.frequency = std::clamp(p_.frequency, 0.02f, 2.0f);
    p_.orientationSpread = std::clamp(p_.orientationSpread, 0.0f, 1.0f);
    p_.impulses = std::clamp(p_.impulses, 0.5f, 32.0f);

    // Variance of sparse Gabor convolution (Lagae et al., eq. 8): with
    // weights of unit variance and impulse density lambda over the kernel's
    // area, the sum has variance lambda/2 * (1 + exp(-2 pi F^2 / a^2)) in
    // normalised units. Working in units of the feature size, a = 1, and the
    // frequency is already expressed per feature size.
    const float f = p_.frequency;
    const float var = 0.5f * p_.impulses * (1.0f + std::exp(-2.0f * kPi * f * f));
    norm_ = var > 1e-6f ? 1.0f / std::sqrt(var) : 1.0f;
}

void GaborNoise::render(const RenderRegion& r, const float* /*lumaEnc*/,
                        float* out) const {
    const int w = r.width, h = r.height;
    const float s = r.renderScale > 0.0f ? r.renderScale : 1.0f;
    // Feature size is in FULL-RES pixels; scale it on decimated drafts so the
    // draft depicts the structure the exact render will produce.
    const float fs = std::max(0.5f, p_.featureSize * s);
    const float invFs = 1.0f / fs;

    // Cells are one feature across. A kernel decays to ~5% by 1 feature, so
    // only the 3x3 neighbourhood can reach a given point.
    const float freq = p_.frequency;
    const float baseAngle = p_.angleDeg * kPi / 180.0f;
    const float spread = p_.orientationSpread;
    const float amp = kBaseStd * p_.amplitude * norm_;
    const int cap = std::min(kMaxPerCell,
                             static_cast<int>(p_.impulses * 4.0f) + 8);

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            // Position in feature units — the natural frame for the kernel.
            const float px = static_cast<float>(r.x0 + x) * invFs;
            const float py = static_cast<float>(r.y0 + y) * invFs;
            const auto cx0 = static_cast<int64_t>(std::floor(px)) - 1;
            const auto cy0 = static_cast<int64_t>(std::floor(py)) - 1;

            float acc = 0.0f;
            for (int64_t cy = cy0; cy <= cy0 + 2; ++cy) {
                for (int64_t cx = cx0; cx <= cx0 + 2; ++cx) {
                    Pcg32 rng(hashCoords(p_.seed, cx, cy, 41));
                    const int n = std::min(poisson(rng, p_.impulses), cap);
                    for (int i = 0; i < n; ++i) {
                        const float ix = static_cast<float>(cx) + rng.u01();
                        const float iy = static_cast<float>(cy) + rng.u01();
                        const float wgt = rng.gauss();
                        // Orientation: shared when spread is 0 (fibres run
                        // one way), uniformly random when it is 1.
                        const float ang =
                            baseAngle + spread * (rng.u01() - 0.5f) * kPi;
                        const float dx = px - ix, dy = py - iy;
                        const float d2 = dx * dx + dy * dy;
                        if (d2 > 1.0f) continue; // outside the envelope
                        // Gaussian envelope x harmonic: the Gabor kernel.
                        const float env = std::exp(-kPi * d2);
                        const float phase =
                            2.0f * kPi * freq *
                            (dx * std::cos(ang) + dy * std::sin(ang));
                        acc += wgt * env * std::cos(phase);
                    }
                }
            }
            const float g = acc * amp;
            const size_t o = (static_cast<size_t>(y) * w + x) * 3;
            out[o + 0] = g;
            out[o + 1] = g;
            out[o + 2] = g;
        }
    }
}

} // namespace grain
