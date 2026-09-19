#include "core/source_document.h"

#include <algorithm>
#include <cctype>
#include <stdexcept>

namespace grain {

std::shared_ptr<const SourceImage> decodeSourceImage(ImageReader& reader) {
    const ImageInfo& info = reader.info();
    // ~6 bytes/px RGB: 100MP ~= 600MB. Refuse beyond that for preview.
    if (info.width * info.height > 150LL * 1000 * 1000)
        throw std::runtime_error(
            "image exceeds 150MP; interactive preview is capped — "
            "use the graingen CLI for export-only workflows");

    auto img = std::make_shared<SourceImage>();
    img->info = info;
    img->pixels.resize(static_cast<size_t>(info.width) * info.height *
                       info.channels);
    const int band = 512;
    std::vector<float> rows(static_cast<size_t>(info.width) * band *
                            info.channels);
    size_t pos = 0;
    for (int64_t y = 0; y < info.height; y += band) {
        int n = static_cast<int>(std::min<int64_t>(band, info.height - y));
        reader.readRows(n, rows.data());
        size_t vals = static_cast<size_t>(n) * info.width * info.channels;
        for (size_t i = 0; i < vals; ++i)
            img->pixels[pos + i] = static_cast<uint16_t>(
                std::clamp(rows[i], 0.0f, 1.0f) * 65535.0f + 0.5f);
        pos += vals;
    }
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
                                          const ReaderFactory& open) {
    std::unique_ptr<ImageReader> reader = open ? open(path) : openReader(path);
    if (!reader) throw std::runtime_error("cannot open " + path);
    return decodeSourceImage(*reader);
}
} // namespace

bool SourceDocument::load(const std::string& path, std::string* error,
                          const ReaderFactory& open) {
    try {
        auto img = decode(path, open);
        std::lock_guard<std::mutex> lk(mu_);
        img_ = std::move(img);
        path_ = path;
        ++revision_;
        return true;
    } catch (const std::exception& e) {
        if (error) *error = e.what();
        return false;
    }
}

bool SourceDocument::redevelop(std::string* error, const ReaderFactory& open) {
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
        auto img = decode(path, open);
        if (img->info.width != before->info.width ||
            img->info.height != before->info.height ||
            img->info.channels != before->info.channels)
            throw std::runtime_error(
                "redevelopment changed the image geometry; keeping the "
                "current development");
        std::lock_guard<std::mutex> lk(mu_);
        img_ = std::move(img); // path_ is untouched: same document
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

std::shared_ptr<const SourceImage> SourceDocument::snapshot() const {
    std::lock_guard<std::mutex> lk(mu_);
    return img_;
}

} // namespace grain
