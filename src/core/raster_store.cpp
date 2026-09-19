#include "core/raster_store.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <limits>
#include <sstream>
#include <stdexcept>

#ifndef _WIN32
#include <cerrno>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

namespace grain {

namespace {

// Local, self-contained checked arithmetic (Task 2's shared
// core/resource_limits.h does not exist in this worktree/branch; this store
// must not depend on infrastructure this fork hasn't built).
uint64_t checkedMul(uint64_t a, uint64_t b) {
    if (a != 0 && b > std::numeric_limits<uint64_t>::max() / a)
        throw std::overflow_error("RasterStore: size arithmetic overflow");
    return a * b;
}

uint64_t checkedAdd(uint64_t a, uint64_t b) {
    uint64_t r = a + b;
    if (r < a) throw std::overflow_error("RasterStore: size arithmetic overflow");
    return r;
}

std::filesystem::path uniqueTempPath(const std::string& dir) {
    namespace fs = std::filesystem;
    fs::path base = dir.empty() ? fs::temp_directory_path() : fs::path(dir);
    static std::atomic<uint64_t> counter{0};
    uint64_t stamp = static_cast<uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    std::ostringstream name;
    name << "grainstudio_raster_" << stamp << "_" << (++counter) << ".tmp";
    return base / name.str();
}

#ifdef _WIN32
std::streamoff toStreamOff(uint64_t v) {
    if (v > static_cast<uint64_t>(std::numeric_limits<std::streamoff>::max()))
        throw std::overflow_error("RasterStore: offset exceeds streamoff range");
    return static_cast<std::streamoff>(v);
}
#endif

} // namespace

int sampleBytes(SampleFormat fmt) {
    switch (fmt) {
        case SampleFormat::UNorm16: return 2;
        case SampleFormat::Float32: return 4;
    }
    throw std::invalid_argument("sampleBytes: unknown SampleFormat");
}

// ---- TempFileBackend --------------------------------------------------

TempFileBackend::TempFileBackend(const std::string& dir)
    : path_(uniqueTempPath(dir).string()) {
#ifdef _WIN32
    // Create the file first so it exists uniquely under this instance's
    // name before opening it for random read/write access.
    {
        std::ofstream create(path_, std::ios::binary | std::ios::trunc);
        if (!create)
            throw std::runtime_error("RasterStore: cannot create temp file " + path_);
    }
    file_.open(path_, std::ios::binary | std::ios::in | std::ios::out);
    if (!file_)
        throw std::runtime_error("RasterStore: cannot open temp file " + path_);
#else
    fd_ = ::open(path_.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd_ < 0)
        throw std::runtime_error("RasterStore: cannot create temp file " + path_ +
                                 ": " + std::strerror(errno));
#endif
}

TempFileBackend::~TempFileBackend() {
#ifdef _WIN32
    if (file_.is_open()) file_.close();
#else
    if (mapping_) ::munmap(mapping_, static_cast<size_t>(sizeBytes_));
    if (fd_ >= 0) ::close(fd_);
#endif
    std::error_code ec;
    std::filesystem::remove(path_, ec); // RAII cleanup; best-effort, non-fatal
}

void TempFileBackend::resize(uint64_t newSizeBytes) {
#ifdef _WIN32
    // std::filesystem::resize_file sets the logical file length (a sparse
    // hole on filesystems that support it) without writing newSizeBytes of
    // real data — this is not a substitute allocation of the whole file.
    file_.close();
    std::error_code ec;
    std::filesystem::resize_file(path_, newSizeBytes, ec);
    if (ec)
        throw std::runtime_error("RasterStore: cannot size temp file " + path_ +
                                  ": " + ec.message());
    file_.open(path_, std::ios::binary | std::ios::in | std::ios::out);
    if (!file_)
        throw std::runtime_error("RasterStore: cannot reopen temp file " + path_);
    sizeBytes_ = newSizeBytes;
#else
    if (mapping_) {
        ::munmap(mapping_, static_cast<size_t>(sizeBytes_));
        mapping_ = nullptr;
    }
    if (newSizeBytes > static_cast<uint64_t>(std::numeric_limits<off_t>::max()) ||
        newSizeBytes > static_cast<uint64_t>(std::numeric_limits<size_t>::max()))
        throw std::overflow_error("RasterStore: mapped size exceeds platform range");
    if (::ftruncate(fd_, static_cast<off_t>(newSizeBytes)) != 0)
        throw std::runtime_error("RasterStore: cannot size temp file " + path_ +
                                 ": " + std::strerror(errno));
    if (newSizeBytes != 0) {
        void* p = ::mmap(nullptr, static_cast<size_t>(newSizeBytes),
                         PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
        if (p == MAP_FAILED)
            throw std::runtime_error("RasterStore: cannot map temp file " + path_ +
                                     ": " + std::strerror(errno));
        mapping_ = static_cast<uint8_t*>(p);
    }
    sizeBytes_ = newSizeBytes;
#endif
}

void TempFileBackend::writeAt(uint64_t offset, const void* data, uint64_t bytes) {
    if (checkedAdd(offset, bytes) > sizeBytes_)
        throw std::out_of_range("RasterStore: writeAt beyond backend size");
#ifdef _WIN32
    file_.seekp(toStreamOff(offset));
    if (!file_)
        throw std::runtime_error("RasterStore: seek failed at offset " +
                                  std::to_string(offset));
    file_.write(static_cast<const char*>(data), static_cast<std::streamsize>(bytes));
    if (!file_)
        throw std::runtime_error("RasterStore: short write at offset " +
                                  std::to_string(offset) + " (" +
                                  std::to_string(bytes) + " bytes)");
    file_.flush();
#else
    if (bytes != 0)
        std::memcpy(mapping_ + static_cast<size_t>(offset), data,
                    static_cast<size_t>(bytes));
#endif
}

void TempFileBackend::readAt(uint64_t offset, void* data, uint64_t bytes) const {
    if (checkedAdd(offset, bytes) > sizeBytes_)
        throw std::out_of_range("RasterStore: readAt beyond backend size");
#ifdef _WIN32
    file_.seekg(toStreamOff(offset));
    if (!file_)
        throw std::runtime_error("RasterStore: seek failed at offset " +
                                  std::to_string(offset));
    file_.read(static_cast<char*>(data), static_cast<std::streamsize>(bytes));
    if (static_cast<uint64_t>(file_.gcount()) != bytes)
        throw std::runtime_error("RasterStore: short read at offset " +
                                  std::to_string(offset) + " (" +
                                  std::to_string(bytes) + " requested, got " +
                                  std::to_string(file_.gcount()) + ")");
#else
    if (bytes != 0)
        std::memcpy(data, mapping_ + static_cast<size_t>(offset),
                    static_cast<size_t>(bytes));
#endif
}

// ---- FakeMemoryBackend --------------------------------------------------

void FakeMemoryBackend::writeAt(uint64_t offset, const void* data, uint64_t bytes) {
    checkedAdd(offset, bytes); // throws on overflow; result unused otherwise
    const uint8_t* src = static_cast<const uint8_t*>(data);
    uint64_t done = 0;
    while (done < bytes) {
        uint64_t abs = offset + done;
        uint64_t chunkId = abs / kChunkBytes;
        uint64_t withinChunk = abs % kChunkBytes;
        uint64_t n = std::min(kChunkBytes - withinChunk, bytes - done);
        std::vector<uint8_t>& chunk = chunks_[chunkId];
        if (chunk.empty()) chunk.assign(static_cast<size_t>(kChunkBytes), 0);
        std::memcpy(chunk.data() + withinChunk, src + done, n);
        done += n;
    }
}

void FakeMemoryBackend::readAt(uint64_t offset, void* data, uint64_t bytes) const {
    checkedAdd(offset, bytes); // throws on overflow; result unused otherwise
    uint8_t* dst = static_cast<uint8_t*>(data);
    uint64_t done = 0;
    while (done < bytes) {
        uint64_t abs = offset + done;
        uint64_t chunkId = abs / kChunkBytes;
        uint64_t withinChunk = abs % kChunkBytes;
        uint64_t n = std::min(kChunkBytes - withinChunk, bytes - done);
        auto it = chunks_.find(chunkId);
        if (it == chunks_.end())
            std::memset(dst + done, 0, n); // never written: reads as zero
        else
            std::memcpy(dst + done, it->second.data() + withinChunk, n);
        done += n;
    }
}

// ---- RasterStore --------------------------------------------------------

RasterStore::RasterStore(int64_t width, int64_t height, int channels,
                         SampleFormat format,
                         std::unique_ptr<RasterStoreBackend> backend,
                         int pageRows, uint64_t cacheBudgetBytes)
    : width_(width), height_(height), channels_(channels), format_(format),
      backend_(std::move(backend)), pageRows_(pageRows),
      cacheBudgetBytes_(cacheBudgetBytes) {
    if (width_ <= 0 || height_ <= 0)
        throw std::invalid_argument("RasterStore: dimensions must be positive");
    if (channels_ != 1 && channels_ != 3 && channels_ != 4)
        throw std::invalid_argument("RasterStore: channels must be 1, 3, or 4");
    if (pageRows_ <= 0)
        throw std::invalid_argument("RasterStore: pageRows must be positive");
    if (!backend_)
        throw std::invalid_argument("RasterStore: backend must not be null");

    rowBytes_ = checkedMul(
        checkedMul(static_cast<uint64_t>(width_), static_cast<uint64_t>(channels_)),
        static_cast<uint64_t>(sampleBytes(format_)));
    scratchBytes_ = checkedMul(rowBytes_, static_cast<uint64_t>(height_));
    backend_->resize(scratchBytes_);
}

int64_t RasterStore::rowsInPage(int64_t pageIndex) const {
    int64_t start = pageIndex * pageRows_;
    return std::min<int64_t>(pageRows_, height_ - start);
}

void RasterStore::writeRows(int count, const void* src) {
    if (count < 0)
        throw std::invalid_argument("RasterStore::writeRows: negative count");
    if (writeCursorRows_ + count > height_)
        throw std::runtime_error(
            "RasterStore::writeRows: would exceed the declared height");
    uint64_t bytes = checkedMul(rowBytes_, static_cast<uint64_t>(count));
    uint64_t offset = checkedMul(rowBytes_, static_cast<uint64_t>(writeCursorRows_));
    backend_->writeAt(offset, src, bytes);
    writeCursorRows_ += count;
}

void RasterStore::evictIfOverBudget() const {
    // Always keep at least the page just inserted (lru_.front()) resident,
    // even if the configured budget is smaller than one page — that's the
    // "budget plus one in-flight page" allowance the store documents.
    while (residentBytes_ > cacheBudgetBytes_ && lru_.size() > 1) {
        int64_t victim = lru_.back();
        lru_.pop_back();
        auto it = cache_.find(victim);
        residentBytes_ -= it->second.bytes.size();
        cache_.erase(it);
    }
}

const uint8_t* RasterStore::fetchPage(int64_t pageIndex) const {
    auto it = cache_.find(pageIndex);
    if (it != cache_.end()) {
        lru_.erase(it->second.lruIt);
        lru_.push_front(pageIndex);
        it->second.lruIt = lru_.begin();
        return it->second.bytes.data();
    }

    int64_t rows = rowsInPage(pageIndex);
    uint64_t bytes = checkedMul(rowBytes_, static_cast<uint64_t>(rows));
    uint64_t rowStart = checkedMul(static_cast<uint64_t>(pageIndex),
                                    static_cast<uint64_t>(pageRows_));
    uint64_t offset = checkedMul(rowStart, rowBytes_);

    std::vector<uint8_t> buf(static_cast<size_t>(bytes));
    backend_->readAt(offset, buf.data(), bytes);

    lru_.push_front(pageIndex);
    Page page{std::move(buf), lru_.begin()};
    auto [insIt, inserted] = cache_.emplace(pageIndex, std::move(page));
    (void)inserted;
    residentBytes_ += bytes;
    const uint8_t* result = insIt->second.bytes.data();
    evictIfOverBudget();
    return result;
}

void RasterStore::readRect(const Rect64& rect, EdgePolicy policy, void* dstVoid) const {
    (void)policy; // only EdgePolicy::Clamp exists today
    std::lock_guard<std::mutex> lk(mu_);
    if (writeCursorRows_ != height_)
        throw std::runtime_error(
            "RasterStore::readRect: store is not fully written yet");
    if (rect.width <= 0 || rect.height <= 0) return;

    uint8_t* dst = static_cast<uint8_t*>(dstVoid);
    const uint64_t sampleSz = static_cast<uint64_t>(sampleBytes(format_));
    const uint64_t pixelBytes = checkedMul(static_cast<uint64_t>(channels_), sampleSz);
    const uint64_t dstRowBytes = checkedMul(static_cast<uint64_t>(rect.width), pixelBytes);

    for (int64_t dy = 0; dy < rect.height; ++dy) {
        int64_t srcY = std::clamp<int64_t>(rect.y + dy, 0, height_ - 1);
        int64_t pageIndex = srcY / pageRows_;
        int64_t rowInPage = srcY - pageIndex * pageRows_;
        const uint8_t* pageBuf = fetchPage(pageIndex);
        const uint8_t* srcRow = pageBuf + static_cast<size_t>(rowInPage) * rowBytes_;
        uint8_t* dstRow = dst + static_cast<size_t>(dy) * dstRowBytes;
        for (int64_t dx = 0; dx < rect.width; ++dx) {
            int64_t srcX = std::clamp<int64_t>(rect.x + dx, 0, width_ - 1);
            std::memcpy(dstRow + static_cast<size_t>(dx) * pixelBytes,
                        srcRow + static_cast<size_t>(srcX) * pixelBytes,
                        pixelBytes);
        }
    }
}

} // namespace grain
