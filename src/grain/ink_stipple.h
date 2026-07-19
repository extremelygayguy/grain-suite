// Ink stipple: thresholded-noise stippling after the Texturelabs "Stipple
// Illustration Effect" smart-filter chain. Unlike the pointillist model
// (explicitly placed marks), dots here *emerge* from the signal flow, which
// gives organic clumping — dots merge into hand-inked blobs in shadows:
//
//   1. Gaussian blur of the image (smooths edges before texturing)
//   2. Levels: lift the black *output* level so shadows stay dotted
//      instead of collapsing to solid ink
//   3. Add uniform monochromatic noise
//   4. Hard Mix: threshold to pure ink/paper
//   5. Minimum filter (roundness): grow specks into circular dots
//   6. Ripple: displace the dots into hand-inked shapes
//   7. Unsharp mask: crisp the edges
//
// All stages are pure functions of global coordinates (per-pixel hash
// noise, lattice-noise displacement), computed on padded planes whose
// valid extent shrinks per stage — tile-invariant like every other model.
#pragma once
#include <string>

#include "grain/grain_model.h"

namespace grain {

// Primaries runs the entire chain per RGB channel with independent noise —
// the true mechanism behind the Photoshop stack's colored stipples:
// Hard Mix thresholds each channel to 0/1, so every dot lands on a corner
// of the RGB cube (R/G/B/C/M/Y/black/white) and the local dot mixture
// reconstructs the image color, dither-style. Per-channel dot growth gives
// the fringed secondary/tertiary edges.
enum class InkColorMode { Fixed, Image, Primaries };

// Seed noise for the Hard-Mix threshold — the genesis of the dots. White is
// the PS Add Noise look; blue spreads dots evenly (FM-screening character);
// pink clusters them into organic drifts; value pools them into soft cells.
enum class StippleNoise { White, Blue, Pink, Value };

struct InkStippleParams {
    float blurRadius = 3.0f;   // px, pre-blur (tutorial: 2-5)
    float lift = 0.35f;        // output-black lift, 0..0.8
    StippleNoise noiseType = StippleNoise::White;
    float noiseScale = 4.0f;   // feature scale for pink/value noise, px
    float noiseAmount = 1.0f;  // noise strength, 0..2
    float minRadius = 1.5f;    // Minimum-filter dot growth, px 0..6
    float rippleAmount = 2.5f; // displacement, px 0..8
    float rippleScale = 9.0f;  // displacement wavelength, px
    float sharpen = 0.4f;      // unsharp amount, 0..2
    InkColorMode inkMode = InkColorMode::Fixed;
    float ink[3] = {0.06f, 0.05f, 0.045f};
    float paper[3] = {0.97f, 0.96f, 0.93f};
    bool overpaint = false; // ink over the photo instead of paper
    uint64_t seed = 1;
};

InkColorMode inkColorModeFromString(const std::string& s);
StippleNoise stippleNoiseFromString(const std::string& s);

class InkStipple final : public GrainModel {
public:
    explicit InkStipple(InkStippleParams p);
    int lumaMarginFor(int64_t imageWidth) const override;
    bool wantsColorContext() const override { return true; }
    void render(const RenderRegion& r, const float* lumaEnc,
                float* out) const override;

private:
    void renderPrimaries(const RenderRegion& r, float* out) const;
    InkStippleParams p_;
};

} // namespace grain
