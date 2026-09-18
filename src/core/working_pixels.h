// The encoded working domain shared by every execution path (streaming
// export, in-memory crop/preview, intermediate pass stores).
//
// Pixels are encoded-sRGB floats in [0,1]. An ICC source is converted into
// that domain once, at the source boundary, and back once, at the output
// boundary. Between chained passes ("lookVersion" checkpoints) samples make
// a 16-bit UNORM round trip in the *same* encoded domain — no profile
// transform, no linear-light step. These helpers hold those rules in one
// place so the paths can't drift apart; they are a behavior-preserving
// extraction, not a colour-math change.
#pragma once
#include <cstdint>
#include <span>

#include "core/color.h"

namespace grain {

// Source ICC -> encoded working domain (no-op for a profile-free source,
// which is already sRGB-encoded). Alpha is never transformed.
//
// Known limitation: linearToSrgb() clamps to [0,1], so a colour outside
// the sRGB gamut (negative or >1 linear components from a wide-gamut
// profile) is clipped here. applyGrain() skips this round trip entirely for
// a genuinely identity stack (isEffectiveIdentity); an enabled edit still
// uses this legacy bounded working gamut — extending it is a separate
// design decision.
void toWorkingEncoded(const ColorManager& cm, float* rows, int pixels,
                      int channels);

// Encoded working domain -> source ICC. Alpha is never transformed.
void fromWorkingEncoded(const ColorManager& cm, float* rows, int pixels,
                        int channels);

// The checkpoint rule, per sample: clamp to [0,1], multiply by 65535.0f,
// add 0.5f, convert to uint16. A NaN sample quantizes to 0 (the clamp
// alone would leave it to an undefined float-to-integer conversion);
// every non-NaN input is bit-identical to the pre-extraction expression.
uint16_t legacyWorkingQuantize(float v);

// Inverse: uint16 * (1.0f / 65535.0f), the float reciprocal.
inline float legacyWorkingDequantize(uint16_t q) {
    return q * (1.0f / 65535.0f);
}

// In-place checkpoint: every sample — colour and alpha alike — makes the
// quantize/dequantize round trip. Deliberately takes no ColorManager: a
// checkpoint never converts through a source profile.
void legacyWorkingCheckpoint(std::span<float> samples);

} // namespace grain
