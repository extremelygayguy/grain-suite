// Rasterisation of settled Voronoi stipple state into a grain delta region.
// Separate from the solver (voronoi_solver.h): it consumes final site
// positions and radii and is the only place that knows the output tile.
#pragma once
#include "grain/grain_model.h"
#include "grain/voronoi_solver.h"

namespace grain {

struct VoronoiRasterParams {
    double spacing = 16.0;
    float maxRadius = 16.0f; // resolved (draft-scaled) cap, sets the search ring
    bool imageInk = false;   // VoronoiInk::Image
    float ink[3] = {0.06f, 0.05f, 0.045f};
    float paper[3] = {0.97f, 0.96f, 0.93f};
    bool overpaint = false;
};

// Same contract as the raster stage of VoronoiStipple::render: `r` is the
// output region with its padded colour context `r.colorCtx`; radii are
// indexed like settled's cells.
void rasterizeVoronoi(const VoronoiRasterParams& rp, int slots,
                      const WindowSiteField& settled,
                      const std::vector<CellRadii>& radii,
                      const RenderRegion& r, float* out);

} // namespace grain
