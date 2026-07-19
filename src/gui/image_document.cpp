#include "gui/image_document.h"

#include <algorithm>
#include <stdexcept>

namespace grain {

bool ImageDocument::load(const QString& path, QString* error) {
    try {
        auto reader = openReader(path.toStdString());
        const ImageInfo& info = reader->info();
        // ~6 bytes/px RGB: 100MP ~= 600MB. Refuse beyond that for preview.
        if (info.width * info.height > 150LL * 1000 * 1000)
            throw std::runtime_error(
                "image exceeds 150MP; interactive preview is capped — "
                "use the graingen CLI for export-only workflows");

        std::vector<uint16_t> px(static_cast<size_t>(info.width) *
                                 info.height * info.channels);
        const int band = 512;
        std::vector<float> rows(static_cast<size_t>(info.width) * band *
                                info.channels);
        size_t pos = 0;
        for (int64_t y = 0; y < info.height; y += band) {
            int n = static_cast<int>(std::min<int64_t>(band, info.height - y));
            reader->readRows(n, rows.data());
            size_t vals = static_cast<size_t>(n) * info.width * info.channels;
            for (size_t i = 0; i < vals; ++i)
                px[pos + i] = static_cast<uint16_t>(
                    std::clamp(rows[i], 0.0f, 1.0f) * 65535.0f + 0.5f);
            pos += vals;
        }
        info_ = info;
        path_ = path;
        pixels_ = std::move(px);
        return true;
    } catch (const std::exception& e) {
        if (error) *error = QString::fromUtf8(e.what());
        return false;
    }
}

void ImageDocument::crop(int64_t x0, int64_t y0, int w, int h, int step,
                         float* dst) const {
    const int ch = info_.channels;
    for (int y = 0; y < h; ++y) {
        int64_t sy = std::clamp<int64_t>(y0 + static_cast<int64_t>(y) * step,
                                         0, info_.height - 1);
        const uint16_t* srow =
            pixels_.data() + static_cast<size_t>(sy) * info_.width * ch;
        float* drow = dst + static_cast<size_t>(y) * w * ch;
        for (int x = 0; x < w; ++x) {
            int64_t sx = std::clamp<int64_t>(
                x0 + static_cast<int64_t>(x) * step, 0, info_.width - 1);
            const uint16_t* sp = srow + static_cast<size_t>(sx) * ch;
            float* dp = drow + static_cast<size_t>(x) * ch;
            for (int c = 0; c < ch; ++c)
                dp[c] = sp[c] * (1.0f / 65535.0f);
        }
    }
}

} // namespace grain
