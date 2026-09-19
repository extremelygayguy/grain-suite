#include "io/test_chart.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <vector>

#include "io/image_io.h"

namespace grain {

namespace {

// USAF-style line-pair groups: bar widths stepping down to a single pixel.
// Each group draws five black bars separated by equal white gaps (nine bar
// widths total), so "resolved" is easy to judge per group.
constexpr int kBarWidths[] = {96, 64, 48, 32, 24, 16, 12, 8, 6, 4, 3, 2, 1};
constexpr int kGroups = static_cast<int>(std::size(kBarWidths));

// Returns 0 (black bar) or 1 (white) for a coordinate within a group span.
inline float barPattern(int64_t local, int barW, int64_t span) {
    int64_t total = static_cast<int64_t>(9) * barW; // 5 bars + 4 gaps
    if (total > span) return 1.0f; // group doesn't fit at this chart size
    int64_t pad = (span - total) / 2;
    int64_t t = local - pad;
    if (t < 0 || t >= total) return 1.0f;
    return ((t / barW) % 2 == 0) ? 0.0f : 1.0f;
}

} // namespace

void writeTestChart(
    const std::string& path, int64_t width, int64_t height,
    const std::function<bool(int64_t, int64_t)>& progress) {
    WriterOptions wopt;
    wopt.bitDepth = 16;
    auto writer = openWriter(path, width, height, 3, wopt);

    const int64_t groupSpan = width / kGroups;
    std::vector<float> row(static_cast<size_t>(width) * 3);
    for (int64_t y = 0; y < height; ++y) {
        float fy = static_cast<float>(y) / static_cast<float>(height);
        for (int64_t x = 0; x < width; ++x) {
            float fx = static_cast<float>(x) / static_cast<float>(width);
            float r, g, b;
            if (fy < 0.34f) {
                r = g = b = fx; // smooth tonal ramp
            } else if (fy < 0.46f) {
                r = g = b = std::floor(fx * 8.0f) / 7.0f; // 8 gray steps
            } else if (fy < 0.58f) {
                const float bars[8][3] = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0},
                                          {0, 0, 1}, {1, 1, 0}, {0, 1, 1},
                                          {1, 0, 1}, {1, 1, 1}};
                const float* c = bars[std::min(7, static_cast<int>(fx * 8.0f))];
                r = c[0];
                g = c[1];
                b = c[2];
            } else if (fy < 0.78f) {
                // Vertical line pairs: group width from x, bars along x.
                int gi = std::min<int64_t>(kGroups - 1, x / groupSpan);
                float v = barPattern(x - gi * groupSpan,
                                     kBarWidths[gi], groupSpan);
                r = g = b = v;
            } else if (fy < 0.98f) {
                // Horizontal line pairs: same groups, bars along y.
                int gi = std::min<int64_t>(kGroups - 1, x / groupSpan);
                int64_t band0 = static_cast<int64_t>(0.78 * height);
                int64_t bandH = static_cast<int64_t>(0.20 * height);
                float v = barPattern(y - band0, kBarWidths[gi], bandH);
                r = g = b = v;
            } else {
                r = g = b = 0.5f; // mid-gray footer strip
            }
            row[static_cast<size_t>(x) * 3 + 0] = r;
            row[static_cast<size_t>(x) * 3 + 1] = g;
            row[static_cast<size_t>(x) * 3 + 2] = b;
        }
        writer->writeRows(1, row.data());
        if (progress && !progress(y + 1, height))
            throw std::runtime_error("test chart generation cancelled");
    }
    writer->finish();
}

} // namespace grain
