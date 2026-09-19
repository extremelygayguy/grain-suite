// High Pass layer: the classic frequency-split tool. Outputs the detail
// that a gaussian blur removes, scaled by `amount`:
//
//     g = (source - gaussian(source, radius)) * amount
//
// With the default Overlay blend the composite is sharpened exactly like
// the Photoshop High Pass + Overlay recipe; with Add it acts as an
// unsharp mask; at low opacity over a checkpoint it isolates texture.
// Deterministic (no RNG); the kernel extent is fixed by the layer's own radius (never by
// surplus context) so rendering stays tile-invariant.
#pragma once
#include "grain/grain_model.h"

namespace grain {

struct HighPassParams {
    float radius = 8.0f; // gaussian sigma ~ radius/2, like the blur layer
    float amount = 1.0f;
};

class HighPassLayer final : public GrainModel {
public:
    explicit HighPassLayer(HighPassParams p);
    int lumaMarginFor(int64_t imageWidth) const override;
    bool wantsColorContext() const override { return true; }
    void render(const RenderRegion& r, const float* lumaEnc,
                float* out) const override;

private:
    int ownKernelRadius() const;
    HighPassParams p_;
};

} // namespace grain
