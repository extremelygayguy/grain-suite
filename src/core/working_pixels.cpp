#include "core/working_pixels.h"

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

void quantizeWorkingRow(const float* src, uint16_t* dst, size_t n) {
    for (size_t i = 0; i < n; ++i) dst[i] = quantizeWorkingSample(src[i]);
}

void dequantizeWorkingRow(const uint16_t* src, float* dst, size_t n) {
    for (size_t i = 0; i < n; ++i) dst[i] = dequantizeWorkingSample(src[i]);
}

void legacyWorkingCheckpoint(std::span<float> samples) {
    for (float& s : samples)
        s = dequantizeWorkingSample(quantizeWorkingSample(s));
}

} // namespace grain
