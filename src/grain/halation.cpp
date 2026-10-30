#include "grain/halation.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <vector>

namespace grain {

Halation::Halation(HalationParams p) : p_(std::move(p)) {
    p_.threshold = std::clamp(p_.threshold, 0.0f, 0.99f);
    p_.radiusUm = std::clamp(p_.radiusUm, 20.0f, 3000.0f);
    p_.strength = std::clamp(p_.strength, 0.0f, 4.0f);
    p_.knee = std::clamp(p_.knee, 0.5f, 4.0f);
}

float Halation::radiusPxFor(int64_t imageWidth) const {
    float r = p_.radiusPx > 0.0f
                  ? p_.radiusPx
                  : p_.radiusUm * static_cast<float>(imageWidth) / 36000.0f;
    return std::max(r, 1.0f);
}

int Halation::ownKernelRadius(int64_t imageWidth) const {
    // 3 sigma of the Gaussian, sigma = radius/2, capped at 384. Depends only
    // on this model's own parameters, never on the shared pass margin.
    float sigma = radiusPxFor(imageWidth) * 0.5f;
    return std::clamp(static_cast<int>(std::ceil(3.0f * sigma)), 1, 384);
}

int Halation::lumaMarginFor(int64_t imageWidth) const {
    return std::max(ownKernelRadius(imageWidth), 4);
}

void Halation::render(const RenderRegion& r, const float* lumaEnc,
                      float* out) const {
    const int w = r.width, h = r.height;
    const int m = r.lumaMargin;
    const int stride = r.lumaStride > 0 ? r.lumaStride : w;

    const float rasterScale = r.draft ? r.renderScale : 1.0f;
    float sigma = radiusPxFor(r.physicalWidth()) * rasterScale * 0.5f;
    const int K = std::clamp(static_cast<int>(std::ceil(3.0f * sigma)), 1, 384);
    if (m < K)
        throw std::logic_error("Halation: supplied luma margin is smaller than the kernel support");
    std::vector<float> kernel(static_cast<size_t>(K) + 1);
    float ksum = 0.0f;
    for (int i = 0; i <= K; ++i) {
        kernel[static_cast<size_t>(i)] =
            std::exp(-0.5f * static_cast<float>(i) * i / (sigma * sigma));
        ksum += kernel[static_cast<size_t>(i)] * (i == 0 ? 1.0f : 2.0f);
    }
    for (float& k : kernel) k /= ksum;

    // Only the K-pixel support around the region is read, even when the
    // shared pass margin m is larger (another layer's context).
    const int pw = w + 2 * K, ph = h + 2 * K;
    const int off = m - K; // padded-plane offset of the support's corner

    // Highlight excess above the threshold, soft knee.
    float invRange = 1.0f / (1.0f - p_.threshold);
    const bool linearKnee = p_.knee == 1.0f; // pow(x, 1) == x exactly
    std::vector<float> excess(static_cast<size_t>(pw) * ph);
    for (int y = 0; y < ph; ++y) {
        const float* lrow = lumaEnc + static_cast<size_t>(y + off) * stride + off;
        float* erow = excess.data() + static_cast<size_t>(y) * pw;
        for (int x = 0; x < pw; ++x) {
            float e = (lrow[x] - p_.threshold) * invRange;
            erow[x] = e <= 0.0f ? 0.0f
                    : linearKnee ? std::min(e, 1.0f)
                                 : std::pow(std::min(e, 1.0f), p_.knee);
        }
    }

    // Separable Gaussian: horizontal over the support rows (central columns
    // only), then vertical down to the region. Every tap lies inside the
    // support, so there is no clamping, and the tap loop runs outside the
    // pixel loop so the pixel loop vectorises. Each pixel still sums its
    // taps in the same order.
    std::vector<float> hpass(static_cast<size_t>(w) * ph);
    for (int y = 0; y < ph; ++y) {
        const float* erow = excess.data() + static_cast<size_t>(y) * pw + K;
        float* hrow = hpass.data() + static_cast<size_t>(y) * w;
        for (int x = 0; x < w; ++x) hrow[x] = kernel[0] * erow[x];
        for (int i = 1; i <= K; ++i) {
            const float k = kernel[static_cast<size_t>(i)];
            const float* left = erow - i;
            const float* right = erow + i;
            for (int x = 0; x < w; ++x) hrow[x] += k * (left[x] + right[x]);
        }
    }
    std::vector<float> acc(static_cast<size_t>(w));
    for (int y = 0; y < h; ++y) {
        const float* centre = hpass.data() + static_cast<size_t>(y + K) * w;
        for (int x = 0; x < w; ++x) acc[static_cast<size_t>(x)] = kernel[0] * centre[x];
        for (int i = 1; i <= K; ++i) {
            const float k = kernel[static_cast<size_t>(i)];
            const float* up = centre - static_cast<size_t>(i) * w;
            const float* down = centre + static_cast<size_t>(i) * w;
            for (int x = 0; x < w; ++x)
                acc[static_cast<size_t>(x)] += k * (up[x] + down[x]);
        }
        for (int x = 0; x < w; ++x) {
            float glow = p_.strength * acc[static_cast<size_t>(x)];
            size_t o = (static_cast<size_t>(y) * w + x) * 3;
            out[o + 0] = glow * p_.tintR;
            out[o + 1] = glow * p_.tintG;
            out[o + 2] = glow * p_.tintB;
        }
    }
}

} // namespace grain
