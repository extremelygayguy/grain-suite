// Tone adjustments in the gray working space: Photoshop-style levels and
// a PCHIP curve (the same engine primitives Grain Studio's editors use),
// composed into a single 65536-entry lookup — the adjustments are
// computed in float on the 16-bit domain, and the one quantize to 8 bits
// for screening happens at the end of the table.
#pragma once
#include <cstdint>
#include <vector>

#include "core/base_adjust.h"
#include "core/curve.h"

namespace grain::screen {

struct ToneParams {
    ChannelLevels levels; // defaults are an exact no-op
    Curve curve;          // empty = identity

    bool isIdentity() const {
        return levels.isIdentity() && curve.empty();
    }
};

// 16-bit encoded working gray in -> adjusted 8-bit out. Identity params
// yield the plain 16 -> 8 quantize.
std::vector<uint8_t> buildToneLut(const ToneParams& t);

} // namespace grain::screen
