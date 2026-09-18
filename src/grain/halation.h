// Halation: highlight glow from light reflecting off the film base.
//
// Bright light penetrates the emulsion, bounces off the base, and re-exposes
// the surrounding emulsion — most strongly the red-sensitive layer, which
// sits closest to the base. The result is a soft red-orange halo around
// highlights (the look of stocks without an anti-halation backing, e.g.
// CineStill 800T). Model: threshold the input luminance with a soft knee,
// blur with a separable Gaussian whose radius is specified in µm on a 36mm
// frame (so it scales with image resolution like film grain), tint, and
// screen-blend over the image.
//
// This is a neighborhood effect: it requests a padded luma margin from the
// pipeline (see GrainModel::lumaMarginFor), which supplies edge-clamped
// input-image luma so halos bleed across tile boundaries seamlessly.
#pragma once
#include "grain/grain_model.h"

namespace grain {

struct HalationParams {
    float threshold = 0.65f; // encoded luma where glow starts
    float radiusUm = 600.0f; // halo radius, µm on a 36mm-wide frame
    float radiusPx = 0.0f;   // direct pixel override (0 = derive from µm)
    float strength = 0.6f;   // glow gain, 0..2
    float knee = 1.5f;       // exponent on the highlight excess
    float tintR = 1.0f;      // default: red-orange (red layer nearest base)
    float tintG = 0.30f;
    float tintB = 0.12f;
};

class Halation final : public GrainModel {
public:
    explicit Halation(HalationParams p);
    int lumaMarginFor(int64_t imageWidth) const override;
    void render(const RenderRegion& r, const float* lumaEnc,
                float* out) const override;

private:
    float radiusPxFor(int64_t imageWidth) const;
    int ownKernelRadius(int64_t imageWidth) const;
    HalationParams p_;
};

} // namespace grain
