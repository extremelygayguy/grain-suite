#include "core/working_pixels.h"

#include <cstddef>

namespace grain {

void toWorkingEncoded(const ColorManager& cm, float* rows, int pixels,
                      int channels) {
    if (!cm.usingIcc()) return;
    cm.toLinear(rows, pixels);
    size_t n = static_cast<size_t>(pixels) * channels;
    for (size_t i = 0; i < n; ++i) {
        if (channels == 4 && (i & 3) == 3) continue;
        rows[i] = linearToSrgb(rows[i]);
    }
}

void fromWorkingEncoded(const ColorManager& cm, float* rows, int pixels,
                        int channels) {
    if (!cm.usingIcc()) return;
    size_t n = static_cast<size_t>(pixels) * channels;
    for (size_t i = 0; i < n; ++i) {
        if (channels == 4 && (i & 3) == 3) continue;
        rows[i] = srgbToLinear(rows[i]);
    }
    cm.fromLinear(rows, pixels);
}

uint16_t legacyWorkingQuantize(float v) {
    // Same as std::clamp(v, 0, 1) for every non-NaN v; NaN falls to 0.
    const float c = v > 0.0f ? (v < 1.0f ? v : 1.0f) : 0.0f;
    return static_cast<uint16_t>(c * 65535.0f + 0.5f);
}

void legacyWorkingCheckpoint(std::span<float> samples) {
    for (float& s : samples) s = legacyWorkingDequantize(legacyWorkingQuantize(s));
}

} // namespace grain
