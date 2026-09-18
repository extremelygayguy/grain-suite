// Drift-free numeric parsing, snapping and nudging on an exact decimal tick
// grid, independent of Qt and of binary floating-point accumulation.
//
// A value is an integer number of ticks; one tick is 10^-quantumDecimals.
// The grid origin is zero (not the control minimum). Conversion to double
// happens only at the UI/engine boundary (ticksToValue).
//
// Policies (documented, tested):
//  * rounding: nearest tick, ties AWAY from zero, applied on the exact
//    decimal text (a double is first written as its shortest round-trip
//    decimal, so 0.0005 at 3 decimals is the tie 0.5 tick and rounds to 1);
//  * out-of-range finite input clamps to [min, max]; text that overflows
//    int64 ticks, is empty, has trailing junk, or is nan/inf is REJECTED;
//  * locale: exactly one decimal separator character is accepted (passed
//    explicitly, default '.'); the other of '.'/',' is invalid, so mixed
//    "1,000.5" style input and thousands separators are rejected;
//  * counts (ParamKind::Count) never gain fractional values.
#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "core/parameter_spec.h"

namespace grain {

// 10^n for n in [0, 15].
int64_t pow10i(int n);

// Exact decimal text -> ticks (no clamping). Grammar: optional surrounding
// ASCII spaces, optional sign, digits with at most one `decimalSep`, at
// least one digit. nullopt on any other character, empty text, or overflow.
std::optional<int64_t> decimalToTicks(std::string_view text, int quantumDecimals,
                                      char decimalSep = '.');

// A committed edit: decimalToTicks, then clamp to the spec's UI domain.
std::optional<int64_t> parseCommittedNumber(std::string_view text,
                                            const ParameterSpec& spec,
                                            char decimalSep = '.');

// Nearest tick of `value` (clamped to the UI domain); nullopt if non-finite.
std::optional<int64_t> snapToTicks(double value, const ParameterSpec& spec);

// One Up (direction > 0) or Down (< 0) nudge landing on the next/previous
// multiple of the step (grid origin zero), clamped to the UI domain.
// Step = baseStepTicks; Shift = x10; Option = /10 only if that is an exact
// integral number of ticks and the parameter is not a Count; Shift+Option
// cancel. Overflow saturates and clamps.
int64_t nudgeTicks(int64_t current, int direction, bool shift, bool option,
                   const ParameterSpec& spec);

// Ticks -> text with exactly quantumDecimals decimals.
std::string formatTicks(int64_t ticks, const ParameterSpec& spec,
                        char decimalSep = '.');

// Boundary conversion (correctly rounded division; exact for on-grid values).
double ticksToValue(int64_t ticks, const ParameterSpec& spec);

// True if `value` is exactly a grid value of the spec.
bool isOnGrid(double value, const ParameterSpec& spec);

// Text to show for an existing value WITHOUT rounding it: the grid format
// when on the grid, otherwise the shortest round-trip decimal (an imported
// 0.123456 shows as "0.123456", never re-quantised to "0.123").
std::string formatValue(double value, const ParameterSpec& spec,
                        char decimalSep = '.');

} // namespace grain
