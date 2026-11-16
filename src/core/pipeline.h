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

struct SourceImage;

struct PipelineOptions {
    int tileSize = 512;
    int threads = 0; // 0 = hardware concurrency
    // Called after each band: (rowsDone, totalRows).
    std::function<void(int64_t, int64_t)> progress;
};

// Default cap on the working memory one pass may need (context planes, band
// buffers and per-worker tiles; not the RasterStore caches, which have their
// own soft budget). The one and only context-memory limit: every path that
// sizes a context window checks against it.
inline constexpr uint64_t kDefaultMaxContextBytes = 4ull << 30;

// How executeRenderPlan stores what it must keep between passes.
struct RenderExecutionOptions {
    PipelineOptions pipeline; // tileSize, threads, progress
    // Rows per RasterStore cache page, and the soft resident-byte cap of
    // each store's cache (see raster_store.h).
    int scratchPageRows = 64;
    uint64_t scratchCacheBudgetBytes = 64ull << 20;
    // Upper bound on the working memory one pass may need (see
    // kDefaultMaxContextBytes). A plan whose declared context cannot fit
    // even at the smallest legal band fails with ContextBudgetError
    // (core/resource_limits.h) before anything is read or written; the
    // context itself is never reduced to fit.
    uint64_t maxContextBytes = kDefaultMaxContextBytes;
    // Creates the backend of each scratch store; empty = a TempFileBackend
    // in the system temp directory. Tests inject FakeMemoryBackend.
    std::function<std::unique_ptr<RasterStoreBackend>()> scratchBackend;
    // Bounded-state knobs for whole-image (global) model solves; the
    // scratch-file factory is shared with the stores above.
    GlobalSolveOptions globalSolve;
};

// What one execution actually did, for tests and diagnostics.
struct RenderExecutionStats {
    int storesCreated = 0;
    int peakLiveStores = 0; // stores alive at once
    uint64_t peakResidentCacheBytes = 0;
    int passesExecuted = 0;
    int checkpointsApplied = 0;   // pass boundaries (UNorm16 round trips)
    bool sourceMaterialised = false; // post-base source kept for later passes
    int globalSolvesExecuted = 0; // whole-image model solves (Task 18)
    bool regionOnly = false; // renderSnapshotRegion rendered only what the
                             // region depends on, not the whole image
};

// What executing a plan will need, decided before any pixel is touched.
struct PassPreflight {
    int margin = 0;        // pass-wide per-side context, exactly the largest
                           // any model in the pass declares
    bool wantColor = false;
    int tile = 64;         // band height / tile width chosen within the budget
    int workers = 1;
    uint64_t bytes = 0;    // estimated working memory of the chosen geometry
    std::vector<int> stageMargins; // each stage's own declared margin (0 for
                                   // non-model stages), in pass order
};
struct RenderPreflight {
    std::vector<PassPreflight> passes;
    bool needsSourceStore = false;
    size_t lastSourcePass = 0;
    uint64_t scratchDiskBytes = 0; // peak RasterStore bytes (estimate only)
};

// Validates every model's declared margin and sizes every pass with checked
// 64-bit arithmetic against options.maxContextBytes. May reduce the band
// height and worker count to fit; never reduces a margin. Throws
// std::invalid_argument for a negative margin (naming the layer) and
// ContextBudgetError when the full declared context cannot fit even at the
// smallest legal band. Allocates nothing proportional to the image.
RenderPreflight preflightRenderPlan(const RenderPlan& plan, const GrainStack& stack,
                                    int64_t width, int64_t height, int channels,
                                    const RenderExecutionOptions& options = {});

// preflightRenderPlan for what applyGrain would run (a no-op for a stack
// that is effectively identity). Callers that open a destination first
// should call this before creating it.
void preflightApplyGrain(
    const GrainStack& stack, const ImageInfo& info,
    const PipelineOptions& options,
    uint64_t maxContextBytes = kDefaultMaxContextBytes);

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

// Runs the same source boundary, render plan, checkpoints and output boundary
// as export, but retains only `region` from the immutable document snapshot.
// Returned samples are in the source/output encoding (before any display
// transform), interleaved with snapshot->info.channels values per pixel.
// Only the pixels the region depends on are rendered: every pass covers
// the next pass's rectangle grown by its context margin (clipped to the
// image), so the result is bit-identical to export at a cost proportional
// to the region. A plan with a whole-image model (global solve), or a region
// whose grown source covers over half the image, runs the full plan instead
// and keeps only the region's rows.
// Tests may supply a ColorManager to observe boundary calls; otherwise one is
// constructed from the snapshot's embedded profile.
std::vector<float>
renderSnapshotRegion(std::shared_ptr<const SourceImage> snapshot,
                     const RenderPlan& plan, const GrainStack& stack,
                     const Rect64& region,
                     const RenderExecutionOptions& options = {},
                     RenderExecutionStats* stats = nullptr,
                     const ColorManager* colorManager = nullptr);

// Same export-equivalent regional execution, delivered as sequential,
// tightly-packed row bands. The pointer is valid only during the callback;
// throwing from the callback cancels execution. Global solves run once.
using SnapshotRowSink = std::function<void(int count, const float* rows)>;
void streamSnapshotRegion(std::shared_ptr<const SourceImage> snapshot,
                          const RenderPlan& plan, const GrainStack& stack,
                          const Rect64& region, const SnapshotRowSink& sink,
                          const RenderExecutionOptions& options = {},
                          RenderExecutionStats* stats = nullptr,
                          const ColorManager* colorManager = nullptr);

// Export-exact box-averaged preview in working-sRGB display encoding.
// The result is ceil(region.width/step) by ceil(region.height/step).
// Accumulates rows in original order; memory is viewport-sized plus one
// source row and the executor's existing bounded buffers/checkpoints.
std::vector<float> renderSnapshotPreview(
    std::shared_ptr<const SourceImage> snapshot, const RenderPlan& plan,
    const GrainStack& stack, const Rect64& region, int step,
    const RenderExecutionOptions& options = {},
    RenderExecutionStats* stats = nullptr);

// Streams reader -> linearize -> grain stack -> encode -> writer.
// An adapter over executeRenderPlan(makeRenderPlan(stack), ...); an
// effectively-identity stack bypasses the colour round trip entirely.
// Does not call writer.finish(); the caller owns writer lifetime.
void applyGrain(ImageReader& reader, ImageWriter& writer,
                const GrainStack& stack, const ColorManager& cm,
                const PipelineOptions& opt = {},
                uint64_t maxContextBytes = kDefaultMaxContextBytes);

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

// Renders the grain stack alone over a procedural mid-gray source (a "grain
// plate" for external compositing, e.g. in Photoshop). Layer routing uses the
// normal render planner, including hidden neighborhood layers and
// original/composite inputs. BasePointOps are deliberately omitted.
void renderGrainPlate(int64_t width, int64_t height, ImageWriter& writer,
                      const GrainStack& stack, const PipelineOptions& opt = {});

} // namespace grain
