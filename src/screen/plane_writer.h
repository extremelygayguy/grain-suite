// Poster-plane assembly in the gray working space: receives the
// resampled artwork rows (single-channel encoded working-gray floats,
// 16-bit-class precision) as an ImageWriter, applies the composed tone
// LUT (levels/curve adjusted in float, quantized to 8 bits exactly once),
// embeds them in full plane rows (paper white = 255 around the artwork),
// and hands whole 8-bit batches to a sink — the screener or the
// continuous-tone plane store.
#pragma once
#include <cstdint>
#include <functional>
#include <vector>

#include "io/image_io.h"
#include "tile/layout.h"

namespace grain::screen {

class PlaneWriter : public ImageWriter {
public:
    using RowSink = std::function<void(const uint8_t* rows, int64_t count)>;

    // artRect is where the artwork lands inside the planeW x planeH plane;
    // incoming rows are artRect.w single-channel floats. toneLut is the
    // 65536-entry 16->8 mapping from buildToneLut(); batches convert in
    // parallel (threads: 0 = all cores).
    PlaneWriter(int64_t planeW, int64_t planeH, const tile::Rect64& artRect,
                std::vector<uint8_t> toneLut, RowSink sink, int threads = 0);

    void writeRows(int count, const float* src) override;
    void finish() override; // emits the bottom paper padding

private:
    void emitPaperRows(int64_t count);

    int64_t planeW_, planeH_;
    tile::Rect64 art_;
    std::vector<uint8_t> toneLut_;
    RowSink sink_;
    int threads_ = 0;
    int64_t emitted_ = 0;   // plane rows emitted so far
    int64_t artSeen_ = 0;   // artwork rows received
    std::vector<uint8_t> batchBuf_;
};

} // namespace grain::screen
