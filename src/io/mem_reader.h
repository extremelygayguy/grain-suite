// In-memory ImageReader over a 16-bit buffer — used by Tile Studio to
// cache decoded camera RAW sources so re-rendering the preflight doesn't
// repeat a multi-second LibRaw decode.
#pragma once
#include <memory>
#include <stdexcept>
#include <vector>

#include "io/image_io.h"

namespace grain {

class MemReader : public ImageReader {
public:
    // data holds info.height rows of info.width * info.channels uint16
    // samples (encoded [0,1] scaled by 65535).
    MemReader(std::shared_ptr<const std::vector<uint16_t>> data,
              const ImageInfo& info)
        : data_(std::move(data)), info_(info) {
        if (!data_ ||
            data_->size() != static_cast<size_t>(info_.width) * info_.height *
                                 info_.channels)
            throw std::runtime_error("MemReader: buffer/info mismatch");
    }

    const ImageInfo& info() const override { return info_; }

    void readRows(int count, float* dst) override {
        const size_t rowN =
            static_cast<size_t>(info_.width) * info_.channels;
        if (y_ + count > info_.height)
            throw std::runtime_error("MemReader: read past end");
        const uint16_t* src = data_->data() + static_cast<size_t>(y_) * rowN;
        constexpr float kInv = 1.0f / 65535.0f;
        for (size_t i = 0; i < rowN * static_cast<size_t>(count); ++i)
            dst[i] = static_cast<float>(src[i]) * kInv;
        y_ += count;
    }

private:
    std::shared_ptr<const std::vector<uint16_t>> data_;
    ImageInfo info_;
    int64_t y_ = 0;
};

} // namespace grain
