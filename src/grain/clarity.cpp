#include "grain/clarity.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <vector>

namespace grain {

Clarity::Clarity(ClarityParams p) : p_(std::move(p)) {
    p_.amount = std::clamp(p_.amount, -1.0f, 1.0f);
    p_.radiusUm = std::clamp(p_.radiusUm, 100.0f, 5000.0f);
}

float Clarity::radiusPxFor(int64_t imageWidth) const {
    return std::max(p_.radiusUm * static_cast<float>(imageWidth) / 36000.0f,
                    2.0f);
}

int Clarity::ownKernelRadius(int64_t imageWidth) const {
    // 3 sigma of the Gaussian, sigma = radius/2, capped at 384. Depends only
    // on this model's own parameters, never on the shared pass margin.
    float sigma = radiusPxFor(imageWidth) * 0.5f;
    return std::clamp(static_cast<int>(std::ceil(3.0f * sigma)), 1, 384);
}

int Clarity::lumaMarginFor(int64_t imageWidth) const {
    return std::max(ownKernelRadius(imageWidth), 4);
}

void Clarity::render(const RenderRegion& r, const float* lumaEnc,
                     float* out) const {
    const int w = r.width, h = r.height;
    const int m = r.lumaMargin;
    const int stride = r.lumaStride > 0 ? r.lumaStride : w;

    const float rasterScale = r.draft ? r.renderScale : 1.0f;
    float sigma = radiusPxFor(r.physicalWidth()) * rasterScale * 0.5f;
    const int K = std::clamp(static_cast<int>(std::ceil(3.0f * sigma)), 1, 384);
    if (m < K)
        throw std::logic_error("Clarity: supplied luma margin is smaller than the kernel support");
    std::vector<float> kernel(static_cast<size_t>(K) + 1);
    float ksum = 0.0f;
    for (int i = 0; i <= K; ++i) {
        kernel[static_cast<size_t>(i)] =
            std::exp(-0.5f * static_cast<float>(i) * i / (sigma * sigma));
        ksum += kernel[static_cast<size_t>(i)] * (i == 0 ? 1.0f : 2.0f);
    }
    for (float& k : kernel) k /= ksum;

    const int pw = w + 2 * m, ph = h + 2 * m;
    std::vector<float> hpass(static_cast<size_t>(w) * ph);
    for (int y = 0; y < ph; ++y) {
        const float* lrow = lumaEnc + static_cast<size_t>(y) * stride;
        float* hrow = hpass.data() + static_cast<size_t>(y) * w;
        for (int x = 0; x < w; ++x) {
            int cx = x + m;
            float acc = kernel[0] * lrow[cx];
            for (int i = 1; i <= K; ++i)
                acc += kernel[static_cast<size_t>(i)] *
                       (lrow[std::max(cx - i, 0)] +
                        lrow[std::min(cx + i, pw - 1)]);
            hrow[x] = acc;
        }
    }
    for (int y = 0; y < h; ++y) {
        const float* lrow = lumaEnc + static_cast<size_t>(y + m) * stride;
        for (int x = 0; x < w; ++x) {
            int cy = y + m;
            float blur = kernel[0] * hpass[static_cast<size_t>(cy) * w + x];
            for (int i = 1; i <= K; ++i)
                blur += kernel[static_cast<size_t>(i)] *
                        (hpass[static_cast<size_t>(std::max(cy - i, 0)) * w + x] +
                         hpass[static_cast<size_t>(std::min(cy + i, ph - 1)) * w + x]);
            float l = lrow[x + m];
            float bell = 4.0f * l * (1.0f - l); // protect blacks and whites
            float d = p_.amount * 1.5f * (l - blur) * std::max(bell, 0.0f);
            size_t o = (static_cast<size_t>(y) * w + x) * 3;
            out[o + 0] = d;
            out[o + 1] = d;
            out[o + 2] = d;
        }
    }
}

} // namespace grain
