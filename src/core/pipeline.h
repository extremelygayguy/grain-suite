// Out-of-core streaming pipeline.
//
// The image is processed in horizontal bands of tileSize rows; each band is
// split into tileSize-wide regions rendered in parallel. Because every grain
// model is a pure function of global coordinates, band/tile boundaries leave
// no seams and the choice of tileSize never changes the output. Peak memory
// is O(imageWidth * tileSize), independent of image height.
#pragma once
#include <cstdint>
#include <functional>
#include <memory>

#include "core/color.h"
#include "core/raster_store.h"
#include "core/render_plan.h"
#include "core/stack.h"
#include "io/image_io.h"

namespace grain {

struct PipelineOptions {
    int tileSize = 512;
    int threads = 0; // 0 = hardware concurrency
    // Called after each band: (rowsDone, totalRows).
    std::function<void(int64_t, int64_t)> progress;
};

// How executeRenderPlan stores what it must keep between passes.
struct RenderExecutionOptions {
    PipelineOptions pipeline; // tileSize, threads, progress
    // Rows per RasterStore cache page, and the soft resident-byte cap of
    // each store's cache (see raster_store.h).
    int scratchPageRows = 64;
    uint64_t scratchCacheBudgetBytes = 64ull << 20;
    // Upper bound on the padded context planes + band buffer one pass may
    // need. A pass whose models ask for more context than this fails with
    // an explicit error instead of silently receiving a clipped halo.
    uint64_t maxContextBytes = 4ull << 30;
    // Creates the backend of each scratch store; empty = a TempFileBackend
    // in the system temp directory. Tests inject FakeMemoryBackend.
    std::function<std::unique_ptr<RasterStoreBackend>()> scratchBackend;
};

// What one execution actually did, for tests and diagnostics.
struct RenderExecutionStats {
    int storesCreated = 0;
    int peakLiveStores = 0; // stores alive at once
    uint64_t peakResidentCacheBytes = 0;
    int passesExecuted = 0;
    int checkpointsApplied = 0;   // pass boundaries (UNorm16 round trips)
    bool sourceMaterialised = false; // post-base source kept for later passes
};

// Executes `plan` (from makeRenderPlan(stack)) over `source`, writing the
// final composite to `dest`. `stack` supplies the layers the plan indexes.
//
//  * The source is read once, sequentially: input colour boundary
//    (toWorkingEncoded with `cm`) then BasePointOps define the post-base
//    "original". It stays available to every later stage that reads it.
//  * Stages run in plan order. A stage's model context comes strictly from
//    modelContextId (the original, or the running composite); it blends
//    into runningCompositeId. Context is never inferred from a margin.
//  * A pass boundary is the plan's checkpoint: the composite is quantized to
//    UNorm16 (quantizeWorkingRow) into a RasterStore and read back
//    dequantized — no profile transform, alpha included.
//  * The output colour boundary (fromWorkingEncoded) runs once, on the
//    final composite. Memory is bounded by tile size and store caches; no
//    full-frame buffer is allocated. Intermediates are released as soon as
//    the plan shows they are no longer read.
// Does not call dest.finish().
void executeRenderPlan(const RenderPlan& plan, const GrainStack& stack,
                       ImageReader& source, ImageWriter& dest,
                       const ColorManager& cm,
                       const RenderExecutionOptions& options = {},
                       RenderExecutionStats* stats = nullptr);

// Streams reader -> linearize -> grain stack -> encode -> writer.
// An adapter over executeRenderPlan(makeRenderPlan(stack), ...); an
// effectively-identity stack bypasses the colour round trip entirely.
// Does not call writer.finish(); the caller owns writer lifetime.
void applyGrain(ImageReader& reader, ImageWriter& writer,
                const GrainStack& stack, const ColorManager& cm,
                const PipelineOptions& opt = {});

// Largest luma margin any layer in the stack requires (0 for stacks of
// purely per-pixel/procedural models). Neighborhood models such as halation
// request padding so their effect bleeds seamlessly across tiles.
int stackLumaMargin(const GrainStack& stack, int64_t imageWidth);

// True when any enabled layer's model samples input color (colorCtx).
bool stackWantsColor(const GrainStack& stack);

// Splits the stack into render passes at layers marked fromComposite: each
// such layer (and everything after, until the next split) sees the
// materialized composite of all earlier passes as its input image. Base
// point ops stay on the first pass only.
//
// Legacy grouping, still what execution uses. It conflates a layer's
// context with the pass input: a fromComposite == false layer after a
// checkpoint sees the previous pass's output instead of the post-base
// original, and zero-margin models always read the running composite's
// luma. core/render_plan.h (makeRenderPlan) states the intended routing
// explicitly — original vs running composite, per stage — and skips
// disabled / zero-opacity layers before deciding checkpoints; execution
// has not been moved onto it yet.
std::vector<GrainStack> splitIntoPasses(const GrainStack& stack);

// Total context growth for rendering the whole (possibly multi-pass) stack
// on an in-memory crop: the sum of each pass's luma margin.
int stackTotalGrow(const GrainStack& stack, int64_t imageWidth);

// Renders the full stack over an in-memory crop. `pixels` covers
// coreRegion grown by stackTotalGrow() on every side (edge-clamped crop of
// the point-op-adjusted original, interleaved `channels` floats). On
// return the buffer's central coreRegion holds the final composite.
// Handles single- and multi-pass stacks; used by the GUI preview.
void renderStackOnCrop(float* pixels, const RenderRegion& coreRegion,
                       int channels, const GrainStack& stack,
                       int tileSize = 256, int threads = 0);

// Applies the stack in place to an in-memory region of encoded
// working-space pixels (interleaved `channels` floats). Region coordinates
// are global, so the result is bit-identical to what file export produces
// for the same pixels — used by the GUI live preview.
//
// The caller must apply stack.pointOps to `pixels` beforehand (applyGrain
// does this internally; this function runs layers only).
//
// If the stack has neighborhood layers (stackLumaMargin > 0), the caller
// must pass paddedLuma: encoded luma of the point-op-adjusted region grown
// by `margin` on every side (edge-clamped at image borders), row stride
// region.width + 2*margin.
// paddedColor: optional RGB context with the same padding (3 floats/px),
// required when stackWantsColor(stack).
void applyGrainToRegion(float* pixels, const RenderRegion& region,
                        int channels, const GrainStack& stack,
                        int tileSize = 512, int threads = 0,
                        const float* paddedLuma = nullptr, int margin = 0,
                        const float* paddedColor = nullptr);

// Renders the grain stack alone over a mid-gray field of the given size
// (a "grain plate" for external compositing, e.g. in Photoshop).
void renderGrainPlate(int64_t width, int64_t height, ImageWriter& writer,
                      const GrainStack& stack, const PipelineOptions& opt = {});

} // namespace grain
