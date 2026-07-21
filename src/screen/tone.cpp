#include "screen/tone.h"

#include <algorithm>
#include <cmath>

namespace grain::screen {

std::vector<uint8_t> buildToneLut(const ToneParams& t) {
    std::vector<uint8_t> lut(65536);
    for (int i = 0; i < 65536; ++i) {
        float v = static_cast<float>(i) / 65535.0f;
        v = t.levels.apply(v);
        if (!t.curve.empty()) v = t.curve.eval(v);
        v = std::clamp(v, 0.0f, 1.0f);
        lut[static_cast<size_t>(i)] =
            static_cast<uint8_t>(v * 255.0f + 0.5f);
    }
    return lut;
}

} // namespace grain::screen
