// Linear-light working space and color management.
//
// All grain math runs on 32-bit float pixels in linear light. Encoded source
// values are linearized on load and re-encoded on export. When the source
// carries an ICC profile, Little CMS performs the transform to/from a
// linear-sRGB working profile; otherwise the built-in sRGB curves are used.
#pragma once
#include <cstdint>
#include <cmath>
#include <memory>
#include <vector>

namespace grain {

inline float srgbToLinear(float v) {
    return v <= 0.04045f ? v / 12.92f
                         : std::pow((v + 0.055f) / 1.055f, 2.4f);
}
inline float linearToSrgb(float v) {
    if (v <= 0.0f) return 0.0f;
    if (v >= 1.0f) return 1.0f;
    return v <= 0.0031308f ? v * 12.92f
                           : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
}

// Rec.709/sRGB luma weights (linear domain).
inline float luma(float r, float g, float b) {
    return 0.2126f * r + 0.7152f * g + 0.0722f * b;
}

// Converts between encoded source values and the linear working space for
// interleaved float rows. channels is 1 (gray), 3 (RGB) or 4 (RGBA; alpha is
// passed through untouched).
class ColorManager {
public:
    // iccProfile may be empty: built-in sRGB curves are used.
    ColorManager(const std::vector<uint8_t>& iccProfile, int channels);
    ~ColorManager();
    ColorManager(const ColorManager&) = delete;
    ColorManager& operator=(const ColorManager&) = delete;

    void toLinear(float* row, int pixelCount) const;
    void fromLinear(float* row, int pixelCount) const;
    bool usingIcc() const { return fwd_ != nullptr; }

private:
    int channels_;
    void* fwd_ = nullptr; // cmsHTRANSFORM
    void* inv_ = nullptr;
};

} // namespace grain
