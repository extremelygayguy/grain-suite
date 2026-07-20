#include "tile/sheet_raster.h"

namespace grain::tile {

void extractSheetBits(const screen::BitPlane& plane, const PosterLayout& lo,
                      const SheetTile& t, const MarkOptions& marks,
                      screen::BitPlane& out) {
    out.reset(t.plane.w, t.plane.h);
    // Plane x offsets are not byte-aligned in general; copy bit by bit in
    // byte-sized gulps where possible.
    for (int64_t y = 0; y < t.plane.h; ++y) {
        const int64_t py = t.plane.y + y;
        for (int64_t x = 0; x < t.plane.w; ++x)
            if (plane.ink(t.plane.x + x, py)) out.setInk(x, y);
    }
    const auto setter = [&out](int64_t x, int64_t y) {
        if (x >= 0 && y >= 0 && x < out.w && y < out.h) out.setInk(x, y);
    };
    drawSheetMarks(lo, t, marks, setter);
}

} // namespace grain::tile
