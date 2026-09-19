#include "core/curve.h"

#include <algorithm>
#include <cmath>

namespace grain {

std::vector<CurvePoint> canonicalCurvePoints(std::vector<CurvePoint> pts) {
    pts.erase(std::remove_if(pts.begin(), pts.end(),
                             [](const CurvePoint& p) {
                                 return !std::isfinite(p.x) ||
                                        !std::isfinite(p.y);
                             }),
              pts.end());
    std::stable_sort(pts.begin(), pts.end(),
                     [](const CurvePoint& a, const CurvePoint& b) {
                         return a.x < b.x;
                     });
    // Drop duplicate x to keep segments well-defined; std::unique keeps the
    // first of each run, which after the stable sort is the first in input.
    pts.erase(std::unique(pts.begin(), pts.end(),
                          [](const CurvePoint& a, const CurvePoint& b) {
                              return std::abs(a.x - b.x) < kCurveKnotMergeEps;
                          }),
              pts.end());
    return pts;
}

void curveKnotDragInterval(double prevX, double nextX, double curX,
                           double& lo, double& hi) {
    const double gap = 2.0 * static_cast<double>(kCurveKnotMergeEps);
    lo = prevX + gap;
    hi = nextX - gap;
    if (!(lo <= hi)) lo = hi = curX; // no representable interior x: hold x
}

Curve::Curve(std::vector<CurvePoint> points)
    : points_(canonicalCurvePoints(std::move(points))) {

    // Fritsch-Carlson monotone tangents.
    size_t n = points_.size();
    slopes_.assign(n, 0.0f);
    if (n < 2) return;
    std::vector<float> d(n - 1);
    for (size_t i = 0; i + 1 < n; ++i) {
        float h = points_[i + 1].x - points_[i].x;
        d[i] = (points_[i + 1].y - points_[i].y) / std::max(h, 1e-6f);
    }
    slopes_[0] = d[0];
    slopes_[n - 1] = d[n - 2];
    for (size_t i = 1; i + 1 < n; ++i) {
        if (d[i - 1] * d[i] <= 0.0f) {
            slopes_[i] = 0.0f;
        } else {
            float h0 = points_[i].x - points_[i - 1].x;
            float h1 = points_[i + 1].x - points_[i].x;
            float w1 = 2.0f * h1 + h0;
            float w2 = h1 + 2.0f * h0;
            slopes_[i] = (w1 + w2) / (w1 / d[i - 1] + w2 / d[i]);
        }
    }
}

Curve Curve::midtonePeak(float peak) {
    peak = std::clamp(peak, 0.05f, 0.95f);
    std::vector<CurvePoint> pts;
    // Sampled beta-like bump 4*t*(1-t) warped so its maximum lands on `peak`.
    for (int i = 0; i <= 16; ++i) {
        float x = static_cast<float>(i) / 16.0f;
        float t = x < peak ? 0.5f * x / peak
                           : 0.5f + 0.5f * (x - peak) / (1.0f - peak);
        pts.push_back({x, 4.0f * t * (1.0f - t)});
    }
    return Curve(std::move(pts));
}

float Curve::eval(float x) const {
    if (points_.empty()) return 1.0f;
    if (points_.size() == 1) return points_.front().y;
    if (x <= points_.front().x) return points_.front().y;
    if (x >= points_.back().x) return points_.back().y;
    auto it = std::lower_bound(
        points_.begin(), points_.end(), x,
        [](const CurvePoint& p, float v) { return p.x < v; });
    size_t i1 = static_cast<size_t>(it - points_.begin());
    size_t i0 = i1 - 1;
    const CurvePoint& a = points_[i0];
    const CurvePoint& b = points_[i1];
    float h = b.x - a.x;
    if (h <= 0.0f) return a.y;
    float t = (x - a.x) / h;
    float t2 = t * t, t3 = t2 * t;
    // Cubic Hermite basis.
    return a.y * (2.0f * t3 - 3.0f * t2 + 1.0f) +
           slopes_[i0] * h * (t3 - 2.0f * t2 + t) +
           b.y * (-2.0f * t3 + 3.0f * t2) + slopes_[i1] * h * (t3 - t2);
}

} // namespace grain
