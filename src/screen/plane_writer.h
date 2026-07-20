// Adapter between the grain pipeline and the poster plane: receives the
// rendered artwork rows (interleaved encoded floats) as an ImageWriter,
// converts them to encoded gray, embeds them in full plane rows (paper
// white around the artwork), and hands each plane row to a sink — the
// screener, a gray-plane store, or both.
#pragma once
#include <cstdint>
#include <functional>

#include "io/image_io.h"
#include "tile/layout.h"

namespace grain::screen {

class PlaneWriter : public ImageWriter {
public:
    using RowSink = std::function<void(const float* row, int64_t count)>;

    // artRect is where the artwork lands inside the planeW x planeH plane;
    // incoming rows are artRect.w pixels of `channels` floats.
    PlaneWriter(int64_t planeW, int64_t planeH, const tile::Rect64& artRect,
                int channels, RowSink sink);

    void writeRows(int count, const float* src) override;
    void finish() override; // emits the bottom paper padding

private:
    void emitPaperRows(int64_t count);

    int64_t planeW_, planeH_;
    tile::Rect64 art_;
    int ch_;
    RowSink sink_;
    int64_t emitted_ = 0;   // plane rows emitted so far
    int64_t artSeen_ = 0;   // artwork rows received
    std::vector<float> rowBuf_;
};

} // namespace grain::screen
