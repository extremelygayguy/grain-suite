// Whole-image (global) exact execution of the Voronoi stipple solve.
//
// The region-local VoronoiStipple::render() re-solves a bounded window per
// tile with a silently reduced iteration count; each output region then
// depends on its own window. This unit solves ONCE over a fixed global cell
// domain (Task 18): every output tile rasterises from the same solved
// state, so tile origin, shape, size and visiting order cannot influence
// the result.
//
// Schedule (solveVoronoiGlobal):
//   1. domain = cells covering the image grown by voronoiPaddingBound()
//      plus one ring of cells (as the region-local window has)
//   2. store  = paged state (Task 17); fillInitial() (hashed jitter)
//   3. one streaming pass over the context image fills the extrema plane
//      (true-image-edge clamped, legacy pixel->cell mapping)
//   4. for it in 1..n (the REQUESTED count; never reduced): every domain
//      cell solved from the CURRENT generation and written to the NEXT;
//      swap only when complete; page-blocked sweeps, worker pool
//   5. final mass pass at the settled state (stream n+1, also for n=0)
//      -> radius plane
//
// Density comes from the caller's context image through ImagePlaneSource
// (post-base source for original-context layers, running composite for
// composite-context layers — the executor selects it exactly as it does
// for per-tile contexts). Clamping is at true image edges only.
//
// Rasterisation reuses rasterizeVoronoi over a tile-local WindowSiteField
// materialised from the solved store; the field covers the tile grown by
// the solve padding, so every dot that can influence the tile is present.
#pragma once
#include <cstdint>
#include <memory>
#include <vector>

#include "core/raster_store.h"
#include "grain/grain_model.h"
#include "grain/voronoi_raster.h"
#include "grain/voronoi_solver.h"
#include "grain/voronoi_state_store.h"
#include "grain/voronoi_stipple.h"

namespace grain {

// Conservative sufficient padding, px: ceil(R + 4 + s*(n+2)*(6+0.7n)).
// A site drifts at most (0.5+0.7n)s from its home centre, a sample adds
// 1.6s, candidate home-centre reach adds 2.5s, there are at most n+1
// state-dependency edges including the final mass pass, and source-cell
// extrema (blankAround) add at most (3.5+0.7n)s. The stated H exceeds that
// sum. Deliberately loose, not the minimum: keeps the finite-neighbour
// algorithm (no claim of finding the globally nearest of all sites).
// Throws std::invalid_argument on negative inputs or 64-bit overflow.
int64_t voronoiPaddingBound(double spacing, double maxRadius, int iterations);

// Global cell domain for a W×H image: the pixel rect grown by `pad` on
// every side, converted to cells, plus one ring of cells.
CellDomain voronoiGlobalDomain(double spacing, int64_t imageWidth,
                               int64_t imageHeight, int64_t pad);

// Solver params for exact execution: the REQUESTED iteration count (never
// the margin-capped effective count), unscaled full-res spacing, resolved
// max radius. All other fields map 1:1 from the model params.
VoronoiSolverParams
voronoiSolverParamsForExact(const VoronoiStippleParams& in, float resolvedMaxR);

// Solved global state. The exact-execution key (model params, seed,
// dimensions, resolved radius) is captured so renderFromSolution can
// refuse a solution solved for anything else.
class VoronoiGlobalSolution final : public GlobalSolution {
public:
    VoronoiSolverParams solver;
    VoronoiStippleParams model;
    float resolvedMaxR = 0.0f;
    int64_t imageWidth = 0, imageHeight = 0;
    CellDomain domain;
    std::unique_ptr<VoronoiStateStore> store;
    int iterations = 0;      // requested generation count (never reduced)
    int iterationsRun = 0;   // generations actually run (== requested)

    void checkMatches(const VoronoiStippleParams& p, float maxR,
                      int64_t w, int64_t h) const;
};

// Pure estimate for preflight (no allocation, no reads): paged-state
// scratch + bounded resident (solve caches plus one peak tile-raster
// field). Throws std::invalid_argument on unrepresentable geometry.
GlobalSolveEstimate
estimateVoronoiGlobalSolve(double spacing, double maxRadius, int iterations,
                           int64_t imageWidth, int64_t imageHeight,
                           const GlobalSolveOptions& opt);

// Runs the schedule above. Reads the context image only through `plane`
// (encoded working-space pixels, channels()-interleaved). The state-store
// scratch files come from opt.scratchBackend (null = TempFileBackend).
// Requested iterations run in full or the call throws before any tile is
// rasterised (use the estimate + ContextBudgetError for preflight).
std::shared_ptr<VoronoiGlobalSolution>
solveVoronoiGlobal(const VoronoiStippleParams& params, float resolvedMaxR,
                   int64_t imageWidth, int64_t imageHeight,
                   ImagePlaneSource& plane, const GlobalSolveOptions& opt);

} // namespace grain
