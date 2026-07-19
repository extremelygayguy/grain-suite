// Blend modes for compositing grain layers.
//
// Classic Photoshop-style modes are defined on encoded (display-gamma)
// values, so layers using them are composited in the encoded domain and
// converted back; "add" composites directly in linear light (physically
// additive grain, the default for film and sensor models).
#pragma once
#include <algorithm>
#include <string>

namespace grain {

enum class BlendMode { Add, Overlay, SoftLight, HardLight, Screen, Multiply };

inline BlendMode blendModeFromString(const std::string& s) {
    if (s == "overlay") return BlendMode::Overlay;
    if (s == "softLight") return BlendMode::SoftLight;
    if (s == "hardLight") return BlendMode::HardLight;
    if (s == "screen") return BlendMode::Screen;
    if (s == "multiply") return BlendMode::Multiply;
    return BlendMode::Add;
}

// base: encoded pixel value in [0,1]. g: signed grain value (typically a few
// percent, zero-mean). The grain "layer pixel" is the mode's neutral color
// plus g — mid-gray for Overlay/Soft/Hard Light, black for Screen, white for
// Multiply — so zero grain is a no-op for every mode.
inline float blend(BlendMode mode, float base, float g) {
    float b = std::clamp(base, 0.0f, 1.0f);
    switch (mode) {
    case BlendMode::Add:
        return base + g;
    case BlendMode::Overlay: {
        float t = std::clamp(0.5f + g, 0.0f, 1.0f);
        return b < 0.5f ? 2.0f * b * t : 1.0f - 2.0f * (1.0f - b) * (1.0f - t);
    }
    case BlendMode::SoftLight: { // Pegtop formulation: no discontinuity
        float t = std::clamp(0.5f + g, 0.0f, 1.0f);
        return (1.0f - 2.0f * t) * b * b + 2.0f * t * b;
    }
    case BlendMode::HardLight: {
        float t = std::clamp(0.5f + g, 0.0f, 1.0f);
        return t < 0.5f ? 2.0f * t * b : 1.0f - 2.0f * (1.0f - t) * (1.0f - b);
    }
    case BlendMode::Screen: { // neutral black: grain can only lighten
        float t = std::clamp(g, 0.0f, 1.0f);
        return 1.0f - (1.0f - b) * (1.0f - t);
    }
    case BlendMode::Multiply: { // neutral white: grain can only darken
        float t = std::clamp(1.0f + g, 0.0f, 1.0f);
        return b * t;
    }
    }
    return base;
}

inline bool blendsInLinear(BlendMode m) { return m == BlendMode::Add; }

} // namespace grain
