// How an edited control value is written into a layer's JSON parameters:
// counts as JSON integers, everything else as a JSON number (double). One
// shared rule for every descriptor-driven control (gui/numeric_control).
#pragma once
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>

#include <nlohmann/json.hpp>

#include "core/parameter_spec.h"

namespace grain {

inline nlohmann::json parameterJsonValue(const ParameterSpec& spec, double value) {
    if (spec.isCount()) return static_cast<int64_t>(std::llround(value));
    return value;
}

// An engine float default as the decimal a person would write: 2.2f is
// 2.2000000477 as a double, but its shortest round-trip form is "2.2", which
// sits on a control's tick grid. Used for defaults that come from engine
// floats (e.g. a film stock's grain size), never for stored/imported values.
inline double floatAsDecimal(float f) {
    char buf[64];
    auto res = std::to_chars(buf, buf + sizeof(buf), f);
    return std::strtod(std::string(buf, res.ptr).c_str(), nullptr);
}

} // namespace grain
