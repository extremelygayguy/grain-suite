#include "grain/salt_pepper.h"

#include <algorithm>

#include "core/rng.h"

namespace grain {

SaltPepper::SaltPepper(SaltPepperParams p) : p_(p) {
    p_.amount = std::clamp(p_.amount, 0.0f, 0.25f);
    p_.balance = std::clamp(p_.balance, 0.0f, 1.0f);
    p_.size = std::clamp(p_.size, 1, 4);
}

void SaltPepper::render(const RenderRegion& r, const float* /*lumaEnc*/,
                        float* out) const {
    const int w = r.width, h = r.height;
    for (int y = 0; y < h; ++y) {
        int64_t cy = (r.y0 + y) / p_.size;
        for (int x = 0; x < w; ++x) {
            int64_t cx = (r.x0 + x) / p_.size;
            size_t o = (static_cast<size_t>(y) * w + x) * 3;
            uint64_t hcell = hashCoords(p_.seed, cx, cy, 61);
            if (p_.colorful) {
                for (int c = 0; c < 3; ++c) {
                    uint64_t hc = hashCoords(hcell, c, 3);
                    if (u01(hc) < p_.amount)
                        out[o + c] =
                            u01(hashCoords(hcell, c, 4)) < p_.balance ? 1.0f
                                                                      : -1.0f;
                    else
                        out[o + c] = 0.0f;
                }
            } else {
                float g = 0.0f;
                if (u01(hcell) < p_.amount)
                    g = u01(hashCoords(hcell, 1, 2)) < p_.balance ? 1.0f
                                                                  : -1.0f;
                out[o + 0] = g;
                out[o + 1] = g;
                out[o + 2] = g;
            }
        }
    }
}

} // namespace grain
