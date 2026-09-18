// Interface implemented by every grain generator.
//
// Models render signed, zero-mean grain for an arbitrary region given its
// global pixel coordinates. All randomness must derive from coordinate
// hashes of the layer seed so that the field is a pure function of position:
// any tiling of the image produces bit-identical output (no seams).
#pragma once
#include <cstdint>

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
};

} // namespace grain
