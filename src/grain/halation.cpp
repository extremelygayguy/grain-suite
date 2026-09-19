#include "grain/halation.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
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
    // 3 sigma of the Gaussian, sigma = radius/2, capped at 384 taps. Depends
    // only on this model's own parameters, never on the context supplied.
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

    float sigma = radiusPxFor(r.imageWidth) * 0.5f;
    // Kernel extent comes from this model's own support; the supplied margin
    // is only validated and used for indexing, never to widen the kernel.
    const int K = ownKernelRadius(r.imageWidth);
    if (m < K)
        throw std::invalid_argument("Halation: supplied context margin " +
                                    std::to_string(m) + " is below its kernel radius " +
                                    std::to_string(K));
    std::vector<float> kernel(static_cast<size_t>(K) + 1);
    float ksum = 0.0f;
    for (int i = 0; i <= K; ++i) {
        kernel[static_cast<size_t>(i)] =
            std::exp(-0.5f * static_cast<float>(i) * i / (sigma * sigma));
        ksum += kernel[static_cast<size_t>(i)] * (i == 0 ? 1.0f : 2.0f);
    }
    for (float& k : kernel) k /= ksum;

    // Highlight excess above the threshold, soft knee.
    const int pw = w + 2 * m, ph = h + 2 * m;
    float invRange = 1.0f / (1.0f - p_.threshold);
    std::vector<float> excess(static_cast<size_t>(pw) * ph);
    for (int y = 0; y < ph; ++y) {
        const float* lrow = lumaEnc + static_cast<size_t>(y) * stride;
        float* erow = excess.data() + static_cast<size_t>(y) * pw;
        for (int x = 0; x < pw; ++x) {
            float e = (lrow[x] - p_.threshold) * invRange;
            erow[x] = e <= 0.0f ? 0.0f : std::pow(std::min(e, 1.0f), p_.knee);
        }
    }

    // Separable Gaussian. Horizontal over all padded rows (central columns
    // only), then vertical down to the region.
    std::vector<float> hpass(static_cast<size_t>(w) * ph);
    for (int y = 0; y < ph; ++y) {
        const float* erow = excess.data() + static_cast<size_t>(y) * pw;
        float* hrow = hpass.data() + static_cast<size_t>(y) * w;
        for (int x = 0; x < w; ++x) {
            int cx = x + m;
            float acc = kernel[0] * erow[cx];
            for (int i = 1; i <= K; ++i)
                acc += kernel[static_cast<size_t>(i)] *
                       (erow[std::max(cx - i, 0)] +
                        erow[std::min(cx + i, pw - 1)]);
            hrow[x] = acc;
        }
    }
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            int cy = y + m;
            float acc = kernel[0] * hpass[static_cast<size_t>(cy) * w + x];
            for (int i = 1; i <= K; ++i)
                acc += kernel[static_cast<size_t>(i)] *
                       (hpass[static_cast<size_t>(std::max(cy - i, 0)) * w + x] +
                        hpass[static_cast<size_t>(std::min(cy + i, ph - 1)) * w + x]);
            float glow = p_.strength * acc;
            size_t o = (static_cast<size_t>(y) * w + x) * 3;
            out[o + 0] = glow * p_.tintR;
            out[o + 1] = glow * p_.tintG;
            out[o + 2] = glow * p_.tintB;
        }
    }
}

} // namespace grain
