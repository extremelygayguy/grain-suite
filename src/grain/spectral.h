// Spectral synthesis: inverse-FFT noise with a shaped power spectrum
// (white / blue / pink / brown, band-limited, optionally anisotropic).
//
// The plane is covered by fixed 256-px blocks spaced 128 px apart, each
// synthesized from coordinate-hashed random phases and windowed with a
// sqrt-Hann window. Overlapping windows satisfy sum(w^2) = 1, so the summed
// field is variance-stationary and independent of processing tile size.
#pragma once
#include <string>

#include "core/curve.h"
#include "grain/grain_model.h"

namespace grain {

enum class SpectrumType { White, Blue, Pink, Brown, Custom };

SpectrumType spectrumTypeFromString(const std::string& s);

struct SpectralParams {
    SpectrumType spectrum = SpectrumType::Blue;
    float customExponent = 0.0f; // power ~ f^exponent when spectrum==Custom
    float freqLow = 0.02f;       // cycles/px band-pass, 0..0.5
    float freqHigh = 0.5f;
    float anisotropy = 0.0f;     // 0..1
    float angleDeg = 0.0f;       // direction of anisotropic streaking
    float amplitude = 1.0f;
    bool toneModulate = false;   // scale by midtone-peak curve of luma
    Curve toneCurve;
    uint64_t seed = 1;
};

class Spectral final : public GrainModel {
public:
    explicit Spectral(SpectralParams p);
    void render(const RenderRegion& r, const float* lumaEnc,
                float* out) const override;

    static constexpr int kBlock = 256; // synthesis block size
    static constexpr int kStep = 128;  // block spacing (50% overlap)

private:
    // Synthesizes one block's spatial noise field (kBlock^2 floats).
    void synthesizeBlock(int64_t bx, int64_t by, float* dst) const;

    SpectralParams p_;
    std::vector<float> envelope_; // precomputed |A(u,v)|, kBlock*kBlock
    float norm_;
};

} // namespace grain
