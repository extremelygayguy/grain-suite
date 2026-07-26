#include "grain/physical_grain.h"

#include <algorithm>
#include <cmath>

#include "core/rng.h"

namespace grain {

namespace {
constexpr float kPi = 3.14159265358979323846f;
// Keeps the normalised tone strictly below 1: at u = 1 the Poisson density
// log(1/(1-u)) is infinite (a fully covered plane needs infinitely many
// grains). The paper's epsilon, in gray levels.
constexpr float kEps = 0.1f / 255.0f;
constexpr float kZ999 = 3.0902323f; // 0.999 quantile of the standard normal
constexpr int kMaxPerCell = 24;     // bounds the worst case in blown highlights
} // namespace

PhysicalGrain::PhysicalGrain(PhysicalGrainParams p) : p_(std::move(p)) {
    p_.grainSizeUm = std::max(0.05f, p_.grainSizeUm);
    p_.sizeVariation = std::clamp(p_.sizeVariation, 0.0f, 0.95f);
    p_.samples = std::clamp(p_.samples, 1, 64);
    p_.filterSigma = std::clamp(p_.filterSigma, 0.05f, 4.0f);
}

float PhysicalGrain::radiusPx(int64_t imageWidth) const {
    // Same 36mm-frame convention as the film-grain model, so one number means
    // the same physical grain on any file. Diameter in, radius out.
    const float d = p_.grainSizeUm * static_cast<float>(imageWidth) / 36000.0f;
    return std::max(0.008f, d * 0.5f);
}

int PhysicalGrain::lumaMarginFor(int64_t imageWidth) const {
    const float mu = radiusPx(imageWidth);
    const float sigma = p_.sizeVariation * mu;
    float rm = mu;
    if (sigma > 0.0f) {
        const float sv = std::sqrt(std::log(1.0f + (sigma * sigma) /
                                                       (mu * mu)));
        const float m = std::log(mu) - 0.5f * sv * sv;
        rm = std::exp(m + kZ999 * sv);
    }
    // The Gaussian the field is viewed through reaches ~3 sigma (output px),
    // and a grain up to rm away (input px) can still cover the sample point.
    return static_cast<int>(std::ceil(3.0f * p_.filterSigma + rm)) + 2;
}

void PhysicalGrain::render(const RenderRegion& r, const float* lumaEnc,
                           float* out) const {
    const int w = r.width, h = r.height;
    const float s = r.renderScale > 0.0f ? r.renderScale : 1.0f;

    // Grain geometry lives in FULL-RESOLUTION input pixels; the draft raster
    // is just a zoom of the same continuous field, which is exactly the
    // paper's zoom factor s. So a decimated draft shows the same grain the
    // exact render will, only sampled more coarsely.
    const float mu = radiusPx(r.imageWidth);
    const float sigma = p_.sizeVariation * mu;
    float logM = 0.0f, logS = 0.0f, rm = mu;
    if (sigma > 0.0f) {
        logS = std::sqrt(std::log(1.0f + (sigma * sigma) / (mu * mu)));
        logM = std::log(mu) - 0.5f * logS * logS;
        rm = std::exp(logM + kZ999 * logS);
    }
    // Cell size divides the unit input pixel a whole number of times, so a
    // cell never straddles two input pixels and the density is well defined.
    const float delta = 1.0f / std::ceil(1.0f / mu);
    const float invDelta = 1.0f / delta;
    const float meanArea = kPi * (mu * mu + sigma * sigma); // E[pi r^2]

    const int m = r.lumaMargin;
    const int stride = r.lumaStride > 0 ? r.lumaStride : w;

    // Encoded luma at a point given in region-raster coordinates, clamped
    // into the padded plane.
    auto lumaRegion = [&](float rx, float ry) {
        int xi = static_cast<int>(std::lround(rx));
        int yi = static_cast<int>(std::lround(ry));
        xi = std::clamp(xi, -m, w - 1 + m);
        yi = std::clamp(yi, -m, h - 1 + m);
        return lumaEnc[static_cast<size_t>(yi + m) * stride + (xi + m)];
    };
    // ...and at a point given in full-resolution input coordinates.
    auto lumaInput = [&](float ix, float iy) {
        return lumaRegion(ix * s - static_cast<float>(r.x0),
                          iy * s - static_cast<float>(r.y0));
    };

    // Is the continuous point (px, py) — input coordinates — covered by any
    // grain? Grains are regenerated on demand from their cell's coordinates,
    // so nothing is stored and the answer is identical from any tile.
    auto covered = [&](float px, float py) -> bool {
        const auto cx0 = static_cast<int64_t>(std::floor((px - rm) * invDelta));
        const auto cx1 = static_cast<int64_t>(std::floor((px + rm) * invDelta));
        const auto cy0 = static_cast<int64_t>(std::floor((py - rm) * invDelta));
        const auto cy1 = static_cast<int64_t>(std::floor((py + rm) * invDelta));
        for (int64_t cy = cy0; cy <= cy1; ++cy) {
            for (int64_t cx = cx0; cx <= cx1; ++cx) {
                // Local tone sets how densely this cell is seeded, so the
                // grain averages back to the photograph.
                const float u = std::clamp(
                    lumaInput((static_cast<float>(cx) + 0.5f) * delta,
                              (static_cast<float>(cy) + 0.5f) * delta),
                    0.0f, 1.0f - kEps);
                const float lambdaArea =
                    std::log(1.0f / (1.0f - u)) / meanArea;
                const float perCell = lambdaArea * delta * delta;
                if (perCell <= 0.0f) continue;
                Pcg32 rng(hashCoords(p_.seed, cx, cy, 23));
                const int q = std::min(poisson(rng, perCell), kMaxPerCell);
                for (int i = 0; i < q; ++i) {
                    const float gx = (static_cast<float>(cx) + rng.u01()) * delta;
                    const float gy = (static_cast<float>(cy) + rng.u01()) * delta;
                    float rad = mu;
                    if (sigma > 0.0f)
                        rad = std::min(std::exp(logM + logS * rng.gauss()), rm);
                    const float dx = px - gx, dy = py - gy;
                    if (dx * dx + dy * dy < rad * rad) return true;
                }
            }
        }
        return false;
    };

    const int n = p_.samples;
    const float invN = 1.0f / static_cast<float>(n);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const int64_t gx = r.x0 + x, gy = r.y0 + y;
            // Monte Carlo offsets are drawn per output pixel from its own
            // coordinates: decorrelated between pixels, yet still a pure
            // function of position, so tiles stay bit-identical.
            Pcg32 pr(hashCoords(p_.seed, gx, gy, 91));
            int hits = 0;
            for (int k = 0; k < n; ++k) {
                const float ox = p_.filterSigma * pr.gauss();
                const float oy = p_.filterSigma * pr.gauss();
                const float px = (static_cast<float>(gx) + 0.5f + ox) / s;
                const float py = (static_cast<float>(gy) + 0.5f + oy) / s;
                if (covered(px, py)) ++hits;
            }
            // The model renders the photograph itself; the stack wants a
            // signed, zero-mean layer. Coverage probability equals the local
            // tone by construction, so the difference is the grain alone.
            const float v = static_cast<float>(hits) * invN;
            const float u0 = std::clamp(lumaRegion(static_cast<float>(x),
                                                   static_cast<float>(y)),
                                        0.0f, 1.0f);
            const float g = (v - u0) * p_.amplitude;
            const size_t o = (static_cast<size_t>(y) * w + x) * 3;
            out[o + 0] = g;
            out[o + 1] = g;
            out[o + 2] = g;
        }
    }
}

} // namespace grain
