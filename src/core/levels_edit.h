// Pure (Qt-free) Levels edit model shared by the Levels widget: authoritative
// normalized values plus keyed edits. Editing one field changes only that
// field; the input black/white pair keeps a minimum separation without ever
// leaving [0, 1] or producing an inverted clamp interval. Does not touch the
// ChannelLevels tone math (core/base_adjust).
#pragma once
#include <algorithm>
#include <cmath>

namespace grain {

constexpr double kLevelsMinInputGap = 0.02;
constexpr double kLevelsGammaMin = 0.10;
constexpr double kLevelsGammaEditMax = 5.0;    // editor range
constexpr double kLevelsGammaImportMax = 10.0; // engine domain (ChannelLevels)

struct LevelsValues {
    double inBlack = 0.0;
    double inWhite = 1.0;
    double gamma = 1.0; // mid handle
    double outBlack = 0.0;
    double outWhite = 1.0;
    bool isIdentity() const {
        return inBlack == 0.0 && inWhite == 1.0 && gamma == 1.0 &&
               outBlack == 0.0 && outWhite == 1.0;
    }
    bool operator==(const LevelsValues&) const = default;
};

enum class LevelsField { InBlack, InWhite, Gamma, OutBlack, OutWhite };

namespace levels_detail {
inline double clampUnit(double v, double fallback) {
    return std::isfinite(v) ? std::clamp(v, 0.0, 1.0) : fallback;
}
} // namespace levels_detail

// Input black: within [0, inWhite - gap]. The upper bound is floored at 0 so
// a degenerate imported pair can never invert the std::clamp interval.
inline double clampInBlack(double proposed, double inWhite) {
    const double hi = std::max(0.0, inWhite - kLevelsMinInputGap);
    return std::clamp(levels_detail::clampUnit(proposed, 0.0), 0.0, hi);
}

// Input white: within [inBlack + gap, 1], lower bound capped at 1.
inline double clampInWhite(double proposed, double inBlack) {
    const double lo = std::min(1.0, inBlack + kLevelsMinInputGap);
    return std::clamp(levels_detail::clampUnit(proposed, 1.0), lo, 1.0);
}

// Validates imported values: non-finite -> identity default, endpoints
// clamped to [0, 1], gamma to the engine domain. Valid values (including
// ones finer than the 8-bit display) pass through bit-for-bit; the input
// pair's separation is NOT re-imposed until one of the pair is edited.
inline LevelsValues sanitizeLevels(LevelsValues v) {
    v.inBlack = levels_detail::clampUnit(v.inBlack, 0.0);
    v.inWhite = levels_detail::clampUnit(v.inWhite, 1.0);
    v.outBlack = levels_detail::clampUnit(v.outBlack, 0.0);
    v.outWhite = levels_detail::clampUnit(v.outWhite, 1.0);
    v.gamma = std::isfinite(v.gamma)
                  ? std::clamp(v.gamma, kLevelsGammaMin, kLevelsGammaImportMax)
                  : 1.0;
    return v;
}

// One keyed edit: only `field` (with its paired-bound correction) changes;
// every other component is returned bit-for-bit. Output black/white are
// independent (reversal is allowed, matching the engine).
inline LevelsValues editLevel(LevelsValues cur, LevelsField field,
                              double proposed) {
    switch (field) {
    case LevelsField::InBlack:
        cur.inBlack = clampInBlack(proposed, cur.inWhite);
        break;
    case LevelsField::InWhite:
        cur.inWhite = clampInWhite(proposed, cur.inBlack);
        break;
    case LevelsField::Gamma:
        cur.gamma = std::isfinite(proposed)
                        ? std::clamp(proposed, kLevelsGammaMin,
                                     kLevelsGammaEditMax)
                        : cur.gamma;
        break;
    case LevelsField::OutBlack:
        cur.outBlack = levels_detail::clampUnit(proposed, cur.outBlack);
        break;
    case LevelsField::OutWhite:
        cur.outWhite = levels_detail::clampUnit(proposed, cur.outWhite);
        break;
    }
    return cur;
}

} // namespace grain
