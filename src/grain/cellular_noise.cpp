#include "grain/cellular_noise.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "core/rng.h"

namespace grain {

namespace {
constexpr float kBaseStd = 0.04f;
} // namespace

CellularFeature cellularFeatureFromString(const std::string& s) {
    if (s == "f1") return CellularFeature::F1;
    if (s == "f2") return CellularFeature::F2;
    return CellularFeature::F2minusF1;
}

CellularMetric cellularMetricFromString(const std::string& s) {
    if (s == "manhattan") return CellularMetric::Manhattan;
    if (s == "chebyshev") return CellularMetric::Chebyshev;
    return CellularMetric::Euclidean;
}

CellularNoise::CellularNoise(CellularNoiseParams p) : p_(std::move(p)) {
    p_.cellSize = std::max(1.0f, p_.cellSize);
    p_.jitter = std::clamp(p_.jitter, 0.0f, 1.0f);

    // Measure the chosen combination's mean and spread ONCE, from a fixed
    // internal seed. Because the statistics are expressed in cell units they
    // hold at any cell size, and because they are constants the zero-mean
    // centring never depends on which region is being rendered — that would
    // have broken tile invariance.
    double sum = 0.0, sum2 = 0.0;
    const int probes = 4096;
    for (int i = 0; i < probes; ++i) {
        Pcg32 rng(hashCoords(0xce11u, i, 29, 11));
        const float v = featureAt(rng.u01() * 64.0f, rng.u01() * 64.0f);
        sum += v;
        sum2 += static_cast<double>(v) * v;
    }
    mean_ = static_cast<float>(sum / probes);
    const double var = sum2 / probes - static_cast<double>(mean_) * mean_;
    const float std = static_cast<float>(std::sqrt(std::max(var, 1e-12)));
    norm_ = std > 1e-6f ? 1.0f / std : 1.0f;
}

float CellularNoise::featureAt(float cxf, float cyf) const {
    const auto bx = static_cast<int64_t>(std::floor(cxf));
    const auto by = static_cast<int64_t>(std::floor(cyf));
    float f1 = std::numeric_limits<float>::max();
    float f2 = std::numeric_limits<float>::max();

    // One feature point per cell; the 3x3 neighbourhood is enough to find the
    // two nearest for any jitter in [0,1].
    for (int64_t gy = by - 1; gy <= by + 1; ++gy) {
        for (int64_t gx = bx - 1; gx <= bx + 1; ++gx) {
            Pcg32 rng(hashCoords(p_.seed, gx, gy, 53));
            const float jx = 0.5f + p_.jitter * (rng.u01() - 0.5f);
            const float jy = 0.5f + p_.jitter * (rng.u01() - 0.5f);
            const float dx = static_cast<float>(gx) + jx - cxf;
            const float dy = static_cast<float>(gy) + jy - cyf;
            float d;
            switch (p_.metric) {
                case CellularMetric::Manhattan:
                    d = std::abs(dx) + std::abs(dy);
                    break;
                case CellularMetric::Chebyshev:
                    d = std::max(std::abs(dx), std::abs(dy));
                    break;
                default:
                    d = std::sqrt(dx * dx + dy * dy);
                    break;
            }
            if (d < f1) {
                f2 = f1;
                f1 = d;
            } else if (d < f2) {
                f2 = d;
            }
        }
    }
    switch (p_.feature) {
        case CellularFeature::F1: return f1;
        case CellularFeature::F2: return f2;
        default: return f2 - f1; // zero on the boundary: the cell wall
    }
}

void CellularNoise::render(const RenderRegion& r, const float* /*lumaEnc*/,
                           float* out) const {
    const int w = r.width, h = r.height;
    const float s = r.renderScale > 0.0f ? r.renderScale : 1.0f;
    // Cell size is in FULL-RES pixels; drafts shrink it so the structure the
    // draft shows is the structure the exact render will produce.
    const float cs = std::max(0.5f, p_.cellSize * s);
    const float inv = 1.0f / cs;
    const float amp = kBaseStd * p_.amplitude * norm_;

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const float cxf = static_cast<float>(r.x0 + x) * inv;
            const float cyf = static_cast<float>(r.y0 + y) * inv;
            const float g = (featureAt(cxf, cyf) - mean_) * amp;
            const size_t o = (static_cast<size_t>(y) * w + x) * 3;
            out[o + 0] = g;
            out[o + 1] = g;
            out[o + 2] = g;
        }
    }
}

} // namespace grain
