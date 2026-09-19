// Interface implemented by every grain generator.
//
// Models render signed, zero-mean grain for an arbitrary region given its
// global pixel coordinates. All randomness must derive from coordinate
// hashes of the layer seed so that the field is a pure function of position:
// any tiling of the image produces bit-identical output (no seams).
#pragma once
#include <cstdint>
#include <functional>
#include <memory>

#include "core/raster_store.h"

namespace grain {

struct RenderRegion {
    int64_t x0 = 0; // global coordinates of the region's top-left pixel
    int64_t y0 = 0;
    int width = 0;
    int height = 0;
    int64_t imageWidth = 0; // full image dimensions, for size-relative params
    int64_t imageHeight = 0;
    // Luma plane layout (see GrainModel::render). For margin models the
    // plane is padded by lumaMargin pixels on every side.
    int lumaMargin = 0;
    int lumaStride = 0; // row stride of lumaEnc; width when margin is 0
    // Padded RGB context of the input image (3 interleaved floats per
    // pixel, same margin/stride semantics as lumaEnc): supplied when the
    // model returns wantsColorContext(). Gray sources replicate their
    // value across R=G=B. Null otherwise.
    const float* colorCtx = nullptr;
    // True only on the GUI's decimated draft renders: models MAY use a
    // faster approximate path (e.g. a GPU fp32 solve). Refines, bakes,
    // exports and the CLI never set this — those stay bit-exact.
    bool draft = false;
    // Raster scale of a draft render relative to full resolution
    // (1/step; 1 = full). Models whose parameters are in FULL-RES pixels
    // (voronoi spacing, dot radii) multiply them by this on drafts so a
    // decimated draft depicts the same structure the exact render will.
    float renderScale = 1.0f;
    // Drafts render on a coarse lattice (imageWidth/imageHeight), while
    // physical-size models still need the exact full-resolution source size.
    // Zero means the raster and source dimensions are identical.
    int64_t sourceImageWidth = 0;
    int64_t sourceImageHeight = 0;
    int64_t physicalWidth() const {
        return sourceImageWidth > 0 ? sourceImageWidth : imageWidth;
    }
    int64_t physicalHeight() const {
        return sourceImageHeight > 0 ? sourceImageHeight : imageHeight;
    }
};

// Bounded-state knobs for a whole-image solve (see
// grain/voronoi_state_store.h for the storage contract).
struct GlobalSolveOptions {
    int pageEdge = 16;                          // state-store cells per page side
    uint64_t cacheBytesPerPlane = 32ull << 20;  // resident cache per plane
    int threads = 0;                            // sweep workers; 0 = hardware
    // Scratch-file factory for the solved state; null = TempFileBackend in
    // the system temp dir (tests inject the fake in-memory backend).
    std::function<std::unique_ptr<RasterStoreBackend>()> scratchBackend;
};
struct GlobalSolveEstimate {
    uint64_t scratchBytes = 0;   // scratch disk for the solved state
    uint64_t residentBytes = 0;  // bounded resident memory while solving
};
// Opaque solved state a model rasterises tiles from. Owned by the executor
// for exactly one execution: never cached across renders, so no stale
// solution can outlive its source (cross-execution caching waits for the
// document-snapshot identity of a later task).
class GlobalSolution {
public:
    virtual ~GlobalSolution() = default;
};

// Random-access encoded-pixel plane for global solves. Coordinates are
// image pixels; reads outside the image edge-clamp (clamping happens only
// at true image edges, never at tile or page boundaries).
class ImagePlaneSource {
public:
    virtual ~ImagePlaneSource() = default;
    virtual int64_t width() const = 0;
    virtual int64_t height() const = 0;
    virtual int channels() const = 0;
    // Row-major, channels()-interleaved floats, w*h pixels.
    virtual void readRect(int64_t x, int64_t y, int64_t w, int64_t h,
                          float* dst) = 0;
};

class GrainModel {
public:
    virtual ~GrainModel() = default;
    // Upper bound of the scratch/resident cost of solveGlobal() on a W×H
    // image. Pure arithmetic; allocates nothing.
    virtual GlobalSolveEstimate
    estimateGlobalSolve(int64_t /*w*/, int64_t /*h*/,
                        const GlobalSolveOptions& /*opt*/) const {
        return {};
    }
    // Solve once over the whole context image. Runs the REQUESTED iteration
    // count (never reduced); throws ContextBudgetError before solving when
    // the bounded cost exceeds the execution budget.
    virtual std::shared_ptr<GlobalSolution>
    solveGlobal(ImagePlaneSource& /*plane*/, int64_t /*w*/, int64_t /*h*/,
                int /*channels*/,
                const GlobalSolveOptions& /*opt*/) const {
        return nullptr;
    }
    // Neighborhood models (e.g. halation's highlight blur) return the
    // padding they need around the region, in region pixels. The pipeline
    // supplies edge-clamped luma of the model's selected context image (the
    // post-base original or the running composite, as the render plan says)
    // padded by AT LEAST this margin on every side — never less: a request
    // is honoured in full or the render is refused before it starts
    // (core/resource_limits.h). RenderRegion::lumaMargin can exceed the
    // declared value when another model in the same pass declares more.
    // Margin-0 models receive an unpadded luma tile of the same selected
    // context, not of whatever the composite happens to be.
    virtual int lumaMarginFor(int64_t /*imageWidth*/) const { return 0; }

    // Models that sample the input image's *color* (e.g. pointillist marks
    // picking up paint from the photo) return true; the pipeline then fills
    // RenderRegion::colorCtx. Only honored for models with a luma margin.
    virtual bool wantsColorContext() const { return false; }

    // lumaEnc: encoded (display-gamma) luma. Margin 0: width*height values,
    // stride = width. Margin m: lumaEnc points at the padded plane's top
    // left, i.e. pixel (x0-m, y0-m); the sample for region pixel (x, y) is
    // lumaEnc[(y+m)*lumaStride + (x+m)].
    // out: width*height*3 signed grain values (RGB order). Models writing
    // monochrome grain replicate across the three channels.
    virtual void render(const RenderRegion& r, const float* lumaEnc,
                        float* out) const = 0;

    // ---- optional whole-image (global) solve --------------------------
    // Models whose exact result is a fixed global field (Voronoi
    // relaxation) opt in: the plan executor solves them ONCE per execution
    // over the whole context image, then rasterises tiles from the solved
    // state. Drafts, the crop preview path and the grain plate never use
    // this — they keep render(). Defaults keep every other model on the
    // per-tile path with zero changes.
    virtual bool needsGlobalSolve() const { return false; }
    // Rasterises one tile from a solution produced by solveGlobal() for
    // THIS model (same parameters, seed and dimensions; implementations
    // must verify that and throw std::logic_error otherwise). Same output
    // contract as render().
    virtual void renderFromSolution(const GlobalSolution& sol,
                                    const RenderRegion& r,
                                    const float* lumaEnc,
                                    float* out) const {
        (void)sol;
        render(r, lumaEnc, out);
    }
};

} // namespace grain
