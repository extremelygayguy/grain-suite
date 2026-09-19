// Point-op adjustment layers: per-pixel transforms of the running
// composite (same integration path as the B&W mixer — opacity-mixed and
// Blend If-gated by the pipeline).
//
//   InvertAdjust      — mix toward the photographic negative
//   HueSatAdjust      — hue rotation, saturation, vibrancy, lightness
//   GradientMapAdjust — luma -> 3-stop color gradient (the generic form
//                       of the stipple duotone: shadows=ink, paper=white)
#pragma once
#include <algorithm>
#include <cmath>

#include "core/stack.h"

namespace grain {

inline float adjLuma(const float* px) {
    return 0.2126f * px[0] + 0.7152f * px[1] + 0.0722f * px[2];
}

class InvertAdjust final : public PixelAdjustment {
public:
    explicit InvertAdjust(float amount) : a_(std::clamp(amount, 0.0f, 1.0f)) {}
    void apply(float* px) const override {
        for (int c = 0; c < 3; ++c)
            px[c] = px[c] + ((1.0f - px[c]) - px[c]) * a_;
    }
    bool supportsMonochrome() const override { return true; }
    void applyMonochrome(float& gray) const override {
        gray = gray + ((1.0f - gray) - gray) * a_;
    }

private:
    float a_;
};

struct HueSatParams {
    float hue = 0.0f;        // degrees, -180..180
    float saturation = 0.0f; // -1..1
    float vibrancy = 0.0f;   // -1..1, stronger on muted colors
    float lightness = 0.0f;  // -1..1, range-preserving
};

class HueSatAdjust final : public PixelAdjustment {
public:
    explicit HueSatAdjust(HueSatParams p) : p_(p) {
        // SVG feColorMatrix hueRotate coefficients.
        double a = p_.hue * 3.14159265358979323846 / 180.0;
        double c = std::cos(a), s = std::sin(a);
        m_[0][0] = 0.213 + c * 0.787 - s * 0.213;
        m_[0][1] = 0.715 - c * 0.715 - s * 0.715;
        m_[0][2] = 0.072 - c * 0.072 + s * 0.928;
        m_[1][0] = 0.213 - c * 0.213 + s * 0.143;
        m_[1][1] = 0.715 + c * 0.285 + s * 0.140;
        m_[1][2] = 0.072 - c * 0.072 - s * 0.283;
        m_[2][0] = 0.213 - c * 0.213 - s * 0.787;
        m_[2][1] = 0.715 - c * 0.715 + s * 0.715;
        m_[2][2] = 0.072 + c * 0.928 + s * 0.072;
    }

    void apply(float* px) const override {
        if (p_.hue != 0.0f) {
            float r = px[0], g = px[1], b = px[2];
            for (int c = 0; c < 3; ++c)
                px[c] = static_cast<float>(m_[c][0] * r + m_[c][1] * g +
                                           m_[c][2] * b);
        }
        float lum = adjLuma(px);
        float scale = 1.0f + p_.saturation;
        if (p_.vibrancy != 0.0f) {
            float mx = std::max({px[0], px[1], px[2]});
            float mn = std::min({px[0], px[1], px[2]});
            scale += p_.vibrancy * (1.0f - std::clamp(mx - mn, 0.0f, 1.0f));
        }
        for (int c = 0; c < 3; ++c) {
            float v = lum + (px[c] - lum) * scale;
            if (p_.lightness > 0.0f)
                v += p_.lightness * (1.0f - v);
            else if (p_.lightness < 0.0f)
                v += p_.lightness * v;
            px[c] = std::clamp(v, 0.0f, 1.0f);
        }
    }

private:
    HueSatParams p_;
    double m_[3][3];
};

struct GradientMapParams {
    float shadow[3] = {0.0f, 0.0f, 0.0f};
    float mid[3] = {0.5f, 0.5f, 0.5f};
    float high[3] = {1.0f, 1.0f, 1.0f};
    float midPos = 0.5f; // luma position of the mid stop
};

class GradientMapAdjust final : public PixelAdjustment {
public:
    explicit GradientMapAdjust(GradientMapParams p) : p_(p) {
        p_.midPos = std::clamp(p_.midPos, 0.01f, 0.99f);
    }

    void apply(float* px) const override {
        float t = std::clamp(adjLuma(px), 0.0f, 1.0f);
        if (t <= p_.midPos) {
            float f = t / p_.midPos;
            for (int c = 0; c < 3; ++c)
                px[c] = p_.shadow[c] + (p_.mid[c] - p_.shadow[c]) * f;
        } else {
            float f = (t - p_.midPos) / (1.0f - p_.midPos);
            for (int c = 0; c < 3; ++c)
                px[c] = p_.mid[c] + (p_.high[c] - p_.mid[c]) * f;
        }
    }

private:
    GradientMapParams p_;
};

} // namespace grain
