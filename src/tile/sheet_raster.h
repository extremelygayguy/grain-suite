// Cutting sheets out of the screened poster plane, with marks composited
// into the sheet-local raster (never into the shared plane — a mark must
// appear on exactly the sheet that carries it).
#pragma once
#include "screen/screen.h"
#include "tile/layout.h"
#include "tile/marks.h"

namespace grain::tile {

// Extracts one sheet's printable raster from the plane and draws its
// marks. `out` is reset to sheetPxW x sheetPxH.
void extractSheetBits(const screen::BitPlane& plane, const PosterLayout& lo,
                      const SheetTile& t, const MarkOptions& marks,
                      screen::BitPlane& out);

} // namespace grain::tile
