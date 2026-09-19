// Base characteristics: per-pixel image adjustments applied to the input
// before any grain layer renders (the "develop" stage). All defaults are
// exact no-ops — when nothing is adjusted, pixels pass through bit-identical.
//
// Order of operations: white balance (linear) -> gamma -> master levels ->
// brightness (highlight-preserving) -> contrast -> highlights/shadows ->
// RGB curve -> per-channel
// levels -> per-channel curves -> luma curve -> saturation -> vibrancy.
// Clarity and halation are neighborhood effects and run as hidden layers
// ahead of the grain stack (see stack.cpp).
#pragma once
#include "core/curve.h"

namespace grain {

// Photoshop-style levels for one channel: input black/white, mid (gamma),
// output black/white. Defaults are an exact no-op.
struct ChannelLevels {
    float inBlack = 0.0f;
    float inWhite = 1.0f;
    float gamma = 1.0f; // mid handle; >1 lifts mids
    float outBlack = 0.0f;
    float outWhite = 1.0f;

    bool isIdentity() const {
        return inBlack == 0.0f && inWhite == 1.0f && gamma == 1.0f &&
               outBlack == 0.0f && outWhite == 1.0f;
    }
    float apply(float e) const;
};

struct BasePointOps {
    // White balance: temp warms (+) / cools (-), tint shifts magenta (+) /
    // green (-). Applied in linear light, luma-normalized.
    float temp = 0.0f;  // -1..1
    float tint = 0.0f;  // -1..1
    float gamma = 1.0f; // 0.2..3, midtone power curve
    ChannelLevels levels;      // master (RGB) levels
    ChannelLevels levelsCh[3]; // per-channel (R, G, B) levels
    // Brightness -1..1: positive lifts via 1-(1-e)^k so pure white is fixed
    // and highlights compress instead of clipping; negative darkens via e^k
    // preserving black.
    float brightness = 0.0f;
    float contrast = 0.0f;   // -1..1, s-curve around mid-gray
    float saturation = 0.0f; // -1..1
    float vibrancy = 0.0f;   // -1..1, protects already-saturated colors
    // Highlights / shadows recovery (Lightroom-style, -1..1). Highlights
    // negative recovers clipped/near-clipped highlights (pulls the upper
    // tones down to reveal roll-off detail); positive brightens them.
    // Shadows positive opens shadows. Endpoint-fixed bell weights keep
    // pure black and white pinned, so the ops never clip or invert.
    float highlights = 0.0f;
    float shadows = 0.0f;
    Curve curve;             // RGB curve, applied per channel; empty = identity
    Curve curveLuma;         // luminance curve (additive luma shift)
    Curve curveCh[3];        // per-channel curves

    bool isIdentity() const;

    // In place on interleaved encoded float rows; alpha untouched. Color
    // ops (WB, per-channel levels/curves, saturation, vibrancy) are skipped
    // for gray images; the luma curve applies to the gray value directly.
    void apply(float* rows, int pixelCount, int channels) const;
};

} // namespace grain
