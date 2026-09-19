// Pure (Qt-free) Blend If threshold ordering: blackLo <= blackHi <= whiteLo
// <= whiteHi, all in [0, 1]. Dragging a handle pushes its neighbours in BOTH
// directions, so every drag leaves a fully ordered ramp. Does not touch the
// Blend If transfer function (core/pipeline.cpp blendIfRamp).
#pragma once
#include <algorithm>
#include <array>
#include <cmath>

namespace grain {

using BlendIfRamp = std::array<float, 4>;

// Moves handle `idx` to `target` (clamped to [0, 1]; a non-finite target
// leaves the ramp unchanged) and pushes neighbours: left of the dragged
// handle each value becomes min(itself, its right neighbour); right of it,
// max(itself, its left neighbour). An out-of-range idx is a no-op.
inline BlendIfRamp moveBlendIfHandle(BlendIfRamp v, int idx, float target) {
    if (idx < 0 || idx > 3 || !std::isfinite(target)) return v;
    const size_t k = static_cast<size_t>(idx);
    v[k] = std::clamp(target, 0.0f, 1.0f);
    for (size_t i = k; i-- > 0;) v[i] = std::min(v[i], v[i + 1]);
    for (size_t i = k + 1; i < 4; ++i) v[i] = std::max(v[i], v[i - 1]);
    return v;
}

// Validates an imported ramp: non-finite entries fall back to the identity
// ramp {0, 0, 1, 1}, values are clamped to [0, 1], and ordering is repaired
// with a running maximum. An already ordered ramp is returned unchanged.
inline BlendIfRamp sanitizeBlendIf(BlendIfRamp v) {
    constexpr BlendIfRamp kIdentity = {0.0f, 0.0f, 1.0f, 1.0f};
    for (size_t i = 0; i < 4; ++i)
        v[i] = std::isfinite(v[i]) ? std::clamp(v[i], 0.0f, 1.0f) : kIdentity[i];
    for (size_t i = 1; i < 4; ++i) v[i] = std::max(v[i], v[i - 1]);
    return v;
}

} // namespace grain
