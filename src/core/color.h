// Linear-light working space and color management.
//
// All grain math runs on 32-bit float pixels in linear light. Encoded source
// values are linearized on load and re-encoded on export. When the source
// carries an ICC profile, Little CMS performs the transform to/from a
// linear working profile — RGB primaries for a 3/4-channel source, a plain
// linear gray profile for a 1-channel source; otherwise (no embedded
// profile) the built-in sRGB curves are used for either. An embedded
// profile whose bytes are unreadable, or whose color space doesn't match
// the image's channel count, is a hard error — it is never silently
// treated as if the image were untagged.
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

// 65536-entry LUT versions of the sRGB curves for per-pixel hot paths
// (the RIP touches every plane pixel; pow() per sample dominates there).
// Index = input in [0,1] quantized to 16 bits; worst-case error is far
// below one 8-bit step in both directions (both curves have bounded
// slope on [0,1]). Built once, thread-safe.
const float* srgbToLinearLut();
const float* linearToSrgbLut();
inline float lutCurve(const float* lut, float v) {
    v = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
    return lut[static_cast<int>(v * 65535.0f + 0.5f)];
}

// Converts between encoded source values and the linear working space for
// interleaved float rows. channels is 1 (gray), 3 (RGB) or 4 (RGBA; alpha is
// passed through untouched).
class ColorManager {
public:
    // iccProfile may be empty: built-in sRGB curves are used. A nonempty
    // profile is required to be well-formed LCMS bytes whose color space
    // matches `channels` (RGB for 3/4, Gray for 1); throws
    // std::runtime_error otherwise, including if LCMS fails to build the
    // resulting transform.
    ColorManager(const std::vector<uint8_t>& iccProfile, int channels);
    virtual ~ColorManager();
    ColorManager(const ColorManager&) = delete;
    ColorManager& operator=(const ColorManager&) = delete;

    // Virtual only so a test can subclass and count transform invocations
    // (to prove an identity export performs none); called per band or slice,
    // never per pixel. Large ICC boundaries may invoke these concurrently
    // on disjoint pixel buffers; overrides must also be thread-safe.
    virtual void toLinear(float* row, int pixelCount) const;
    virtual void fromLinear(float* row, int pixelCount) const;
    bool usingIcc() const { return fwd_ != nullptr; }

private:
    int channels_;
    void* fwd_ = nullptr; // cmsHTRANSFORM
    void* inv_ = nullptr;
};

} // namespace grain
