// The working-space checkpoint rule shared by every place that stores or
// re-reads encoded pixels between rendering stages: crop rendering
// (renderStackOnCrop), the streaming multi-pass MemStore ping-pong, and
// (starting with the render-plan executor in a later task) any new
// out-of-core intermediate storage. This header changes nothing about that
// rule — it only gives it one implementation instead of three duplicated
// ones, so a future executor can share it instead of re-deriving it.
//
// Two independent things live here, and they must not be conflated:
//  - legacyWorkingCheckpoint: the UNORM16 storage-precision round trip
//    applied at every intermediate pass boundary. No ColorManager. Applies
//    uniformly to every sample in the span, including alpha — alpha is
//    never colour-managed, so it gets exactly the same quantization as
//    everything else, never a separate "leave it alone" special case.
//  - toWorkingEncoded/fromWorkingEncoded: the *ICC boundary* conversion
//    between a source/output profile's encoding and this application's
//    encoded-sRGB working space. A no-op when the ColorManager isn't using
//    an ICC transform. Only ever called at the real input (first read) and
//    real output (last write); intermediate passes must not call these.
#pragma once
#include <cstdint>
#include <span>

#include "core/color.h"

namespace grain {

// The exact current rule: clamp to [0,1], scale by 65535, round-half-up,
// truncate to uint16. Both the byte-backed MemStore path and the in-place
// float round-trip below are built from this single pair of functions, so
// they cannot silently drift apart.
uint16_t quantizeWorkingSample(float v);
float dequantizeWorkingSample(uint16_t v);

// In-place round trip of every sample in `pixels` through the UNORM16
// checkpoint above (colour and alpha alike). This is the storage-precision
// boundary a non-final render pass crosses; it is not a colour-profile
// conversion and takes no ColorManager.
void legacyWorkingCheckpoint(std::span<float> pixels);

// ICC boundary helpers, extracted verbatim from their previous
// file-local (anonymous-namespace) definitions in core/pipeline.cpp.
// toWorkingEncoded: freshly-decoded source rows -> encoded working space.
// fromWorkingEncoded: encoded working space -> the output profile's rows.
// Both no-op when cm.usingIcc() is false (profile-free input/output is
// already sRGB-encoded working data).
void toWorkingEncoded(const ColorManager& cm, float* rows, int pixels, int channels);
void fromWorkingEncoded(const ColorManager& cm, float* rows, int pixels, int channels);

} // namespace grain
