#include "grain/spectral.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <vector>

#include <fftw3.h>

#include "core/rng.h"

namespace grain {

namespace {
constexpr float kPi = 3.14159265358979323846f;
constexpr float kBaseStd = 0.04f;

// FFTW plans are shared across render threads via the thread-safe
// new-array execute API; creation happens once, in the constructor.
struct FftPlan {
    fftwf_plan plan = nullptr;
    FftPlan() {
        int n = Spectral::kBlock;
        fftwf_complex* buf = fftwf_alloc_complex(static_cast<size_t>(n) * n);
        plan = fftwf_plan_dft_2d(n, n, buf, buf, FFTW_BACKWARD, FFTW_ESTIMATE);
        fftwf_free(buf);
    }
    ~FftPlan() { if (plan) fftwf_destroy_plan(plan); }
};

const fftwf_plan& sharedPlan() {
    static FftPlan p;
    return p.plan;
}

float smoothstep(float e0, float e1, float x) {
    float t = std::clamp((x - e0) / std::max(e1 - e0, 1e-6f), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

int64_t divFloor(int64_t a, int64_t b) {
    int64_t q = a / b, rm = a % b;
    return (rm != 0 && ((rm < 0) != (b < 0))) ? q - 1 : q;
}
} // namespace

SpectrumType spectrumTypeFromString(const std::string& s) {
    if (s == "white") return SpectrumType::White;
    if (s == "blue") return SpectrumType::Blue;
    if (s == "pink") return SpectrumType::Pink;
    if (s == "brown") return SpectrumType::Brown;
    if (s == "custom") return SpectrumType::Custom;
    throw std::runtime_error("unknown spectrumType: " + s);
}

Spectral::Spectral(SpectralParams p) : p_(std::move(p)) {
    if (p_.toneCurve.empty()) p_.toneCurve = Curve::midtonePeak(0.5f);
    p_.freqLow = std::clamp(p_.freqLow, 0.0f, 0.5f);
    p_.freqHigh = std::clamp(std::max(p_.freqHigh, p_.freqLow + 0.005f), 0.0f, 0.71f);

    float exponent;
    switch (p_.spectrum) {
    case SpectrumType::White: exponent = 0.0f; break;
    case SpectrumType::Blue: exponent = 2.0f; break;
    case SpectrumType::Pink: exponent = -1.0f; break;
    case SpectrumType::Brown: exponent = -2.0f; break;
    default: exponent = p_.customExponent; break;
    }

    const int n = kBlock;
    envelope_.assign(static_cast<size_t>(n) * n, 0.0f);
    float aniso = std::clamp(p_.anisotropy, 0.0f, 1.0f);
    float theta0 = p_.angleDeg * kPi / 180.0f;
    for (int v = 0; v < n; ++v) {
        float fv = (v <= n / 2 ? v : v - n) / static_cast<float>(n);
        for (int u = 0; u < n; ++u) {
            float fu = (u <= n / 2 ? u : u - n) / static_cast<float>(n);
            float f = std::sqrt(fu * fu + fv * fv);
            if (f <= 0.0f) continue; // zero DC
            // Band-pass with raised-cosine edges.
            float bp = smoothstep(p_.freqLow * 0.6f, p_.freqLow, f) *
                       (1.0f - smoothstep(p_.freqHigh, std::min(p_.freqHigh * 1.4f, 0.75f), f));
            // Power ~ f^exponent => amplitude ~ f^(exponent/2).
            float amp = bp * std::pow(f, exponent * 0.5f);
            if (aniso > 0.0f) {
                // Grain elongates along angleDeg: attenuate energy at
                // frequencies aligned with that axis.
                float theta = std::atan2(fv, fu);
                float s = std::sin(theta - theta0);
                float k = 4.0f + 60.0f * aniso;
                amp *= (1.0f - aniso) + aniso * std::exp(-k * s * s);
            }
            envelope_[static_cast<size_t>(v) * n + u] = amp;
        }
    }
    sharedPlan(); // build the plan before threads start

    // Empirical normalization to unit variance, deterministic per seed.
    std::vector<float> ref(static_cast<size_t>(n) * n);
    norm_ = 1.0f;
    synthesizeBlock(0, 0, ref.data());
    double sum2 = 0.0;
    for (float x : ref) sum2 += static_cast<double>(x) * x;
    double rms = std::sqrt(sum2 / ref.size());
    norm_ = rms > 1e-12 ? static_cast<float>(1.0 / rms) : 0.0f;
}

void Spectral::synthesizeBlock(int64_t bx, int64_t by, float* dst) const {
    const int n = kBlock;
    uint64_t blockHash = hashCoords(p_.seed, bx, by, 11);
    fftwf_complex* buf = fftwf_alloc_complex(static_cast<size_t>(n) * n);
    for (int v = 0; v < n; ++v) {
        for (int u = 0; u < n; ++u) {
            size_t i = static_cast<size_t>(v) * n + u;
            float a = envelope_[i];
            if (a <= 0.0f) {
                buf[i][0] = buf[i][1] = 0.0f;
                continue;
            }
            float phi = 2.0f * kPi * u01(hashCoords(blockHash, u, v));
            buf[i][0] = a * std::cos(phi);
            buf[i][1] = a * std::sin(phi);
        }
    }
    fftwf_execute_dft(sharedPlan(), buf, buf);
    // Real part of the iFFT of a random-phase spectrum: a real, stationary
    // gaussian-ish field (normalized empirically in the constructor).
    for (size_t i = 0; i < static_cast<size_t>(n) * n; ++i)
        dst[i] = buf[i][0] * norm_;
    fftwf_free(buf);
}

void Spectral::render(const RenderRegion& r, const float* lumaEnc,
                      float* out) const {
    const int w = r.width, h = r.height;
    std::vector<float> plane(static_cast<size_t>(w) * h, 0.0f);
    std::vector<float> block(static_cast<size_t>(kBlock) * kBlock);

    // Blocks of kBlock px spaced kStep apart; sqrt-Hann windows satisfy
    // sum(w^2) = 1 across the 50% overlap, so the summed field is stationary
    // and identical for any processing tile size.
    int64_t bx0 = divFloor(r.x0 - kBlock + 1, kStep);
    int64_t bx1 = divFloor(r.x0 + w - 1, kStep);
    int64_t by0 = divFloor(r.y0 - kBlock + 1, kStep);
    int64_t by1 = divFloor(r.y0 + h - 1, kStep);

    for (int64_t by = by0; by <= by1; ++by) {
        for (int64_t bx = bx0; bx <= bx1; ++bx) {
            synthesizeBlock(bx, by, block.data());
            int64_t ox = bx * kStep, oy = by * kStep;
            int x0 = static_cast<int>(std::max<int64_t>(r.x0, ox) - r.x0);
            int x1 = static_cast<int>(std::min<int64_t>(r.x0 + w, ox + kBlock) - r.x0);
            int y0 = static_cast<int>(std::max<int64_t>(r.y0, oy) - r.y0);
            int y1 = static_cast<int>(std::min<int64_t>(r.y0 + h, oy + kBlock) - r.y0);
            for (int y = y0; y < y1; ++y) {
                int ty = static_cast<int>(r.y0 + y - oy);
                float wy = std::sin(kPi * (ty + 0.5f) / kBlock);
                const float* brow = block.data() + static_cast<size_t>(ty) * kBlock;
                float* prow = plane.data() + static_cast<size_t>(y) * w;
                int tx = static_cast<int>(r.x0 + x0 - ox);
                for (int x = x0; x < x1; ++x, ++tx) {
                    float wx = std::sin(kPi * (tx + 0.5f) / kBlock);
                    prow[x] += brow[tx] * wx * wy;
                }
            }
        }
    }

    float amp = kBaseStd * p_.amplitude;
    for (size_t i = 0; i < plane.size(); ++i) {
        float g = amp * plane[i];
        if (p_.toneModulate) g *= p_.toneCurve.eval(lumaEnc[i]);
        out[i * 3 + 0] = g;
        out[i * 3 + 1] = g;
        out[i * 3 + 2] = g;
    }
}

} // namespace grain
