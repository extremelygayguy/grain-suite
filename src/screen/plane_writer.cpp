#include "screen/plane_writer.h"

#include <algorithm>
#include <stdexcept>

#include "core/parallel.h"
#include "screen/tone.h"

namespace grain::screen {

PlaneWriter::PlaneWriter(int64_t planeW, int64_t planeH,
                         const tile::Rect64& artRect,
                         std::vector<uint8_t> toneLut, RowSink sink,
                         int threads)
    : planeW_(planeW), planeH_(planeH), art_(artRect),
      toneLut_(std::move(toneLut)), sink_(std::move(sink)),
      threads_(threads) {
    if (toneLut_.empty()) toneLut_ = buildToneLut(ToneParams{});
    if (toneLut_.size() != 65536)
        throw std::runtime_error("PlaneWriter: tone LUT must have 2^16 entries");
}

void PlaneWriter::emitPaperRows(int64_t count) {
    if (count <= 0) return;
    constexpr int64_t kBatch = 256;
    while (count > 0) {
        const int64_t n = std::min(kBatch, count);
        batchBuf_.assign(static_cast<size_t>(n) * planeW_, 255);
        sink_(batchBuf_.data(), n);
        emitted_ += n;
        count -= n;
    }
}

void PlaneWriter::writeRows(int count, const float* src) {
    if (artSeen_ == 0 && count > 0) emitPaperRows(art_.y);
    batchBuf_.assign(static_cast<size_t>(count) * planeW_, 255); // paper
    const uint8_t* lut = toneLut_.data();
    parallelFor(count, threads_, [this, src, lut](int64_t b, int64_t e) {
        for (int64_t r = b; r < e; ++r) {
            const float* px = src + static_cast<size_t>(r) * art_.w;
            uint8_t* dst =
                batchBuf_.data() + static_cast<size_t>(r) * planeW_ + art_.x;
            for (int64_t x = 0; x < art_.w; ++x) {
                const float v =
                    px[x] < 0.0f ? 0.0f : (px[x] > 1.0f ? 1.0f : px[x]);
                dst[x] = lut[static_cast<int>(v * 65535.0f + 0.5f)];
            }
        }
    });
    sink_(batchBuf_.data(), count);
    emitted_ += count;
    artSeen_ += count;
}

void PlaneWriter::finish() {
    if (artSeen_ != art_.h)
        throw std::runtime_error("PlaneWriter: artwork row count mismatch");
    emitPaperRows(planeH_ - emitted_);
}

} // namespace grain::screen
