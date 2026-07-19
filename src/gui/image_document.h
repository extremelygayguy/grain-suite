// In-memory copy of the loaded image for interactive preview.
//
// Pixels are stored as encoded 16-bit values (compact); preview crops are
// converted to float on demand. File export always re-streams from disk
// through the out-of-core pipeline, so this buffer only bounds the size of
// images that can be *previewed* comfortably, not exported.
#pragma once
#include <QString>
#include <cstdint>
#include <vector>

#include "io/image_io.h"

namespace grain {

class ImageDocument {
public:
    bool load(const QString& path, QString* error);

    bool isLoaded() const { return !pixels_.empty(); }
    const ImageInfo& info() const { return info_; }
    const QString& path() const { return path_; }

    // Samples a crop at integer decimation `step` into interleaved encoded
    // floats [0,1] (channels() values per pixel). x0/y0 are full-resolution
    // coordinates; w/h are output dimensions. Out-of-range pixels clamp.
    void crop(int64_t x0, int64_t y0, int w, int h, int step,
              float* dst) const;

    // Raw encoded 16-bit pixels (interleaved), for histogram computation.
    const std::vector<uint16_t>& pixels() const { return pixels_; }

private:
    ImageInfo info_;
    QString path_;
    std::vector<uint16_t> pixels_;
};

} // namespace grain
