// The decoded source image behind a Grain Studio document, Qt-free.
//
// A document's identity is its file (path) and the SourceDocument object that
// represents it. Its decoded pixels are an IMMUTABLE snapshot: render threads
// take a snapshot and read it without locking, and redevelopment publishes a
// new snapshot atomically instead of mutating the old one, so a redevelop can
// never tear a render that is still in flight.
//
// Snapshots are RasterStore-backed (Task 19): native UNORM16 pages behind a
// bounded LRU cache, never a full-frame RAM buffer. Every consumer —
// preview crops, histograms, exact renders and exports — addresses the same
// snapshot object; export never reopens the original path.
//
// redevelop() re-decodes the SAME path (for a camera RAW after a development
// option such as highlight recovery changed). It is all-or-nothing: on any
// failure the previous snapshot, path and revision are left exactly as they
// were.
#pragma once
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "core/raster_store.h"
#include "io/image_io.h"

namespace grain {

struct SourceImage {
    ImageInfo info;
    // Native UNORM16 backing, interleaved, immutable once published.
    std::shared_ptr<const RasterStore> store;
    // Process-unique identity of this published decode. Distinct for every
    // decode (load or redevelop), stable for the snapshot's lifetime:
    // cache keys change if and only if the source snapshot changes.
    uint64_t snapshotId = 0;
    // Native UNORM16 samples at the histogram's stable flattened stride.
    // Collected during decode so histograms never scan the full store again.
    std::vector<uint16_t> histogramSamples;
    // Immutable decoder options effective for this published decode.
    ReaderOptions readerOptions;
};

// Opens a reader for a path with the immutable options captured by the
// document. Empty means the real explicit openReader(path, options).
using ReaderFactory =
    std::function<std::unique_ptr<ImageReader>(const std::string& path,
                                               const ReaderOptions& options)>;

// Scratch-file factory for the snapshot backing store. Empty means a
// TempFileBackend in the system temp directory; tests inject
// FakeMemoryBackend.
using StoreBackendFactory =
    std::function<std::unique_ptr<RasterStoreBackend>()>;

// Return false to cancel decoding after the current bounded band.
using DecodeProgress = std::function<bool(int64_t doneRows, int64_t totalRows)>;

// Decodes every row of `reader` into the snapshot store (8-bit sources
// promote exactly as value*257). Throws std::runtime_error (e.g. for an
// image over the 1 GP preview cap, before allocating) or whatever the
// reader throws. Allocates only band-sized buffers plus the paged store.
std::shared_ptr<const SourceImage>
decodeSourceImage(ImageReader& reader,
                  const StoreBackendFactory& backend = {});
std::shared_ptr<const SourceImage>
decodeSourceImage(ImageReader& reader, const ReaderOptions& options,
                  const StoreBackendFactory& backend = {},
                  const DecodeProgress& progress = {});

// Encoded working-sRGB histogram samples collected during source decode.
std::vector<float> sourceHistogramProxy(const SourceImage& snapshot);

// Sequential reader over one immutable snapshot: rows flow through the
// store's paged cache as float [0,1]. Holds the snapshot, so a concurrent
// redevelop cannot tear the render. Never touches the original path —
// this is what exports (and only exports of the same snapshot) read.
std::unique_ptr<ImageReader>
openSnapshotReader(std::shared_ptr<const SourceImage> snap);

// True only for camera-RAW paths: the only documents that have development
// options to change. Every other image is never redeveloped.
bool isRedevelopablePath(const std::string& path);

class SourceDocument {
public:
    SourceDocument();
    // Decodes `path` and, only on success, publishes it (a fresh document
    // open). On failure returns false with `error` set and leaves any
    // previously loaded image untouched.
    bool load(const std::string& path, std::string* error,
              const ReaderFactory& open = {},
              const StoreBackendFactory& backend = {});
    bool load(const std::string& path, std::string* error,
              const ReaderOptions& options, const ReaderFactory& open = {},
              const StoreBackendFactory& backend = {},
              const DecodeProgress& progress = {});

    // Re-decodes the currently loaded path in place. Identity (this object and
    // its path) is preserved and the revision advances; the new decode must
    // have the same geometry. On any failure nothing changes.
    bool redevelop(std::string* error, const ReaderFactory& open = {},
                   const StoreBackendFactory& backend = {});
    bool redevelop(std::string* error, const ReaderOptions& options,
                   const ReaderFactory& open = {},
                   const StoreBackendFactory& backend = {});

    bool loaded() const;
    std::string path() const;
    // 0 until loaded; +1 for every published decode (load or redevelop).
    uint64_t revision() const;
    uint64_t documentId() const { return documentId_; }
    ReaderOptions readerOptions() const;
    // The current immutable snapshot (null if nothing is loaded). Safe to
    // hold and read from any thread across a later redevelop.
    std::shared_ptr<const SourceImage> snapshot() const;

private:
    mutable std::mutex mu_;
    std::shared_ptr<const SourceImage> img_;
    std::string path_;
    ReaderOptions options_;
    uint64_t revision_ = 0;
    const uint64_t documentId_;
};

} // namespace grain
