// The loaded image for interactive preview.
//
// Pixels live in one immutable RasterStore-backed snapshot (native UNORM16,
// bounded paged cache — never a full-frame RAM buffer); preview crops are
// converted to float on demand. Exports read the same snapshot through a
// sequential reader, never by reopening the file, so preview and export
// always address identical source pixels.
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
    bool load(const QString& path, const ReaderOptions& options, QString* error,
              const DecodeProgress& progress = {});

    // Re-decodes the SAME file in place (e.g. after a RAW development option
    // changed). All-or-nothing: on failure the previous pixels are untouched.
    bool redevelop(QString* error);
    bool redevelop(const ReaderOptions& options, QString* error);

    bool isLoaded() const { return src_.loaded(); }
    // By value: a consistent copy of the current snapshot's info, so a
    // concurrent redevelop can never leave a caller with a dangling reference.
    ImageInfo info() const;
    // Set once by load() on a document that is not yet shared; redevelop()
    // never changes it.
    QString path() const { return path_; }
    uint64_t revision() const { return src_.revision(); }
    uint64_t documentId() const { return src_.documentId(); }
    ReaderOptions readerOptions() const { return src_.readerOptions(); }

    // Samples a crop at integer decimation `step` into interleaved encoded
    // floats [0,1] (channels() values per pixel). x0/y0 are full-resolution
    // coordinates; w/h are output dimensions. Out-of-range pixels clamp.
    // Reads one snapshot for the whole crop through its bounded page cache.
    void crop(int64_t x0, int64_t y0, int w, int h, int step,
              float* dst) const;

    // The current immutable pixel snapshot (null if nothing is loaded), for
    // histogram computation, exact preview and export. Its snapshotId is
    // the cache identity: it changes if and only if the source decode does.
    std::shared_ptr<const SourceImage> snapshot() const { return src_.snapshot(); }

private:
    SourceDocument src_;
    QString path_;
};

} // namespace grain
