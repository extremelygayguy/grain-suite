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
#include <vector>

#include "core/color.h"
#include "core/raster_store.h"
#include "core/render_plan.h"
#include "core/stack.h"
#include "io/image_io.h"

namespace grain {

struct PipelineOptions {
    int tileSize = 512;
    int threads = 0; // 0 = hardware concurrency
    // Working-memory budget for one render stage (band buffer, padded
    // context planes, per-worker tile buffers, scratch caches). Tile size and
    // worker count shrink to fit; a render that cannot fit even one minimum
    // tile with its full context is refused, never degraded.
    uint64_t memoryBudgetBytes = 4ull << 30;
    // Scratch-disk budget for intermediate stores; 0 = unlimited.
    uint64_t scratchBudgetBytes = 0;
    // Bounded-state knobs for global solves (Voronoi state pages and caches).
    GlobalSolveOptions globalSolve;
    // Called after each band: (rowsDone, totalRows).
    std::function<void(int64_t, int64_t)> progress;
};

// Streams reader -> linearize -> grain stack -> encode -> writer.
// Does not call writer.finish(); the caller owns writer lifetime.
void applyGrain(ImageReader& reader, ImageWriter& writer,
                const GrainStack& stack, const ColorManager& cm,
                const PipelineOptions& opt = {});

// What a plan needs, computed from the plan and image shape alone (no
// image-sized allocation). Throws std::runtime_error naming the requested
// bytes and the offending layer when it cannot fit the budgets, so callers
// can refuse before creating a destination file.
struct RenderPreflight {
    struct Stage {
        int tile;
        int threads;
        int margin;
        uint64_t workingBytes;
    };
    std::vector<Stage> stages;
    uint64_t peakWorkingBytes = 0;
    uint64_t scratchBytes = 0;
};
RenderPreflight preflightRenderPlan(const RenderPlan& plan, const GrainStack& stack,
                                    int64_t width, int64_t height, int channels,
                                    const PipelineOptions& opt = {});

// Reads `reader` once into `out` (Float32, same shape as the reader) in the
// encoded working domain after the stack's BasePointOps: the immutable
// "original" every non-composite layer taps. `out` is filled sequentially.
void materializePostBaseSource(ImageReader& reader, const GrainStack& stack,
                               const ColorManager& cm, RasterStore& out,
                               int rowsPerBand = 256);

// Executes `plan` (from makeRenderPlan(stack)) over a materialized source in
// bounded bands: every layer's image context is the one the plan names
// (original or the stage's input composite), blending always targets the
// running composite, and intermediate composites live in scratch stores
// (never a full-frame in-memory buffer). The legacy UNORM16 checkpoint is
// applied only where the plan flags it. Final rows are converted to the
// output profile via outputCm and written to `destination`. Throws if a
// layer needs more image context than is supplied (no silent clipping).
void executeRenderPlan(const RenderPlan& plan, const GrainStack& stack,
                       const RasterStore& source, ImageWriter& destination,
                       const ColorManager& outputCm,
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
