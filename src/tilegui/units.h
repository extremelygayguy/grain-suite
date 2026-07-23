// Display-unit table shared by the tile GUI: the control-panel number
// fields (tile_window) and the viewport edge rulers (poster_viewport) both
// convert engine millimetres to the user's display unit here, so the two
// can never drift out of sync (they used to keep independent copies of the
// /10, /25.4, /304.8 factors and the mm/cm/in/ft suffixes).
//
// The engine is millimetres everywhere; the UI converts only at the edge.
#pragma once
#include <QString>

namespace grain {

enum class Unit { Mm, Cm, InchDecimal, FeetDecimal, InchFraction };
inline constexpr int kUnitCount = 5;

inline double mmToUnit(double mm, Unit u) {
    switch (u) {
    case Unit::Mm: return mm;
    case Unit::Cm: return mm / 10.0;
    case Unit::InchDecimal:
    case Unit::InchFraction: return mm / 25.4;
    case Unit::FeetDecimal: return mm / 304.8;
    }
    return mm;
}

inline double unitToMm(double v, Unit u) {
    switch (u) {
    case Unit::Mm: return v;
    case Unit::Cm: return v * 10.0;
    case Unit::InchDecimal:
    case Unit::InchFraction: return v * 25.4;
    case Unit::FeetDecimal: return v * 304.8;
    }
    return v;
}

// Spinbox suffix, with the leading space the fields want (" mm"); rulers use
// .trimmed() for the corner badge.
inline QString unitSuffix(Unit u) {
    switch (u) {
    case Unit::Mm: return QStringLiteral(" mm");
    case Unit::Cm: return QStringLiteral(" cm");
    case Unit::InchDecimal:
    case Unit::InchFraction: return QStringLiteral(" in");
    case Unit::FeetDecimal: return QStringLiteral(" ft");
    }
    return {};
}

inline int unitDecimals(Unit u) {
    switch (u) {
    case Unit::Mm: return 1;
    case Unit::Cm: return 2;
    case Unit::InchDecimal: return 3;
    case Unit::FeetDecimal: return 4;
    case Unit::InchFraction: return 4; // internal; text is fractional
    }
    return 2;
}

} // namespace grain
