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

// x values closer than this are the same knot: the engine keeps only one.
constexpr float kCurveKnotMergeEps = 1e-6f;

// The one canonical knot set the engine consumes and the editor displays:
// non-finite points dropped, sorted by x (stable, so among knots sharing an
// x the FIRST one in input order wins), duplicate-x knots removed. Valid
// closely spaced knots are preserved untouched.
std::vector<CurvePoint> canonicalCurvePoints(std::vector<CurvePoint> pts);

// Legal x range for dragging an interior knot at curX between neighbours at
// prevX and nextX: strictly inside them by twice the merge epsilon (so the
// engine never merges the dragged knot into a neighbour). Always returns
// lo <= hi; when the neighbours leave no room the knot's x is held fixed
// (lo == hi == curX) so callers can pass the result straight to std::clamp.
void curveKnotDragInterval(double prevX, double nextX, double curX,
                           double& lo, double& hi);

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
