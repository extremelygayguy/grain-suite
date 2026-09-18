#include "grain/high_pass.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <vector>

namespace grain {

HighPassLayer::HighPassLayer(HighPassParams p) : p_(p) {
    p_.radius = std::clamp(p_.radius, 0.1f, 250.0f);
}

int HighPassLayer::ownKernelRadius() const {
    // 3 sigma of gaussian support, sigma = radius/2 (floored at 0.4),
    // capped at 256 taps. Depends only on this layer's own radius.
    const float sigma = std::max(0.4f, p_.radius * 0.5f);
    return std::min(256, static_cast<int>(std::ceil(sigma * 3.0f)));
}

int HighPassLayer::lumaMarginFor(int64_t /*imageWidth*/) const {
    return std::min(256, static_cast<int>(std::ceil(p_.radius * 1.5f)) + 1);
}

void HighPassLayer::render(const RenderRegion& r, const float* /*lumaEnc*/,
                           float* out) const {
    const int w = r.width, h = r.height;
    const int m = r.lumaMargin;
    const int stride = r.lumaStride;
    const float* ctx = r.colorCtx;
    if (!ctx || m <= 0) { // no context: emit silence (identity under blend)
        std::fill(out, out + static_cast<size_t>(w) * h * 3, 0.0f);
        return;
    }

    const float sigma = std::max(0.4f, p_.radius * 0.5f);
    // Own support only; the supplied margin is validated, not used to widen.
    const int k = ownKernelRadius();
    if (m < k)
        throw std::invalid_argument("HighPass: supplied context margin " +
                                    std::to_string(m) + " is below its kernel radius " +
                                    std::to_string(k));
    std::vector<float> kern(static_cast<size_t>(k) + 1);
    float norm = 0.0f;
    for (int i = 0; i <= k; ++i) {
        kern[static_cast<size_t>(i)] =
            std::exp(-0.5f * (static_cast<float>(i) / sigma) *
                     (static_cast<float>(i) / sigma));
        norm += kern[static_cast<size_t>(i)] * (i == 0 ? 1.0f : 2.0f);
    }
    for (float& v : kern) v /= norm;

    // ctx pixel (x, y) in region coords, x/y may range into the margin.
    auto at = [&](int x, int y, int c) {
        return ctx[(static_cast<size_t>(y + m) * stride + (x + m)) * 3 + c];
    };

    // Horizontal pass over the rows the vertical pass will need.
    std::vector<float> tmp(static_cast<size_t>(w) * (h + 2 * k) * 3);
    for (int y = -k; y < h + k; ++y) {
        float* trow = tmp.data() + static_cast<size_t>(y + k) * w * 3;
        for (int x = 0; x < w; ++x) {
            for (int c = 0; c < 3; ++c) {
                float acc = at(x, y, c) * kern[0];
                for (int i = 1; i <= k; ++i)
                    acc += (at(x - i, y, c) + at(x + i, y, c)) *
                           kern[static_cast<size_t>(i)];
                trow[static_cast<size_t>(x) * 3 + c] = acc;
            }
        }
    }
    // Vertical pass + high-pass difference.
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            for (int c = 0; c < 3; ++c) {
                float acc =
                    tmp[(static_cast<size_t>(y + k) * w + x) * 3 + c] * kern[0];
                for (int i = 1; i <= k; ++i)
                    acc += (tmp[(static_cast<size_t>(y + k - i) * w + x) * 3 + c] +
                            tmp[(static_cast<size_t>(y + k + i) * w + x) * 3 + c]) *
                           kern[static_cast<size_t>(i)];
                out[(static_cast<size_t>(y) * w + x) * 3 + c] =
                    (at(x, y, c) - acc) * p_.amount;
            }
        }
    }
}

} // namespace grain
