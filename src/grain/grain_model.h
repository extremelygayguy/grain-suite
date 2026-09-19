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
};

} // namespace grain
