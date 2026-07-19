// Pointillist / stipple rendering: rebuilds the image from discrete art
// marks — dots, polygons, or multi-segment line strokes — placed with
// tone-adaptive density (darker areas denser by default, like classic pen
// stipple). Feature set inspired by stippling tools such as "Pointillist";
// implemented natively on this engine's seam-free architecture.
//
// Marks are generated per fixed spatial cell from coordinate hashes, so
// placement is a pure function of position + seed (tile-invariant). Mark
// color samples the input image through the padded RGB context. The model
// outputs canvas-minus-image deltas: at opacity 1 with "add" blending the
// layer fully replaces the photo with the mark rendering; lower opacity
// blends the artwork back toward the photograph.
#pragma once
#include <string>

#include "grain/grain_model.h"

namespace grain {

enum class MarkType { Dot, Square, Polygon, Line };
// Primaries: each mark's RGB channels roll independently against the
// image color at the mark's center, so every mark is a pure RGB-cube
// corner (R/G/B/C/M/Y/black/white) and the local mixture of marks
// reconstructs the image — the placed-mark analog of the per-channel
// Hard Mix ("primaries") ink stipple mode.
enum class MarkColorMode { Image, Fixed, Jitter, Buckets, Primaries };

struct PointillistParams {
    MarkType markType = MarkType::Dot;
    // dots / polygons: radius in px; each mark's size is uniform in range
    float sizeMin = 1.5f;
    float sizeMax = 4.0f;
    int vertices = 5;         // polygon vertex count, 3..12
    float angleDeg = 0.0f;    // polygon rotation / line direction
    float angleRange = 180.0f; // random +- range around angleDeg
    // Shape distortion / stroke wobble: each mark draws its own warp
    // uniformly from [warpMin, warpMax].
    float warpMin = 0.0f;
    float warpMax = 0.0f;
    // line strokes
    float lengthMin = 8.0f;
    float lengthMax = 24.0f;
    int segments = 3;         // polyline segments per stroke, 1..8
    bool radial = false;      // direction radiates from image center
    // placement
    float spacingMin = 3.0f;  // px between marks at maximum density
    float spacingMax = 20.0f; // px at minimum density
    bool invertTone = false;  // default: darker image = denser marks
    int phases = 1;           // stacked passes, 1..4
    // color
    MarkColorMode colorMode = MarkColorMode::Image;
    float markColor[3] = {0.1f, 0.08f, 0.06f}; // Fixed mode ink
    float jitter = 0.15f;     // Jitter mode: hue/value variation 0..1
    // Buckets mode: mark hue snaps to discrete buckets (6 = the R/Y/G/C/B/M
    // set a B&W mixer layer responds to), saturation pushed up so the
    // buckets separate cleanly under per-hue tonal remapping.
    int buckets = 6;              // 3..12 hue buckets
    float bucketSaturation = 0.5f; // 0..1 saturation boost toward vivid
    float background[3] = {0.96f, 0.95f, 0.92f};
    bool overpaint = false;   // marks over the photo instead of background
    uint64_t seed = 1;
};

MarkType markTypeFromString(const std::string& s);
MarkColorMode markColorModeFromString(const std::string& s);

class Pointillist final : public GrainModel {
public:
    explicit Pointillist(PointillistParams p);
    int lumaMarginFor(int64_t imageWidth) const override;
    bool wantsColorContext() const override { return true; }
    void render(const RenderRegion& r, const float* lumaEnc,
                float* out) const override;

private:
    float maxExtent() const; // largest reach of any mark from its center
    PointillistParams p_;
    float cellSize_;
    float candidatesPerCell_;
};

} // namespace grain
