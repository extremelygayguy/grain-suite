#pragma once
#include "tile/layout.h"

namespace grain::tile {

struct LayoutOption {
    PosterSpec spec;
    PosterLayout layout;
    double paperUse = 0;   // unique artwork area / total sheet area
    double imageScale = 1; // linear size relative to the current artwork
    bool current = false;
};

// Up to the current sheet count, with no cropping or reduction in image size.
// Grid mode compares all rectangular grids supported by the GUI and both
// paper orientations. Size/Scale modes preserve their physical size settings.
// Margins, overlap, resolution, paper stock and page order are left intact.
// Best paper use first; ties prefer fewer sheets, then the current layout.
std::vector<LayoutOption> optimizeLayouts(const PosterSpec& spec,
                                          int64_t srcW, int64_t srcH);

} // namespace grain::tile
