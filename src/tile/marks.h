// Assembly marks drawn into extracted sheet rasters.
//
// Assembly convention: later sheets (higher row/column) go on top. A
// sheet's LEFT/TOP overlap zones are therefore visible flaps that carry
// the trim cut line (dashed, at the zone center — everything outside the
// cut is discarded, so the line itself is cut away and cut wobble only
// changes which of the two identical copies shows). The RIGHT/BOTTOM
// zones get covered by the neighbour, so registration crosses and the
// sheet label live there, hidden in the finished poster.
#pragma once
#include <cstdint>
#include <functional>

#include "tile/layout.h"

namespace grain::tile {

// Sets one ink pixel in sheet-local coordinates; out-of-range calls are
// the setter's problem (the provided rasters clip).
using PixelSetter = std::function<void(int64_t x, int64_t y)>;

struct MarkOptions {
    bool trim = true;
    bool reg = true;
    bool label = true;
    int totalPages = 0; // for the "3/6" part of the label
};

void drawSheetMarks(const PosterLayout& lo, const SheetTile& t,
                    const MarkOptions& opt, const PixelSetter& set);

// 5x7 bitmap text, scaled up `scale` times. Supports 0-9, A-Z, '/', '.',
// ' ', 'x'. Returns the width drawn in pixels (also usable to measure by
// passing a null setter).
int64_t drawText(const char* text, int64_t x, int64_t y, int scale,
                 const PixelSetter& set);

} // namespace grain::tile
