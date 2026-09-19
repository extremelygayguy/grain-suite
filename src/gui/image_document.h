// The loaded image for interactive preview.
//
// Pixels are stored as encoded 16-bit values (compact); preview crops are
// converted to float on demand. File export always re-streams from disk
// through the out-of-core pipeline, so this buffer only bounds the size of
// images that can be *previewed* comfortably, not exported.
//
// The decoded pixels live in an immutable snapshot (core/source_document.h),
// so render threads can read them while redevelop() swaps in a new decode of
// the same file: the document keeps its identity (this object and its path)
// and only the pixel data behind it changes.
#pragma once
#include <QString>
#include <cstdint>
#include <memory>

#include "core/source_document.h"
#include "io/image_io.h"

namespace grain {

class ImageDocument {
public:
    bool load(const QString& path, QString* error);

    // Re-decodes the SAME file in place (e.g. after a RAW development option
    // changed). All-or-nothing: on failure the previous pixels are untouched.
    bool redevelop(QString* error);

    bool isLoaded() const { return src_.loaded(); }
    // By value: a consistent copy of the current snapshot's info, so a
    // concurrent redevelop can never leave a caller with a dangling reference.
    ImageInfo info() const;
    // Set once by load() on a document that is not yet shared; redevelop()
    // never changes it.
    QString path() const { return path_; }
    uint64_t revision() const { return src_.revision(); }

    // Samples a crop at integer decimation `step` into interleaved encoded
    // floats [0,1] (channels() values per pixel). x0/y0 are full-resolution
    // coordinates; w/h are output dimensions. Out-of-range pixels clamp.
    void crop(int64_t x0, int64_t y0, int w, int h, int step,
              float* dst) const;

    // The current immutable pixel snapshot (null if nothing is loaded), for
    // histogram computation.
    std::shared_ptr<const SourceImage> snapshot() const { return src_.snapshot(); }

private:
    SourceDocument src_;
    QString path_;
};

} // namespace grain
