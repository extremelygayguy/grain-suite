// Shared geometry for images sampled on a decimated lattice.
#pragma once

#include <algorithm>
#include <cstdint>
#include <stdexcept>

namespace grain {

inline int64_t ceilDivPositive(int64_t value, int64_t step) {
    if (value < 0)
        throw std::invalid_argument("ceilDivPositive: value must be non-negative");
    if (step <= 0)
        throw std::invalid_argument("ceilDivPositive: step must be positive");
    return value / step + (value % step != 0 ? 1 : 0);
}

struct DecimatedCell {
    int64_t begin = 0;
    int64_t end = 0; // exclusive, clipped to the source extent
    int64_t size() const { return end - begin; }
};

struct DecimatedGeometry {
    int64_t sourceWidth = 0;
    int64_t sourceHeight = 0;
    int64_t step = 1;
    int64_t width = 0;
    int64_t height = 0;

    DecimatedGeometry(int64_t sourceW, int64_t sourceH, int64_t sampleStep)
        : sourceWidth(sourceW), sourceHeight(sourceH), step(sampleStep),
          width(ceilDivPositive(sourceW, sampleStep)),
          height(ceilDivPositive(sourceH, sampleStep)) {}

    DecimatedCell xCell(int64_t x) const { return cell(x, width, sourceWidth); }
    DecimatedCell yCell(int64_t y) const { return cell(y, height, sourceHeight); }

private:
    DecimatedCell cell(int64_t index, int64_t count, int64_t sourceSize) const {
        if (index < 0 || index >= count)
            throw std::out_of_range("DecimatedGeometry: cell index out of range");
        const int64_t begin = index * step;
        const int64_t remaining = sourceSize - begin;
        return {begin, remaining < step ? sourceSize : begin + step};
    }
};

} // namespace grain
