#include "gui/image_document.h"

#include <algorithm>

namespace grain {

bool ImageDocument::load(const QString& path, QString* error) {
    std::string err;
    if (src_.load(path.toStdString(), &err)) {
        path_ = path;
        return true;
    }
    if (error) *error = QString::fromUtf8(err.c_str());
    return false;
}

bool ImageDocument::redevelop(QString* error) {
    std::string err;
    if (src_.redevelop(&err)) return true;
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
    // whatever a concurrent redevelop publishes meanwhile.
    auto snap = src_.snapshot();
    if (!snap) return;
    const ImageInfo& info = snap->info;
    const int ch = info.channels;
    for (int y = 0; y < h; ++y) {
        int64_t sy = std::clamp<int64_t>(y0 + static_cast<int64_t>(y) * step,
                                         0, info.height - 1);
        const uint16_t* srow =
            snap->pixels.data() + static_cast<size_t>(sy) * info.width * ch;
        float* drow = dst + static_cast<size_t>(y) * w * ch;
        for (int x = 0; x < w; ++x) {
            int64_t sx = std::clamp<int64_t>(
                x0 + static_cast<int64_t>(x) * step, 0, info.width - 1);
            const uint16_t* sp = srow + static_cast<size_t>(sx) * ch;
            float* dp = drow + static_cast<size_t>(x) * ch;
            for (int c = 0; c < ch; ++c)
                dp[c] = sp[c] * (1.0f / 65535.0f);
        }
    }
}

} // namespace grain
