// Grain stack: ordered list of grain layers, loadable from JSON presets.
#pragma once
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/base_adjust.h"
#include "core/blend.h"
#include "grain/grain_model.h"

namespace grain {

// Adjustment layers transform the running composite per pixel (encoded
// RGB in place) instead of generating grain — e.g. the Black & White
// mixer. A GrainLayer carries either a model or an adjustment.
struct PixelAdjustment {
    virtual ~PixelAdjustment() = default;
    virtual void apply(float* rgb) const = 0;
    // Colour-only adjustments remain explicitly disabled for one-channel
    // input. Scalar-safe adjustments opt in and implement applyMonochrome;
    // this avoids fabricating RGB and silently discarding colour output.
    virtual bool supportsMonochrome() const { return false; }
    virtual void applyMonochrome(float& /*gray*/) const {
        throw std::logic_error(
            "adjustment does not support one-channel input");
    }
};

struct GrainLayer {
    std::string type;
    std::shared_ptr<const GrainModel> model;
    std::shared_ptr<const PixelAdjustment> adjustment;
    float opacity = 1.0f;
    BlendMode blendMode = BlendMode::Add;
    bool enabled = true;
    // Grain response: weight = shadows + (highlights - shadows) * luma,
    // applied to the layer's output at composite time. Both 1 = uniform.
    float shadowGrain = 1.0f;
    float highlightGrain = 1.0f;
    // Per-channel grain gains (e.g. blue-layer-heavy stocks).
    float channelGain[3] = {1.0f, 1.0f, 1.0f};
    // Blend If (Photoshop-style): the layer's contribution is gated by
    // two tonal ramps with linear feathering — one on the layer's own
    // result value ("this"), one on the composite beneath ("underlying").
    // Handles are blackLo, blackHi, whiteLo, whiteHi in 0..1; defaults are
    // an exact no-op.
    float blendIfThis[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    float blendIfUnder[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    bool blendIfActive() const {
        return blendIfThis[0] != 0.0f || blendIfThis[1] != 0.0f ||
               blendIfThis[2] != 1.0f || blendIfThis[3] != 1.0f ||
               blendIfUnder[0] != 0.0f || blendIfUnder[1] != 0.0f ||
               blendIfUnder[2] != 1.0f || blendIfUnder[3] != 1.0f;
    }
    // Signal routing: false = the layer's image context is the ORIGINAL
    // (post-base) image — parallel tap, deltas sum into the chain. true =
    // everything below is materialized first and becomes this layer's
    // input — serial chaining (stipple the stipple).
    bool fromComposite = false;
};

struct GrainStack {
    std::string name;
    // Base characteristics: point ops applied to the image before any layer
    // renders. Neighborhood base effects (clarity, halation) are parsed
    // into hidden layers at the front of `layers`.
    BasePointOps pointOps;
    std::vector<GrainLayer> layers;
};

// True when running this stack cannot change a single sample: the base
// point ops are the exact identity and every layer is either disabled or
// has non-positive opacity (the same skip condition the pipeline itself
// applies before touching a layer). Deliberately conservative — any
// enabled, positive-opacity layer counts as non-identity even if its
// effect happens to be a mathematical no-op, so a false negative merely
// costs the normal processing path, never a wrong result.
//
// Limitation: an *enabled* edit still runs through the legacy bounded
// working gamut (source -> linear -> clamped encoded sRGB and back), so
// wide-gamut ICC pixels can clip there. Only a genuinely identity stack
// bypasses that round trip; extending the working space is a separate
// design decision, not part of this predicate.
inline bool isEffectiveIdentity(const GrainStack& stack) {
    if (!stack.pointOps.isIdentity()) return false;
    for (const GrainLayer& layer : stack.layers)
        if (layer.enabled && layer.opacity > 0.0f) return false;
    return true;
}

// Parses the preset JSON schema:
// { "name": ..., "grainLayers": [ { "type": "filmGrain"|"stochastic"|
//   "spectral", "parameters": {...}, "opacity": 0..1, "blendMode": ...,
//   "enabled": true } ] }
// Throws std::runtime_error with a descriptive message on invalid input.
GrainStack loadStackFromJson(const std::string& jsonText);
GrainStack loadStackFromFile(const std::string& path);

// The one canonical tone-curve point parser: accepts both the pair [x, y]
// and object {x, y} forms. Shared by the engine (base curve parsing) and
// the GUI curve editor so both read exactly the same preset data the same
// way. Throws std::runtime_error if fewer than two points parse.
Curve curveFromJson(const nlohmann::json& j);

} // namespace grain
