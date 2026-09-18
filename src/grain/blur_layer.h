// Blur layer: neighborhood blurs as stack layers. As a tap from the
// original it blends the blurred source into the chain; after an
// input:composite checkpoint it blurs the running result — a true blur
// adjustment layer (stipple -> checkpoint -> blur -> re-stipple works).
//
// Modes:
//   gaussian — the classic separable soften
//   bokeh    — flat disc kernel (real out-of-focus discs); highlightBoost
//              pumps speculars so they bloom like lens bokeh
//   motion   — straight-line path blur at `angle`
//   spin     — arc blur around the image center (radius = degrees of arc)
//   zoom     — radial blur from the image center (radius = % reach)
//   surface  — bilateral: smooths texture, preserves edges (great before
//              a stipple layer)
//   kuwahara — edge-preserving painterly quantizer: each pixel takes the
//              mean of its least-varying quadrant, yielding flat
//              oil-paint patches
//
// Fully deterministic (no RNG); sample offsets are capped at the layer's
// own context margin, so rendering stays tile-invariant.
#pragma once
#include <string>

#include "grain/grain_model.h"

namespace grain {

enum class BlurMode { Gaussian, Bokeh, Motion, Spin, Zoom, Surface, Kuwahara };

BlurMode blurModeFromString(const std::string& s);

// The radius value a mode actually consumes after every clamp its render()
// path applies, including Kuwahara's ceil() to an integer quadrant window
// (Kuwahara has no other use for the fractional part; Surface stays
// continuous, only range-capped). One shared function so the constructor,
// the render loop, and any future descriptor/UI code agree on what
// "effective" means per mode — not three independently drifting copies.
float effectiveBlurRadius(BlurMode mode, float radius);

struct BlurLayerParams {
    BlurMode mode = BlurMode::Gaussian;
    float radius = 6.0f;    // px; spin: degrees of arc; zoom: % reach
    float angle = 0.0f;     // motion direction, degrees
    float threshold = 0.15f; // surface: edge-stopping luma difference
    float highlightBoost = 1.0f; // bokeh: 1 = off, up to 3
};

class BlurLayer final : public GrainModel {
public:
    explicit BlurLayer(BlurLayerParams p);
    int lumaMarginFor(int64_t imageWidth) const override;
    bool wantsColorContext() const override { return true; }
    void render(const RenderRegion& r, const float* lumaEnc,
                float* out) const override;

private:
    BlurLayerParams p_;
};

} // namespace grain
