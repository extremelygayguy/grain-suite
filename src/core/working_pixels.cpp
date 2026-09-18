#include "core/working_pixels.h"

#include <algorithm>

namespace grain {

uint16_t quantizeWorkingSample(float v) {
    return static_cast<uint16_t>(std::clamp(v, 0.0f, 1.0f) * 65535.0f + 0.5f);
}

float dequantizeWorkingSample(uint16_t v) {
    return static_cast<float>(v) * (1.0f / 65535.0f);
}

void legacyWorkingCheckpoint(std::span<float> pixels) {
    for (float& v : pixels) v = dequantizeWorkingSample(quantizeWorkingSample(v));
}

// Converts a freshly-read chunk of rows to the encoded working domain
// (only needed for ICC sources; profile-free input is already sRGB-encoded).
void toWorkingEncoded(const ColorManager& cm, float* rows, int pixels, int channels) {
    if (!cm.usingIcc()) return;
    cm.toLinear(rows, pixels);
    size_t n = static_cast<size_t>(pixels) * channels;
    for (size_t i = 0; i < n; ++i) {
        if (channels == 4 && (i & 3) == 3) continue;
        rows[i] = linearToSrgb(rows[i]);
    }
}

void fromWorkingEncoded(const ColorManager& cm, float* rows, int pixels, int channels) {
    if (!cm.usingIcc()) return;
    size_t n = static_cast<size_t>(pixels) * channels;
    for (size_t i = 0; i < n; ++i) {
        if (channels == 4 && (i & 3) == 3) continue;
        rows[i] = srgbToLinear(rows[i]);
    }
    cm.fromLinear(rows, pixels);
}

} // namespace grain
