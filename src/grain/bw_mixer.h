// Black & White mixer: Photoshop-style per-hue tonal remapping, applied as
// an adjustment layer over the running composite. Each pixel decomposes
// into its neutral base plus two adjacent hue contributions; the six
// sliders weight those contributions into the output gray. Pull a hue
// toward 3 to wash it to white ("drawn-in" highlights), toward -2 to crush
// it to black.
#pragma once
#include <algorithm>

#include "core/stack.h"

namespace grain {

struct BwMixerParams {
    // Photoshop defaults; PS range -200%..300% maps to -2..3.
    float reds = 0.40f;
    float yellows = 0.60f;
    float greens = 0.40f;
    float cyans = 0.60f;
    float blues = 0.20f;
    float magentas = 0.80f;
};

class BwMixer final : public PixelAdjustment {
public:
    explicit BwMixer(BwMixerParams p) : p_(p) {}

    void apply(float* px) const override {
        float r = px[0], g = px[1], b = px[2];
        float gray;
        // Sort order picks the primary hue (max channel) and the secondary
        // hue (the pair); the minimum is the neutral base.
        if (r >= g && g >= b)
            gray = b + p_.yellows * (g - b) + p_.reds * (r - g);
        else if (g >= r && r >= b)
            gray = b + p_.yellows * (r - b) + p_.greens * (g - r);
        else if (g >= b && b >= r)
            gray = r + p_.cyans * (b - r) + p_.greens * (g - b);
        else if (b >= g && g >= r)
            gray = r + p_.cyans * (g - r) + p_.blues * (b - g);
        else if (b >= r && r >= g)
            gray = g + p_.magentas * (r - g) + p_.blues * (b - r);
        else
            gray = g + p_.magentas * (b - g) + p_.reds * (r - b);
        gray = std::clamp(gray, 0.0f, 1.0f);
        px[0] = px[1] = px[2] = gray;
    }

private:
    BwMixerParams p_;
};

} // namespace grain
