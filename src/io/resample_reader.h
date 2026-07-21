// Streaming Lanczos-3 resampler as an ImageReader adapter.
//
// Wraps a source reader and produces rows at a new resolution on the fly,
// keeping only the window of source rows the vertical kernel needs —
// out-of-core like everything else in the pipeline. Sample positions are
// computed in the GLOBAL output frame in double precision (the ink-stipple
// lesson: never slice-local floats), so output is a pure function of
// (source content, output coords) and deterministic across runs.
//
// Used by TileRIP to upsample the source to poster resolution *before* the
// grain stack runs, so grain frequency is defined at print scale. Handles
// downscale too (kernel support widens by the scale factor).
#pragma once
#include <cstdint>
#include <deque>
#include <memory>
#include <vector>

#include "io/image_io.h"

namespace grain {

class ResampleReader : public ImageReader {
public:
    // Takes ownership of `src`. Output is outW x outH, same channels.
    // Rows within one readRows() batch are resampled in parallel
    // (threads: 0 = all cores).
    ResampleReader(std::unique_ptr<ImageReader> src, int64_t outW,
                   int64_t outH, int threads = 0);

    const ImageInfo& info() const override { return info_; }
    void readRows(int count, float* dst) override;

private:
    struct Contrib {
        int64_t start = 0; // first source index (clamped at use time)
        std::vector<float> weights;
    };
    void buildXContribs();
    Contrib yContrib(int64_t y) const;
    void combineRow(int64_t y, float* dst) const;
    void ensureSourceRows(int64_t upTo);

    std::unique_ptr<ImageReader> src_;
    ImageInfo info_;
    int64_t srcW_ = 0, srcH_ = 0;
    int ch_ = 0;
    double ratioX_ = 1.0, ratioY_ = 1.0;   // src px per out px
    double scaleX_ = 1.0, scaleY_ = 1.0;   // kernel widening, >= 1
    double supportX_ = 3.0, supportY_ = 3.0;
    std::vector<Contrib> xContribs_;       // one per output column

    // Ring of horizontally-resampled source rows (outW * ch floats each).
    std::deque<std::vector<float>> rows_;
    int64_t rowsBase_ = 0;   // source index of rows_.front()
    int64_t srcNext_ = 0;    // next source row to read
    int64_t outNext_ = 0;    // next output row to produce
    int threads_ = 0;
    std::vector<float> srcBatchBuf_;
};

} // namespace grain
