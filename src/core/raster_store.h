// Bounded, disk-backed raster storage for out-of-core rendering.
//
// This replaces the pattern of resizing a std::vector<uint16_t> to the full
// width*height*channels of an intermediate render pass or a decoded source
// image. executeRenderPlan (core/pipeline.h) keeps its pass checkpoints
// (UNorm16) and, when a later pass needs it, the post-base source (Float32)
// here. A RasterStore's shape
// and sample layout are fixed at construction; rows are written once,
// sequentially, and then read back through arbitrary, edge-clamped
// rectangles paged through a bounded LRU cache. Nothing here ever holds a
// buffer proportional to width*height: only page-sized buffers plus O(1)
// metadata, backed by a small owned scratch file (or, in tests, a fake
// in-memory backend that never allocates proportional to the declared
// shape either).
//
// ImageDocument's full-frame decode is not on it yet.
#pragma once
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace grain {

enum class SampleFormat { UNorm16, Float32 };

// Bytes per sample for a given format (2 for UNorm16, 4 for Float32).
int sampleBytes(SampleFormat fmt);

// Only edge-repeat clamping is implemented; the enum exists so a future
// policy (e.g. periodic wrap, for D04's tiling question) has somewhere to
// go without changing readRect's signature.
enum class EdgePolicy { Clamp };

// A rectangle in store pixel coordinates. x/y may be negative and
// x+width/y+height may exceed the store's dimensions: readRect treats
// anything outside [0,width) x [0,height) as halo padding, clamped per
// EdgePolicy.
struct Rect64 {
    int64_t x = 0, y = 0;
    int64_t width = 0, height = 0;
};

// Abstracts the byte-addressable, sparse "file" a RasterStore pages to.
// resize() only declares the logical extent; implementations must not
// eagerly allocate/write newSizeBytes. writeAt/readAt must throw rather
// than return a short count — there is no partial-success return value.
class RasterStoreBackend {
public:
    virtual ~RasterStoreBackend() = default;
    virtual void resize(uint64_t newSizeBytes) = 0;
    virtual uint64_t size() const = 0;
    virtual void writeAt(uint64_t offset, const void* data, uint64_t bytes) = 0;
    virtual void readAt(uint64_t offset, void* data, uint64_t bytes) const = 0;
};

// Production backend: one uniquely-named scratch file per instance,
// unlinked on destruction (RAII; never a shared fixed filename). POSIX
// builds map that file so large sequential writes can enter the page cache
// without blocking the application on stdio flushes; Windows retains bounded
// seek+read/write access. Shape and offsets are checked on both paths.
class TempFileBackend final : public RasterStoreBackend {
public:
    // dir: directory to create the scratch file in; empty means the
    // platform temp directory.
    explicit TempFileBackend(const std::string& dir = "");
    ~TempFileBackend() override;
    TempFileBackend(const TempFileBackend&) = delete;
    TempFileBackend& operator=(const TempFileBackend&) = delete;

    void resize(uint64_t newSizeBytes) override;
    uint64_t size() const override { return sizeBytes_; }
    void writeAt(uint64_t offset, const void* data, uint64_t bytes) override;
    void readAt(uint64_t offset, void* data, uint64_t bytes) const override;

    const std::string& path() const { return path_; }

private:
    std::string path_;
#ifdef _WIN32
    mutable std::fstream file_;
#else
    int fd_ = -1;
    uint8_t* mapping_ = nullptr;
#endif
    uint64_t sizeBytes_ = 0;
};

// Test-only backend: a sparse map of fixed-size chunks keyed by chunk
// index, so a store declaring an arbitrarily large shape and only
// touching a handful of pages never allocates anything close to
// width*height*channels bytes, and never touches a real file. Bytes that
// were never written read back as zero, matching a freshly-sized sparse
// file. Not used by production code.
class FakeMemoryBackend final : public RasterStoreBackend {
public:
    static constexpr uint64_t kChunkBytes = 1ull << 16; // 64 KiB

    void resize(uint64_t newSizeBytes) override { sizeBytes_ = newSizeBytes; }
    uint64_t size() const override { return sizeBytes_; }
    void writeAt(uint64_t offset, const void* data, uint64_t bytes) override;
    void readAt(uint64_t offset, void* data, uint64_t bytes) const override;

    // Number of 64 KiB chunks actually materialized — the thing a test
    // asserts stays small even when size() reports a huge logical extent.
    size_t residentChunkCount() const { return chunks_.size(); }

private:
    mutable std::unordered_map<uint64_t, std::vector<uint8_t>> chunks_;
    uint64_t sizeBytes_ = 0;
};

// Fixed-shape, paged raster of one sample format and channel count.
// Write-once (writeRows, sequential, top-to-bottom), then read-random
// (readRect, arbitrary rectangles including halo padding beyond any edge).
class RasterStore {
public:
    // pageRows: rows per cache page. cacheBudgetBytes: soft resident-byte
    // cap enforced by LRU eviction; at least one page stays resident even
    // if the budget is smaller than one page (see residentCacheBytes()).
    RasterStore(int64_t width, int64_t height, int channels, SampleFormat format,
               std::unique_ptr<RasterStoreBackend> backend, int pageRows = 64,
               uint64_t cacheBudgetBytes = 64ull << 20);

    int64_t width() const { return width_; }
    int64_t height() const { return height_; }
    int channels() const { return channels_; }
    SampleFormat format() const { return format_; }

    // Appends `count` full rows of already-encoded samples (uint16_t for
    // UNorm16, float for Float32), tightly packed, channels() samples per
    // pixel. Throws if this would write past the declared height. Must not
    // be interleaved with readRect() calls (write-once, then read-random;
    // readRect throws if the store isn't fully written yet).
    void writeRows(int count, const void* src);

    // Reads rect into dst (row-major, tightly packed, channels() samples
    // per pixel, store's native sample type). Source pixels outside
    // [0,width) x [0,height) are edge-clamped per policy. Pages through the
    // bounded LRU cache; never allocates a buffer proportional to
    // width()*height().
    //
    // Thread-safe for concurrent readers (snapshot pixels are read from
    // preview, export and histogram threads at once): the page cache and
    // all backend I/O serialise behind one mutex. writeRows stays
    // single-threaded sequential (decode phase, before publication).
    void readRect(const Rect64& rect, EdgePolicy policy, void* dst) const;

    // Resource accounting, available without triggering any page load.
    uint64_t predictedScratchBytes() const { return scratchBytes_; }
    uint64_t cacheBudgetBytes() const { return cacheBudgetBytes_; }
    uint64_t residentCacheBytes() const { return residentBytes_; }

private:
    struct Page {
        std::vector<uint8_t> bytes;
        std::list<int64_t>::iterator lruIt;
    };

    int64_t rowsInPage(int64_t pageIndex) const;
    const uint8_t* fetchPage(int64_t pageIndex) const;
    void evictIfOverBudget() const;

    int64_t width_ = 0, height_ = 0;
    int channels_ = 0;
    SampleFormat format_ = SampleFormat::UNorm16;
    std::unique_ptr<RasterStoreBackend> backend_;
    int pageRows_ = 64;
    uint64_t cacheBudgetBytes_ = 0;
    uint64_t rowBytes_ = 0;
    uint64_t scratchBytes_ = 0;
    int64_t writeCursorRows_ = 0;

    mutable std::list<int64_t> lru_; // most-recently-used at the front
    mutable std::unordered_map<int64_t, Page> cache_;
    mutable uint64_t residentBytes_ = 0;
    mutable std::mutex mu_; // serialises cache/backend access for readers
};

} // namespace grain
