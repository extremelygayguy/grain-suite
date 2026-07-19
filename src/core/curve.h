// Monotone-x curve evaluated with monotone cubic (PCHIP / Fritsch-Carlson)
// interpolation: smooth through the control points, never overshoots.
// Used for tone curves and tone-modulated grain amplitude.
#pragma once
#include <vector>

namespace grain {

struct CurvePoint {
    float x = 0.0f;
    float y = 0.0f;
};

class Curve {
public:
    Curve() = default;
    explicit Curve(std::vector<CurvePoint> points);

    // Default film response: amplitude peaks at mid-gray, fades toward
    // shadows and highlights. peak in [0,1] positions the maximum.
    static Curve midtonePeak(float peak = 0.5f);

    float eval(float x) const;
    bool empty() const { return points_.empty(); }
    const std::vector<CurvePoint>& points() const { return points_; }

private:
    std::vector<CurvePoint> points_;
    std::vector<float> slopes_; // PCHIP tangents, one per point
};

} // namespace grain
