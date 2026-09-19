// Global (whole-image) execution of the Voronoi stipple solve.
//
// The cell-state relaxation (voronoi_solver.h) runs once over a fixed global
// cell domain, with generations held in the bounded paged store
// (voronoi_state_store.h). Output tiles are then rasterised from the solved
// state, so no tile shape, origin or visiting order can influence cell
// generation, tie order or the final state.
//
// Schedule (solve()):
//   1. domain  = cells covering the image plus a conservative padding H
//   2. store   = paged state; fillInitial() (hashed jitter, slot 0)
//   3. extrema = one streaming pass over the context image -> extrema plane
//   4. for it in 1..n: every cell of the domain solved from the CURRENT
//      generation and written (active or not) to the NEXT; swap when done
//   5. final mass pass at the settled state (stream n+1) -> radius plane
// Sweeps use page-blocked traversal to keep the small caches from thrashing.
#pragma once
#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "core/raster_store.h"
#include "grain/grain_model.h"
#include "grain/voronoi_solver.h"
#include "grain/voronoi_state_store.h"

namespace grain::voronoi {

// Conservative sufficient padding, px: ceil(R + 4 + s*(n+2)*(6+0.7n)).
// A site drifts at most (0.5+0.7n)s from its home centre, a sample adds
// 1.6s, candidate home-centre reach adds 2.5s, there are at most n+1
// state-dependency edges including the final mass pass, and source-cell
// extrema (blankAround) add at most (3.5+0.7n)s. Loose on purpose; not the
// minimum. Keeps the finite-neighbour algorithm; makes no claim of finding
// the globally nearest site.
int64_t paddingBound(double spacing, double maxRadius, int iterations);

// Global cell domain: image pixel rect grown by paddingBound, plus one ring
// of cells (as the region-local window has).
CellDomain globalDomain(const SolverParams& p, int64_t imageWidth, int64_t imageHeight);

// One final dot, positioned in global px.
struct Dot {
    double x = 0.0, y = 0.0;
    float radius = 0.0f;
    int64_t bucketX = 0, bucketY = 0; // floor(pos / spacing)
};

class GlobalVoronoi final : public GlobalSolution {
public:
    static std::shared_ptr<GlobalVoronoi> solve(const SolverParams& p,
                                                int64_t imageWidth, int64_t imageHeight,
                                                const LumaSource& luma,
                                                const GlobalSolveOptions& opt);
    static GlobalSolveEstimate estimate(const SolverParams& p, int64_t imageWidth,
                                        int64_t imageHeight, const GlobalSolveOptions& opt);

    const SolverParams& params() const { return p_; }
    const CellDomain& domain() const { return store_->domain(); }
    // Generations actually run (== params().iterations: never reduced).
    int iterationsRun() const { return iterationsRun_; }

    // Final dots with radius > 0 whose position bucket lies in the given
    // cell rectangle, ordered by home cell (y, x, slot): the legacy
    // candidate order. Reads solved state only; never re-solves.
    std::vector<Dot> dotsInBuckets(int64_t bx0, int64_t by0, int64_t bx1,
                                   int64_t by1) const;

    uint64_t residentBytes() const { return store_->residentBytes(); }

private:
    GlobalVoronoi(const SolverParams& p, std::unique_ptr<VoronoiStateStore> s)
        : p_(p), store_(std::move(s)) {}
    SolverParams p_;
    std::unique_ptr<VoronoiStateStore> store_;
    int iterationsRun_ = 0;
};

// LumaSource over a RasterStore (post-base source or stage input), with a
// small bounded per-thread block cache for point queries (RasterStore reads
// themselves are serialised behind a mutex on a cache miss). Encoded luma is
// computed with the pipeline's Rec.709 expression. Safe to query from
// several solver workers at once.
class RasterStoreLuma final : public LumaSource {
public:
    explicit RasterStoreLuma(const RasterStore& store, size_t maxBlocks = 256);
    float luma(int64_t x, int64_t y) const override;
    void lumaRow(int64_t y, int64_t x0, int n, float* out) const override;

private:
    static constexpr int kBlock = 64;
    const RasterStore& store_;
    size_t maxBlocks_;
    uint64_t id_; // process-unique: keys the per-thread caches
    mutable std::mutex storeMu_;
};

} // namespace grain::voronoi
