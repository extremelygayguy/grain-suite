#include "screen/plane_writer.h"

#include <algorithm>
#include <stdexcept>

#include "core/color.h"

namespace grain::screen {

PlaneWriter::PlaneWriter(int64_t planeW, int64_t planeH,
                         const tile::Rect64& artRect, int channels,
                         RowSink sink)
    : planeW_(planeW), planeH_(planeH), art_(artRect), ch_(channels),
      sink_(std::move(sink)) {
    rowBuf_.assign(static_cast<size_t>(planeW_), 1.0f); // paper
}

void PlaneWriter::emitPaperRows(int64_t count) {
    std::fill(rowBuf_.begin(), rowBuf_.end(), 1.0f);
    for (int64_t i = 0; i < count; ++i) {
        sink_(rowBuf_.data(), 1);
        ++emitted_;
    }
}

void PlaneWriter::writeRows(int count, const float* src) {
    if (artSeen_ == 0 && count > 0) emitPaperRows(art_.y);
    for (int r = 0; r < count; ++r) {
        const float* px = src + static_cast<size_t>(r) * art_.w * ch_;
        std::fill(rowBuf_.begin(), rowBuf_.begin() + art_.x, 1.0f);
        std::fill(rowBuf_.begin() + art_.right(), rowBuf_.end(), 1.0f);
        float* dst = rowBuf_.data() + art_.x;
        if (ch_ == 1) {
            std::copy(px, px + art_.w, dst);
        } else {
            // Encoded RGB -> linear luma -> encoded gray.
            for (int64_t x = 0; x < art_.w; ++x) {
                const float* p = px + x * ch_;
                const float y = luma(srgbToLinear(p[0]), srgbToLinear(p[1]),
                                     srgbToLinear(p[2]));
                dst[x] = linearToSrgb(y);
            }
        }
        sink_(rowBuf_.data(), 1);
        ++emitted_;
        ++artSeen_;
    }
}

void PlaneWriter::finish() {
    if (artSeen_ != art_.h)
        throw std::runtime_error("PlaneWriter: artwork row count mismatch");
    emitPaperRows(planeH_ - emitted_);
}

} // namespace grain::screen
