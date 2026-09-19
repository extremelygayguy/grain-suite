#include "gui/image_document.h"

#include <algorithm>

namespace grain {

bool ImageDocument::load(const QString& path, QString* error) {
    ReaderOptions options;
    options.raw = rawDevelopOptions();
    return load(path, options, error);
}

bool ImageDocument::load(const QString& path, const ReaderOptions& options,
                         QString* error, const DecodeProgress& progress) {
    std::string err;
    if (src_.load(path.toStdString(), &err, options, {}, {}, progress)) {
        path_ = path;
        return true;
    }
    if (error) *error = QString::fromUtf8(err.c_str());
    return false;
}

bool ImageDocument::redevelop(QString* error) {
    return redevelop(src_.readerOptions(), error);
}

bool ImageDocument::redevelop(const ReaderOptions& options, QString* error) {
    std::string err;
    if (src_.redevelop(&err, options)) return true;
    if (error) *error = QString::fromUtf8(err.c_str());
    return false;
}

ImageInfo ImageDocument::info() const {
    auto snap = src_.snapshot();
    return snap ? snap->info : ImageInfo{};
}

void ImageDocument::crop(int64_t x0, int64_t y0, int w, int h, int step,
                         float* dst) const {
    // One snapshot for the whole crop: geometry and pixels always agree,
    // whatever a concurrent redevelop publishes meanwhile. Rows stream
    // through the store's bounded page cache; only one source span plus
    // the caller's buffer are resident.
    auto snap = src_.snapshot();
    if (!snap || !snap->store) return;
    const ImageInfo& info = snap->info;
    const int ch = info.channels;
    const int64_t spanW = static_cast<int64_t>(w) * step;
    std::vector<uint16_t> row(static_cast<size_t>(spanW) * ch);
    for (int y = 0; y < h; ++y) {
        int64_t sy = std::clamp<int64_t>(y0 + static_cast<int64_t>(y) * step,
                                         0, info.height - 1);
        snap->store->readRect(Rect64{x0, sy, spanW, 1}, EdgePolicy::Clamp,
                              row.data());
        float* drow = dst + static_cast<size_t>(y) * w * ch;
        for (int x = 0; x < w; ++x) {
            const uint16_t* sp = row.data() + static_cast<size_t>(x) * step * ch;
            float* dp = drow + static_cast<size_t>(x) * ch;
            for (int c = 0; c < ch; ++c)
                dp[c] = sp[c] * (1.0f / 65535.0f);
        }
    }
}

} // namespace grain
