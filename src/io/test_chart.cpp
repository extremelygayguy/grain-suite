#include "io/test_chart.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "io/image_io.h"

namespace grain {

void writeTestChart(const std::string& path, int64_t width, int64_t height) {
    WriterOptions wopt;
    wopt.bitDepth = 16;
    auto writer = openWriter(path, width, height, 3, wopt);

    std::vector<float> row(static_cast<size_t>(width) * 3);
    for (int64_t y = 0; y < height; ++y) {
        float fy = static_cast<float>(y) / static_cast<float>(height);
        for (int64_t x = 0; x < width; ++x) {
            float fx = static_cast<float>(x) / static_cast<float>(width);
            float r, g, b;
            if (fy < 0.5f) {
                r = g = b = fx; // smooth ramp
            } else if (fy < 0.75f) {
                r = g = b = std::floor(fx * 8.0f) / 7.0f; // 8 gray patches
            } else {
                const float bars[8][3] = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0},
                                          {0, 0, 1}, {1, 1, 0}, {0, 1, 1},
                                          {1, 0, 1}, {1, 1, 1}};
                const float* c = bars[std::min(7, static_cast<int>(fx * 8.0f))];
                r = c[0];
                g = c[1];
                b = c[2];
            }
            row[static_cast<size_t>(x) * 3 + 0] = r;
            row[static_cast<size_t>(x) * 3 + 1] = g;
            row[static_cast<size_t>(x) * 3 + 2] = b;
        }
        writer->writeRows(1, row.data());
    }
    writer->finish();
}

} // namespace grain
