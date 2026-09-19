// Interface implemented by every grain generator.
//
// Models render signed, zero-mean grain for an arbitrary region given its
// global pixel coordinates. All randomness must derive from coordinate
// hashes of the layer seed so that the field is a pure function of position:
// any tiling of the image produces bit-identical output (no seams).
#pragma once
#include <cstdint>
#include <memory>
#include <stdexcept>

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
};

// Whole-image luma access for models that solve globally. Coordinates are
// image pixels; anything outside the image reads the nearest edge pixel
// (clamping happens only at true image edges). Not required to be
// thread-safe: a global solve runs on one thread before tile workers start.
class LumaSource {
public:
    virtual ~LumaSource() = default;
    virtual float luma(int64_t x, int64_t y) const = 0;
    virtual void lumaRow(int64_t y, int64_t x0, int n, float* out) const {
        for (int i = 0; i < n; ++i) out[i] = luma(x0 + i, y);
    }
};

// Bounded-state knobs for a global solve (see voronoi_state_store.h).
struct GlobalSolveOptions {
    int pageEdge = 16;                         // cells per state page side
    uint64_t cacheBytesPerPlane = 32ull << 20; // resident cache per plane
    int threads = 0;                           // sweep workers; 0 = hardware
};
struct GlobalSolveEstimate {
    uint64_t scratchBytes = 0;  // scratch disk for the solved state
    uint64_t residentBytes = 0; // bounded resident memory while solving
};
// Opaque solved state a model rasterises tiles from.
class GlobalSolution {
public:
    virtual ~GlobalSolution() = default;
};

class GrainModel {
public:
    virtual ~GrainModel() = default;

    // Neighborhood models (e.g. halation's highlight blur) return the
    // padding they need around the region, in region pixels. The pipeline
    // supplies at least that much edge-clamped luma of the model's selected
    // image context (never a silently clipped window) or refuses to render.
    // The value must be non-negative. Clamping happens only at true image
    // edges, never at an internal tile boundary.
    virtual int lumaMarginFor(int64_t /*imageWidth*/) const { return 0; }

    // Extra per-worker working memory (bytes) this model allocates while
    // rendering a region of up to width x height, beyond the tile output
    // and luma buffers the pipeline owns. Used only by resource preflight.
    virtual uint64_t workspaceBytes(int /*width*/, int /*height*/) const { return 0; }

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

    // ---- Exact global execution (optional) --------------------------------
    // Models with an iterative whole-image state (Voronoi stipple) solve it
    // once per (context image, dimensions) and then rasterise any tile from
    // the solved state, so output is independent of tile shape and order.
    // The render-plan executor uses these instead of render(); render()
    // remains the region-local path (GUI crop, plate, draft).
    virtual bool hasGlobalSolve() const { return false; }
    // Context padding the rasteriser needs around a tile (colour context
    // only; the solve itself reads the whole image through LumaSource).
    virtual int rasterMarginFor(int64_t imageWidth) const { return lumaMarginFor(imageWidth); }
    virtual GlobalSolveEstimate estimateGlobalSolve(int64_t /*imageWidth*/,
                                                    int64_t /*imageHeight*/,
                                                    const GlobalSolveOptions&) const {
        return {};
    }
    virtual std::shared_ptr<const GlobalSolution> solveGlobal(
        const LumaSource&, int64_t /*imageWidth*/, int64_t /*imageHeight*/,
        const GlobalSolveOptions&) const {
        throw std::logic_error("model has no global solve");
    }
    virtual void renderFromSolution(const RenderRegion&, const GlobalSolution&,
                                    float* /*out*/) const {
        throw std::logic_error("model has no global solve");
    }
};

} // namespace grain
