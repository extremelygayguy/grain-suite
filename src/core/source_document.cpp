#include "core/source_document.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <stdexcept>

#include "core/working_pixels.h"

namespace grain {

namespace {
// Process-unique snapshot identities: distinct for every published decode,
// stable for the snapshot's lifetime.
uint64_t nextSnapshotId() {
    static std::atomic<uint64_t> next{1};
    return next.fetch_add(1, std::memory_order_relaxed);
}

uint64_t nextDocumentId() {
    static std::atomic<uint64_t> next{1};
    return next.fetch_add(1, std::memory_order_relaxed);
}
} // namespace

SourceDocument::SourceDocument() : documentId_(nextDocumentId()) {}

std::shared_ptr<const SourceImage>
decodeSourceImage(ImageReader& reader, const StoreBackendFactory& backend) {
    return decodeSourceImage(reader, ReaderOptions{}, backend);
}

std::shared_ptr<const SourceImage>
decodeSourceImage(ImageReader& reader, const ReaderOptions& options,
                  const StoreBackendFactory& backend,
                  const DecodeProgress& progress) {
    const ImageInfo& info = reader.info();
    if (info.width <= 0 || info.height <= 0 || info.channels <= 0)
        throw std::runtime_error("cannot decode an image with non-positive dimensions");
    // ~6 bytes/px RGB: 100MP ~= 600MB. Refuse beyond that for preview.
    // Compared in double (exact for these magnitudes): no allocation and
    // no width*height overflow can precede the refusal.
    if (static_cast<double>(info.width) * static_cast<double>(info.height) >
        150.0 * 1000.0 * 1000.0)
        throw std::runtime_error(
            "image exceeds 150MP; interactive preview is capped — "
            "use the graingen CLI for export-only workflows");

    auto store = std::make_unique<RasterStore>(
        info.width, info.height, info.channels, SampleFormat::UNorm16,
        backend ? backend() : std::make_unique<TempFileBackend>(),
        /*pageRows=*/64, /*cacheBudgetBytes=*/32ull << 20);
    const int band = 512;
    std::vector<float> rows(static_cast<size_t>(info.width) * band *
                            info.channels);
    std::vector<uint16_t> encoded(static_cast<size_t>(info.width) * band *
                                  info.channels);
    for (int64_t y = 0; y < info.height; y += band) {
        int n = static_cast<int>(std::min<int64_t>(band, info.height - y));
        reader.readRows(n, rows.data());
        // Native UNORM16 with round-half-up: exact for 16-bit sources and
        // exactly value*257 for 8-bit sources (both within 0.002 of an
        // integer, far from the rounding boundary).  Keep this on the
        // shared float implementation: std::llround promoted every sample
        // to double and made large RAW snapshots take several minutes.
        size_t vals = static_cast<size_t>(n) * info.width * info.channels;
        quantizeWorkingRow(rows.data(), encoded.data(), vals);
        store->writeRows(n, encoded.data());
        if (progress && !progress(y + n, info.height))
            throw std::runtime_error("image load cancelled");
    }
    auto img = std::make_shared<SourceImage>();
    img->info = info;
    img->store = std::move(store);
    img->snapshotId = nextSnapshotId();
    img->readerOptions = options;
    return img;
}

bool isRedevelopablePath(const std::string& path) {
    const size_t dot = path.rfind('.');
    if (dot == std::string::npos) return false;
    std::string ext = path.substr(dot + 1);
    for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return isRawExtension(ext);
}

namespace {
std::shared_ptr<const SourceImage> decode(const std::string& path,
                                          const ReaderOptions& options,
                                          const ReaderFactory& open,
                                          const StoreBackendFactory& backend,
                                          const DecodeProgress& progress) {
    std::unique_ptr<ImageReader> reader =
        open ? open(path, options) : openReader(path, options);
    if (!reader) throw std::runtime_error("cannot open " + path);
    return decodeSourceImage(*reader, options, backend, progress);
}

// Sequential float reader over one immutable snapshot store.
class SnapshotReader final : public ImageReader {
public:
    explicit SnapshotReader(std::shared_ptr<const SourceImage> snap)
        : snap_(std::move(snap)) {
        if (!snap_ || !snap_->store)
            throw std::runtime_error("SnapshotReader: no snapshot");
    }
    const ImageInfo& info() const override { return snap_->info; }
    void readRows(int count, float* dst) override {
        const int64_t W = snap_->info.width, H = snap_->info.height;
        const int C = snap_->info.channels;
        if (count < 0 || y_ + count > H)
            throw std::runtime_error("SnapshotReader: read past end");
        if (count == 0) return;
        tmp_.resize(static_cast<size_t>(count) * W * C);
        snap_->store->readRect(Rect64{0, y_, W, count}, EdgePolicy::Clamp,
                               tmp_.data());
        const size_t n = static_cast<size_t>(count) * W * C;
        for (size_t i = 0; i < n; ++i)
            dst[i] = tmp_[i] * (1.0f / 65535.0f);
        y_ += count;
    }

private:
    std::shared_ptr<const SourceImage> snap_;
    int64_t y_ = 0;
    std::vector<uint16_t> tmp_;
};
} // namespace

std::unique_ptr<ImageReader>
openSnapshotReader(std::shared_ptr<const SourceImage> snap) {
    return std::make_unique<SnapshotReader>(std::move(snap));
}

bool SourceDocument::load(const std::string& path, std::string* error,
                          const ReaderFactory& open,
                          const StoreBackendFactory& backend) {
    ReaderOptions options;
    options.raw = rawDevelopOptions(); // legacy adapter: capture once
    return load(path, error, options, open, backend, {});
}

bool SourceDocument::load(const std::string& path, std::string* error,
                          const ReaderOptions& options,
                          const ReaderFactory& open,
                          const StoreBackendFactory& backend,
                          const DecodeProgress& progress) {
    try {
        auto img = decode(path, options, open, backend, progress);
        std::lock_guard<std::mutex> lk(mu_);
        img_ = std::move(img);
        path_ = path;
        options_ = options;
        ++revision_;
        return true;
    } catch (const std::exception& e) {
        if (error) *error = e.what();
        return false;
    }
}

bool SourceDocument::redevelop(std::string* error, const ReaderFactory& open,
                               const StoreBackendFactory& backend) {
    ReaderOptions options;
    {
        std::lock_guard<std::mutex> lk(mu_);
        options = options_;
    }
    return redevelop(error, options, open, backend);
}

bool SourceDocument::redevelop(std::string* error,
                               const ReaderOptions& options,
                               const ReaderFactory& open,
                               const StoreBackendFactory& backend) {
    std::string path;
    std::shared_ptr<const SourceImage> before;
    {
        std::lock_guard<std::mutex> lk(mu_);
        path = path_;
        before = img_;
    }
    if (!before) {
        if (error) *error = "no document is loaded";
        return false;
    }
    try {
        auto img = decode(path, options, open, backend, {});
        if (img->info.width != before->info.width ||
            img->info.height != before->info.height ||
            img->info.channels != before->info.channels)
            throw std::runtime_error(
                "redevelopment changed the image geometry; keeping the "
                "current development");
        std::lock_guard<std::mutex> lk(mu_);
        img_ = std::move(img); // path_ is untouched: same document
        options_ = options;
        ++revision_;
        return true;
    } catch (const std::exception& e) {
        if (error) *error = e.what();
        return false;
    }
}

bool SourceDocument::loaded() const {
    std::lock_guard<std::mutex> lk(mu_);
    return img_ != nullptr;
}

std::string SourceDocument::path() const {
    std::lock_guard<std::mutex> lk(mu_);
    return path_;
}

uint64_t SourceDocument::revision() const {
    std::lock_guard<std::mutex> lk(mu_);
    return revision_;
}

ReaderOptions SourceDocument::readerOptions() const {
    std::lock_guard<std::mutex> lk(mu_);
    return options_;
}

std::shared_ptr<const SourceImage> SourceDocument::snapshot() const {
    std::lock_guard<std::mutex> lk(mu_);
    return img_;
}

} // namespace grain
