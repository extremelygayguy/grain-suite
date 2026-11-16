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
//
// Two independent things live here and must not be conflated:
//  - the UNORM16 checkpoint (quantize/dequantize/legacyWorkingCheckpoint):
//    a storage-precision round trip applied to *every* sample, colour and
//    alpha alike. It never touches a ColorManager.
//  - the ICC boundary (toWorkingEncoded/fromWorkingEncoded): the source /
//    output profile conversion, called only at the real input (first read)
//    and real output (last write). Alpha is never profile-transformed.
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>

#include "core/color.h"

namespace grain {

// One sample -> UNORM16: clamp to [0,1], multiply by 65535.0f, add 0.5f,
// convert to uint16. For every non-NaN input this is bit-identical to the
// rule the pipeline used before the extraction.
//
// The one deliberate semantic deviation: a NaN sample quantizes to 0. The
// old expression left NaN to an undefined float-to-integer conversion (and
// passed it through unchanged in the crop path); mapping it to 0 makes the
// result defined and identical on every path.
inline uint16_t quantizeWorkingSample(float v) {
    const float c = v > 0.0f ? (v < 1.0f ? v : 1.0f) : 0.0f;
    return static_cast<uint16_t>(c * 65535.0f + 0.5f);
}

// UNORM16 -> float, by the float reciprocal.
inline float dequantizeWorkingSample(uint16_t q) {
    return q * (1.0f / 65535.0f);
}

// Row forms of the two functions above; the result is exactly what applying
// the per-sample function to each element in turn would give.
void quantizeWorkingRow(const float* src, uint16_t* dst, size_t n);
void dequantizeWorkingRow(const uint16_t* src, float* dst, size_t n);

// In-place checkpoint: every sample — colour and alpha alike — makes the
// quantize/dequantize round trip. Deliberately takes no ColorManager: a
// checkpoint never converts through a source profile.
void legacyWorkingCheckpoint(std::span<float> samples);

// Source ICC -> encoded working domain (no-op for a profile-free source,
// which is already sRGB-encoded). Alpha is never transformed. On macOS,
// large buffers use disjoint pixel slices on the system worker pool; the
// caller waits for every slice, and the pixel math is unchanged.
//
// Known limitation: linearToSrgb() clamps to [0,1], so a colour outside
// the sRGB gamut (negative or >1 linear components from a wide-gamut
// profile) is clipped here. applyGrain() skips this round trip entirely for
// a genuinely identity stack (isEffectiveIdentity in core/stack.h, Task 8);
// an enabled edit still uses this legacy bounded working gamut — extending
// it is a separate design decision.
void toWorkingEncoded(const ColorManager& cm, float* rows, int pixels,
                      int channels);

// Encoded working domain -> source ICC. Alpha is never transformed. A
// no-op when cm is not using an ICC transform.
void fromWorkingEncoded(const ColorManager& cm, float* rows, int pixels,
                        int channels);

} // namespace grain
