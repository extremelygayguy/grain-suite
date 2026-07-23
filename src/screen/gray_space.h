// The RIP's working space: a purely grayscale environment, all the way
// down. Sources of any color space are converted ONCE, up front, into
// encoded gray with the chosen gray gamma (the Photoshop "Gray Gamma 2.2"
// convention) via Little CMS with a selectable rendering intent. From
// that point the pipeline is single-channel: float (16-bit-class
// precision) through resampling and tone adjustments, one quantize to
// 8-bit into the screener, 1 bit out to the printer.
//
// Source handling:
//   RGB with embedded ICC  -> ICC transform to the gray working profile
//   RGB untagged           -> assumed sRGB, then transformed
//   Gray with embedded ICC -> ICC transform (gray -> gray)
//   Gray untagged          -> taken to already BE working gray
#pragma once
#include <cstdint>
#include <memory>
#include <vector>

#include "io/image_io.h"

namespace grain::screen {

struct GraySpace {
    double gamma = 2.2;
    // Little CMS intent codes: 0 perceptual, 1 relative colorimetric,
    // 2 saturation, 3 absolute colorimetric. PARKED (not exposed in the
    // CLI or Tile Studio): measured as exact no-ops for matrix-profile
    // sources — sRGB/P3/camera profiles all fall back to colorimetric,
    // and black points are 0 on both sides, so BPC has nothing to do.
    // Kept for the day a LUT-profile source matters.
    int intent = 1;
    bool blackPointComp = true;
};

// Converts interleaved encoded source rows (1/3/4 channels) to encoded
// working-gray. Thread-safe after construction (NOCACHE transforms).
class GrayConverter {
public:
    GrayConverter(const std::vector<uint8_t>& srcIcc, int channels,
                  const GraySpace& gs);
    ~GrayConverter();
    GrayConverter(const GrayConverter&) = delete;
    GrayConverter& operator=(const GrayConverter&) = delete;

    // src: pixelCount interleaved source pixels; dst: pixelCount grays.
    // Safe to call concurrently on disjoint ranges.
    void toGray(const float* src, float* dst, int64_t pixelCount) const;

private:
    int ch_;
    void* xform_ = nullptr; // cmsHTRANSFORM; null = gray pass-through
};

// Streaming adapter: wraps a source reader, outputs 1-channel encoded
// working-gray rows. The conversion of each batch runs in parallel.
class GrayReader : public ImageReader {
public:
    GrayReader(std::unique_ptr<ImageReader> src, const GraySpace& gs,
               int threads = 0);
    const ImageInfo& info() const override { return info_; }
    void readRows(int count, float* dst) override;

private:
    std::unique_ptr<ImageReader> src_;
    GrayConverter conv_;
    ImageInfo info_;
    int srcCh_ = 0;
    int threads_ = 0;
    std::vector<float> buf_;
};

// Output-side greyscale export. grayProfileIcc: the ICC bytes of a Gray
// profile at `gamma` for embedding. makeGrayWriter: wraps a 1-channel
// `inner` writer (opened tagged with that gray profile) so that encoded
// RGB rows handed to it are converted to working-gray first.
std::vector<uint8_t> grayProfileIcc(double gamma);
std::unique_ptr<ImageWriter> makeGrayWriter(std::unique_ptr<ImageWriter> inner,
                                            int width,
                                            const std::vector<uint8_t>& srcIcc,
                                            int channels, const GraySpace& gs);

} // namespace grain::screen
