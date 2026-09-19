// Clarity: midtone local contrast (wide-radius unsharp mask on luminance).
//
// delta = amount * (luma - gaussianBlur(luma)) * bell(luma), where the bell
// protects blacks and whites from clipping. Runs as a hidden base layer via
// the padded-luma neighborhood mechanism, so it is seam-free at any tiling.
#pragma once
#include "grain/grain_model.h"

namespace grain {

struct ClarityParams {
    float amount = 0.0f;      // -1..1; negative softens
    float radiusUm = 1500.0f; // on a 36mm frame, like halation
};

class Clarity final : public GrainModel {
public:
    explicit Clarity(ClarityParams p);
    int lumaMarginFor(int64_t imageWidth) const override;
    void render(const RenderRegion& r, const float* lumaEnc,
                float* out) const override;

private:
    float radiusPxFor(int64_t imageWidth) const;
    int ownKernelRadius(int64_t imageWidth) const;
    ClarityParams p_;
};

} // namespace grain
