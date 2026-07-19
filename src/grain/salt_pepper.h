// Salt & pepper: impulse noise — random specks slammed to pure white
// (salt) or pure black (pepper). The model emits +1/-1 deltas; the blend
// clamp turns them into full replacement at opacity 1, partial corruption
// below. `colorful` rolls each RGB channel independently, so specks land
// on RGB-cube corners instead of black/white — kin to the primaries
// stipple modes. Speck size uses a coordinate grid (pure per-pixel
// function: tile-invariant, no margins needed).
#pragma once
#include "grain/grain_model.h"

namespace grain {

struct SaltPepperParams {
    float amount = 0.03f;  // probability a speck cell fires, 0..0.25
    float balance = 0.5f;  // 0 = all pepper (black), 1 = all salt (white)
    int size = 1;          // speck size in px, 1..4
    bool colorful = false; // independent per-channel impulses
    uint64_t seed = 1;
};

class SaltPepper final : public GrainModel {
public:
    explicit SaltPepper(SaltPepperParams p);
    void render(const RenderRegion& r, const float* lumaEnc,
                float* out) const override;

private:
    SaltPepperParams p_;
};

} // namespace grain
