// The decoded source image behind a Grain Studio document, Qt-free.
//
// A document's identity is its file (path) and the SourceDocument object that
// represents it. Its decoded pixels are an IMMUTABLE snapshot: render threads
// take a snapshot and read it without locking, and redevelopment publishes a
// new snapshot atomically instead of mutating the old one, so a redevelop can
// never tear a render that is still in flight.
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

#include "io/image_io.h"

namespace grain {

struct SourceImage {
    ImageInfo info;
    std::vector<uint16_t> pixels; // encoded 16-bit values, interleaved
};

// Opens a reader for a path. Empty means the real openReader(); tests inject
// a mock (e.g. a RAW reader whose output depends on RawDevelopOptions).
using ReaderFactory =
    std::function<std::unique_ptr<ImageReader>(const std::string& path)>;

// Reads every row of `reader` into 16-bit pixels. Throws std::runtime_error
// (e.g. for an image over the 150 MP preview cap, before allocating) or
// whatever the reader throws.
std::shared_ptr<const SourceImage> decodeSourceImage(ImageReader& reader);

// True only for camera-RAW paths: the only documents that have development
// options to change. Every other image is never redeveloped.
bool isRedevelopablePath(const std::string& path);

class SourceDocument {
public:
    // Decodes `path` and, only on success, publishes it (a fresh document
    // open). On failure returns false with `error` set and leaves any
    // previously loaded image untouched.
    bool load(const std::string& path, std::string* error,
              const ReaderFactory& open = {});

    // Re-decodes the currently loaded path in place. Identity (this object and
    // its path) is preserved and the revision advances; the new decode must
    // have the same geometry. On any failure nothing changes.
    bool redevelop(std::string* error, const ReaderFactory& open = {});

    bool loaded() const;
    std::string path() const;
    // 0 until loaded; +1 for every published decode (load or redevelop).
    uint64_t revision() const;
    // The current immutable snapshot (null if nothing is loaded). Safe to
    // hold and read from any thread across a later redevelop.
    std::shared_ptr<const SourceImage> snapshot() const;

private:
    mutable std::mutex mu_;
    std::shared_ptr<const SourceImage> img_;
    std::string path_;
    uint64_t revision_ = 0;
};

} // namespace grain
