// Typed parameter descriptors for every scalar control in Grain Studio.
//
// A ParameterSpec declares a control's stable ID, UI edit domain, the
// engine-supported preset domain, continuous/count semantics, display
// quantum (a decimal: 10^-quantumDecimals), base nudge (in quantum ticks),
// units and neutral default. It is pure data with no Qt dependency: the
// control widgets (later tasks) and preset canonicalisation read it instead
// of inferring precision from a widget's decimals argument.
//
// This declares metadata only. It does not change rendering mathematics and
// never rounds an imported value: values stay exact until an actual edit.
#pragma once
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace grain {

enum class ParamKind {
    Continuous, // real-valued; the engine consumes the fractional part
    Count,      // true integer (loop/sample/vertex count): quantum 1, never fractional
};

// Deliberate limits that are NOT bugs to auto-correct: a control value
// need not change the rendered output at every tick.
enum class Quantisation {
    None,
    DeliberatelyQuantised, // binary-disk support etc.: output steps at lattice distances
    QualityCapped,         // a floor/cap keeps a cost or quality bound
};

struct ParameterSpec {
    const char* model;   // layer type, or "layer" (common), "base", "export"
    const char* key;     // parameter key / path ("tint.r", "whiteBalance.temp")
    const char* variant; // mode qualifier (blur radius per algorithm) or ""
    const char* units;   // "px", "\xC2\xB0", "%", "\xC2\xB5m", "ISO" or ""
    ParamKind kind;
    double min, max;             // UI edit domain
    double engineMin, engineMax; // engine preset domain; NaN = same as UI
    double def;                  // neutral value the reset control restores
    int quantumDecimals;         // display quantum = 10^-quantumDecimals
    int64_t baseStepTicks;       // one Up/Down nudge, in quantum ticks (>= 1)
    Quantisation quantisation;

    std::string id() const; // "model.key" or "model.key[variant]"
    int64_t scale() const;  // 10^quantumDecimals
    bool isCount() const { return kind == ParamKind::Count; }
    int64_t minTicks() const;
    int64_t maxTicks() const;
    int64_t defaultTicks() const;
    double engineLo() const { return std::isnan(engineMin) ? min : engineMin; }
    double engineHi() const { return std::isnan(engineMax) ? max : engineMax; }
    bool inUiDomain(double v) const { return v >= min && v <= max; }
    bool inEngineDomain(double v) const { return v >= engineLo() && v <= engineHi(); }
};

// Every scalar control the editors expose (the sliderRow-based ones, plus
// export DPI). Seeds use the separate exact uint64 path (core/seed_util.h).
const std::vector<ParameterSpec>& parameterSpecs();
const ParameterSpec* findParameterSpec(std::string_view model,
                                       std::string_view key,
                                       std::string_view variant = {});
std::vector<const ParameterSpec*> parameterSpecsForModel(std::string_view model);

// Structural validity: finite ordered bounds representable on the quantum
// grid, default inside the UI domain, baseStepTicks >= 1, counts have
// quantum 1 and integral bounds/default, and an engine domain is either
// fully specified or fully absent and contains the UI domain. On failure
// `why` (if given) says which rule broke.
bool validateParameterSpec(const ParameterSpec& s, std::string* why = nullptr);

} // namespace grain
