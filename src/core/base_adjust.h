// Base characteristics: per-pixel image adjustments applied to the input
// before any grain layer renders (the "develop" stage). All defaults are
// exact no-ops — when nothing is adjusted, pixels pass through bit-identical.
//
// Order of operations: white balance (linear) -> gamma -> master levels ->
// brightness (highlight-preserving) -> contrast -> highlights/shadows ->
// HDR toning (highlight recovery / shadow lift / white / black) ->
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
    // Capture One-style HDR toning, applied per channel after the
    // highlights/shadows bells, before the RGB curve, in the fixed order
    // f_White(f_Black(f_Shadow(f_Highlight(e)))). Strong C1-magnitude
    // curves; all zero is an exact no-op. Highlight/Shadow are one-sided
    // recovery/lift (naturally identity at 0); White/Black reshape the
    // endpoints with a soft shoulder/toe and are blended toward identity by
    // the slider magnitude so 0 is bit-exact and there is no jump off zero.
    // Applied per channel (like the bells): recovered highlights desaturate
    // slightly vs a luminance-only variant — consistent with the bells.
    float hdrHighlight = 0.0f; // -1..1: positive recovery, negative highlight brightening
    float hdrShadow = 0.0f;    // -1..1: positive shadow lift, negative shadow darkening
    float hdrWhite = 0.0f;     // -1..1 white point: gain + soft shoulder
    float hdrBlack = 0.0f;     // -1..1 black point: offset + soft toe
    Curve curve;             // RGB curve, applied per channel; empty = identity
    Curve curveLuma;         // luminance curve (additive luma shift)
    Curve curveCh[3];        // per-channel curves

    // Look version. 1 (default) runs the legacy interleaved apply() body, so
    // every existing preset and golden render reproduces bit-for-bit. 2+
    // runs the reordered contiguous stages below (Tone -> Levels -> Curves
    // -> Finish), which give each histogram editor a clean "image entering
    // this stage" backdrop. New GUI sessions write 2.
    int lookVersion = 1;

    // Contiguous stages for lookVersion >= 2. Tone = WB, gamma, brightness,
    // contrast, highlights/shadows, HDR. Levels = master + per-channel
    // levels. Curves = RGB + per-channel + luma curves. Finish =
    // saturation + vibrancy. All runs the four in order in one pass.
    enum class BaseStage { Tone, Levels, Curves, Finish, All };

    bool isIdentity() const;

    // In place on interleaved encoded float rows; alpha untouched. Color
    // ops (WB, per-channel levels/curves, saturation, vibrancy) are skipped
    // for gray images; the luma curve applies to the gray value directly.
    // Dispatches on lookVersion.
    void apply(float* rows, int pixelCount, int channels) const;

    // Runs a single reordered stage (or All) over the buffer. Used for the
    // lookVersion>=2 render path (All) and for building the chained live
    // histograms, which snapshot the proxy between stages.
    void applyStage(float* rows, int pixelCount, int channels,
                    BaseStage stage) const;
};

} // namespace grain
