#include "core/parameter_spec.h"

#include <algorithm>

#include "core/numeric_edit.h"

namespace grain {

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr const char* kDeg = "\xC2\xB0";
constexpr const char* kUm = "\xC2\xB5m";

// Fluent builder so the table below reads as data. Continuous fields keep
// the UI's existing base nudge and gain one finer decimal tick for Option:
// a control that nudged by 0.01 has quantum 0.001 and base step 10 ticks; a
// float shown as an integer nudged by 1 has quantum 0.1 and base step 10.
struct S {
    ParameterSpec s;
    S(const char* model, const char* key, ParamKind kind, double min, double max,
      double def, int decimals, int64_t step)
        : s{model, key, "", "", kind, min, max, kNaN, kNaN, def, decimals, step,
            Quantisation::None} {}
    S& units(const char* u) { s.units = u; return *this; }
    S& variant(const char* v) { s.variant = v; return *this; }
    S& engine(double lo, double hi) { s.engineMin = lo; s.engineMax = hi; return *this; }
    S& quantised(Quantisation q) { s.quantisation = q; return *this; }
    operator ParameterSpec() const { return s; }
};

// Continuous, nudged by 0.01 in the UI today (sliderRow decimals 1 or 2).
S C2(const char* m, const char* k, double lo, double hi, double def) {
    return S(m, k, ParamKind::Continuous, lo, hi, def, 3, 10);
}
// Continuous, nudged by 0.001 today (sliderRow decimals 3).
S C3(const char* m, const char* k, double lo, double hi, double def) {
    return S(m, k, ParamKind::Continuous, lo, hi, def, 4, 10);
}
// Continuous float the UI shows as a whole number, nudged by 1 today.
S C0(const char* m, const char* k, double lo, double hi, double def) {
    return S(m, k, ParamKind::Continuous, lo, hi, def, 1, 10);
}
// True integer count: quantum 1, never fractional.
S N(const char* m, const char* k, double lo, double hi, double def) {
    return S(m, k, ParamKind::Count, lo, hi, def, 0, 1);
}

std::vector<ParameterSpec> buildTable() {
    using Q = Quantisation;
    std::vector<ParameterSpec> t;
    auto add = [&](const S& s) { t.push_back(s); };

    // --- filmGrain (defaults are the "custom" stock; a stock profile
    // supplies its own grainSize/colorSaturation/amplitude defaults) ---
    add(C0("filmGrain", "iso", 50, 6400, 400).units("ISO"));
    add(C2("filmGrain", "grainSize", 0.5, 50, 2.5).units(kUm).quantised(Q::QualityCapped));
    add(C2("filmGrain", "colorSaturation", 0, 1, 0.5).engine(0, 1));
    add(C2("filmGrain", "amplitude", 0, 3, 1));

    // --- product-line models (migrated to commit-only NumericControl
    // during the task21-prereqs integration; ranges match the original
    // slider rows, engine bounds match the model constructors) ---
    add(C2("waveletNoise", "featureSize", 0.5, 64, 3).units("px").engine(0.5, 64));
    add(N("waveletNoise", "octaves", 1, 6, 3).engine(1, 6));
    add(C2("waveletNoise", "lacunarity", 1.2, 4, 2).engine(1.2, 4));
    add(C2("waveletNoise", "gain", 0.1, 0.95, 0.5).engine(0.1, 0.95));
    add(C2("waveletNoise", "amplitude", 0, 3, 1));

    add(C2("gaborNoise", "featureSize", 1, 64, 6).units("px").engine(1, 64));
    add(C2("gaborNoise", "frequency", 0.02, 2, 0.35).engine(0.02, 2));
    add(C0("gaborNoise", "angle", 0, 180, 0).units(kDeg));
    add(C2("gaborNoise", "orientationSpread", 0, 1, 0).engine(0, 1));
    add(C2("gaborNoise", "impulses", 0.5, 32, 6).engine(0.5, 32));
    add(C2("gaborNoise", "amplitude", 0, 3, 1));

    add(C2("cellularNoise", "cellSize", 1, 96, 8).units("px").engine(1, 96));
    add(C2("cellularNoise", "jitter", 0, 1, 1).engine(0, 1));
    add(C2("cellularNoise", "amplitude", 0, 3, 1));

    add(C2("physicalGrain", "grainSize", 0.2, 40, 2.2).units(kUm).engine(0.05, 40));
    add(C2("physicalGrain", "sizeVariation", 0, 0.95, 0.25).engine(0, 0.95));
    add(N("physicalGrain", "samples", 1, 32, 6).engine(1, 64));
    add(C2("physicalGrain", "filterSigma", 0.2, 2.0, 0.8).engine(0.05, 4));
    add(C2("physicalGrain", "amplitude", 0, 3, 1));

    // --- stochastic ---
    add(C2("stochastic", "density", 0.01, 0.95, 0.4).engine(0.01, 0.95));
    add(C2("stochastic", "discSizeMin", 0.5, 100, 1).units("px"));
    add(C2("stochastic", "discSizeMax", 0.5, 100, 8).units("px"));
    add(C2("stochastic", "colorNoiseAmount", 0, 1, 0.3));
    add(C2("stochastic", "amplitude", 0, 3, 1));

    // --- spectral ---
    add(C2("spectral", "customExponent", -3, 3, 0));
    add(C3("spectral", "freqLow", 0, 0.5, 0.05).engine(0, 0.5));
    add(C3("spectral", "freqHigh", 0, 0.5, 0.5).engine(0, 0.71));
    add(C2("spectral", "anisotropy", 0, 1, 0).engine(0, 1));
    add(C0("spectral", "angle", 0, 180, 0).units(kDeg));
    add(C2("spectral", "amplitude", 0, 3, 1));

    // --- crystal ---
    add(C2("crystal", "grainSize", 0.5, 12, 1.6).engine(0.5, 20));
    add(C2("crystal", "variability", 0, 0.8, 0.25).engine(0, 0.8));
    add(N("crystal", "layers", 1, 12, 6).engine(1, 12));
    add(C2("crystal", "filling", 0.05, 0.9, 0.5).engine(0.05, 0.9));
    add(C2("crystal", "sensitivity", -3, 3, 0));
    add(C2("crystal", "amplitude", 0, 3, 1));

    // --- pointillist ---
    add(C2("pointillist", "sizeMin", 0.5, 32, 1.5).units("px").engine(0.5, 64));
    add(C2("pointillist", "sizeMax", 0.5, 32, 4).units("px").engine(0.5, 64));
    add(N("pointillist", "vertices", 3, 12, 5).engine(3, 12));
    add(C0("pointillist", "angle", 0, 360, 0).units(kDeg));
    add(C0("pointillist", "angleRange", 0, 180, 180).units(kDeg));
    add(C2("pointillist", "warpMin", 0, 1, 0).engine(0, 1));
    add(C2("pointillist", "warpMax", 0, 1, 0).engine(0, 1));
    add(C0("pointillist", "lengthMin", 1, 128, 8).units("px").engine(1, 256));
    add(C0("pointillist", "lengthMax", 1, 128, 24).units("px").engine(1, 256));
    add(N("pointillist", "segments", 1, 8, 3).engine(1, 8));
    add(C2("pointillist", "spacingMin", 1, 64, 3).units("px").engine(1, 128)
            .quantised(Q::QualityCapped)); // 512-candidate cell cap
    add(C2("pointillist", "spacingMax", 1, 128, 20).units("px").engine(1, 256)
            .quantised(Q::QualityCapped));
    add(N("pointillist", "phases", 1, 4, 1).engine(1, 4));
    add(C2("pointillist", "jitter", 0, 1, 0.15).engine(0, 1));
    add(N("pointillist", "buckets", 3, 12, 6).engine(3, 12));
    add(C2("pointillist", "bucketSaturation", 0, 1, 0.5).engine(0, 1));

    // --- inkStipple ---
    add(C2("inkStipple", "blurRadius", 0.5, 12, 3).units("px").engine(0, 12));
    add(C2("inkStipple", "lift", 0, 0.8, 0.35).engine(0, 0.8));
    add(C0("inkStipple", "noiseScale", 1, 64, 4).units("px").engine(1, 64));
    add(C2("inkStipple", "noiseAmount", 0, 2, 1).engine(0, 2));
    add(C2("inkStipple", "minRadius", 0, 6, 1.5).units("px").engine(0, 6)
            .quantised(Q::DeliberatelyQuantised)); // binary-disk dot growth
    add(C2("inkStipple", "rippleAmount", 0, 8, 2.5).engine(0, 8));
    add(C0("inkStipple", "rippleScale", 2, 64, 9).units("px").engine(2, 64));
    add(C2("inkStipple", "sharpen", 0, 2, 0.4).engine(0, 2));

    // --- voronoiStipple (maxRadius 0 = Auto) ---
    add(C2("voronoiStipple", "spacing", 4, 64, 16).units("px").engine(4, 64));
    add(C2("voronoiStipple", "hysteresis", 0.05, 1.5, 0.6).engine(0.05, 1.5));
    add(C2("voronoiStipple", "maxRadius", 0, 24, 0).units("px"));
    add(N("voronoiStipple", "iterations", 0, 12, 8).engine(0, 12));
    add(N("voronoiStipple", "samples", 8, 96, 32).engine(8, 96));
    add(C2("voronoiStipple", "dotScale", 0.25, 2, 1));
    add(C2("voronoiStipple", "minRadius", 0, 4, 0.5).units("px"));
    add(C2("voronoiStipple", "jitter", 0, 1, 1).engine(0, 1));
    add(C2("voronoiStipple", "gamma", 0.25, 4, 1).engine(0.25, 4));

    // --- saltPepper ---
    add(C3("saltPepper", "amount", 0, 0.25, 0.03).engine(0, 0.25));
    add(C2("saltPepper", "balance", 0, 1, 0.5).engine(0, 1));
    add(N("saltPepper", "size", 1, 4, 1).units("px").engine(1, 4));

    // --- blur: one radius descriptor per algorithm (the same widget means
    // different things per mode). Ranges follow effectiveBlurRadius. ---
    add(C2("blur", "radius", 0.5, 64, 6).units("px").variant("gaussian").engine(0.5, 64));
    add(C2("blur", "radius", 0.5, 64, 6).units("px").variant("bokeh").engine(0.5, 64)
            .quantised(Q::DeliberatelyQuantised)); // binary disk taps
    add(C2("blur", "radius", 0.5, 64, 6).units("px").variant("motion").engine(0.5, 64));
    add(C2("blur", "radius", 0.5, 64, 6).units(kDeg).variant("spin").engine(0.5, 64));
    add(C2("blur", "radius", 0.5, 64, 6).units("%").variant("zoom").engine(0.5, 64));
    add(C2("blur", "radius", 0.5, 16, 6).units("px").variant("surface").engine(0.5, 16)
            .quantised(Q::QualityCapped)); // O(r^2) kernel cap
    add(N("blur", "radius", 1, 16, 6).units("px").variant("kuwahara").engine(1, 16)
            .quantised(Q::QualityCapped)); // integer quadrant window
    add(C0("blur", "angle", 0, 180, 0).units(kDeg).variant("motion"));
    add(C2("blur", "threshold", 0.01, 1, 0.15).variant("surface").engine(0.01, 1));
    add(C2("blur", "highlightBoost", 1, 3, 1).variant("bokeh").engine(1, 3));

    // --- adjustment layers ---
    add(C2("blackWhite", "reds", -2, 3, 0.4));
    add(C2("blackWhite", "yellows", -2, 3, 0.6));
    add(C2("blackWhite", "greens", -2, 3, 0.4));
    add(C2("blackWhite", "cyans", -2, 3, 0.6));
    add(C2("blackWhite", "blues", -2, 3, 0.2));
    add(C2("blackWhite", "magentas", -2, 3, 0.8));
    add(C0("highPass", "radius", 0.5, 60, 8).units("px").engine(0.1, 250)
            .quantised(Q::QualityCapped)); // sigma floor, kernel cap
    add(C2("highPass", "amount", 0, 4, 1));
    add(C2("invert", "amount", 0, 1, 1));
    add(C0("hueSat", "hue", -180, 180, 0).units(kDeg));
    add(C2("hueSat", "saturation", -1, 1, 0));
    add(C2("hueSat", "vibrancy", -1, 1, 0));
    add(C2("hueSat", "lightness", -1, 1, 0));
    add(C2("gradientMap", "midPos", 0.05, 0.95, 0.5));

    // --- halation (tint is a 3-element array: one descriptor per channel) ---
    add(C2("halation", "threshold", 0, 0.99, 0.65).engine(0, 0.99));
    add(C0("halation", "radius", 20, 2000, 600).units(kUm).engine(20, 3000));
    add(C2("halation", "strength", 0, 2, 0.6).engine(0, 4));
    add(C2("halation", "tint.r", 0, 1, 1.0));
    add(C2("halation", "tint.g", 0, 1, 0.30));
    add(C2("halation", "tint.b", 0, 1, 0.12));

    // --- common layer controls ("layer"): the neutral reset value is 1 ---
    add(C2("layer", "opacity", 0, 1, 1));
    add(C2("layer", "shadows", 0, 2, 1));
    add(C2("layer", "highlights", 0, 2, 1));
    add(C2("layer", "channelGain.r", 0, 2, 1));
    add(C2("layer", "channelGain.g", 0, 2, 1));
    add(C2("layer", "channelGain.b", 0, 2, 1));

    // --- base tone/colour ---
    add(C2("base", "gamma", 0.2, 3, 1));
    add(C2("base", "brightness", -1, 1, 0));
    add(C2("base", "contrast", -1, 1, 0));
    add(C2("base", "highlights", -1, 1, 0));
    add(C2("base", "shadows", -1, 1, 0));
    add(C2("base", "clarity.amount", -1, 1, 0));
    add(C2("base", "whiteBalance.temp", -1, 1, 0));
    add(C2("base", "whiteBalance.tint", -1, 1, 0));
    add(C2("base", "saturation", -1, 1, 0));
    add(C2("base", "vibrancy", -1, 1, 0));
    add(C2("base", "hdr.highlight", -1, 1, 0));
    add(C2("base", "hdr.shadow", -1, 1, 0));
    add(C2("base", "hdr.white", -1, 1, 0));
    add(C2("base", "hdr.black", -1, 1, 0));

    // --- export metadata (0 = omit resolution) ---
    add(N("export", "dpi", 0, 1200, 300));

    return t;
}

} // namespace

std::string ParameterSpec::id() const {
    std::string s = std::string(model) + "." + key;
    if (variant && *variant) s += std::string("[") + variant + "]";
    return s;
}

int64_t ParameterSpec::scale() const { return pow10i(quantumDecimals); }

int64_t ParameterSpec::minTicks() const {
    return static_cast<int64_t>(std::llround(min * static_cast<double>(scale())));
}
int64_t ParameterSpec::maxTicks() const {
    return static_cast<int64_t>(std::llround(max * static_cast<double>(scale())));
}
int64_t ParameterSpec::defaultTicks() const {
    return static_cast<int64_t>(std::llround(def * static_cast<double>(scale())));
}

const std::vector<ParameterSpec>& parameterSpecs() {
    static const std::vector<ParameterSpec> table = buildTable();
    return table;
}

const ParameterSpec* findParameterSpec(std::string_view model, std::string_view key,
                                       std::string_view variant) {
    for (const ParameterSpec& s : parameterSpecs())
        if (model == s.model && key == s.key && variant == s.variant) return &s;
    return nullptr;
}

std::vector<const ParameterSpec*> parameterSpecsForModel(std::string_view model) {
    std::vector<const ParameterSpec*> out;
    for (const ParameterSpec& s : parameterSpecs())
        if (model == s.model) out.push_back(&s);
    return out;
}

bool validateParameterSpec(const ParameterSpec& s, std::string* why) {
    auto fail = [&](const char* msg) {
        if (why) *why = std::string(s.id()) + ": " + msg;
        return false;
    };
    if (!std::isfinite(s.min) || !std::isfinite(s.max) || !std::isfinite(s.def))
        return fail("bounds/default must be finite");
    if (!(s.min <= s.max)) return fail("min > max");
    if (s.quantumDecimals < 0 || s.quantumDecimals > 9)
        return fail("quantumDecimals out of range");
    if (s.baseStepTicks < 1) return fail("baseStepTicks < 1");
    // Bounds and default must sit exactly on the quantum grid so ticks are
    // representable without rounding.
    const double sc = static_cast<double>(s.scale());
    auto onGrid = [&](double v) {
        const double t = std::round(v * sc);
        return std::abs(t) < 9.0e15 && t / sc == v;
    };
    if (!onGrid(s.min) || !onGrid(s.max)) return fail("bound not on quantum grid");
    if (!onGrid(s.def)) return fail("default not on quantum grid");
    if (s.def < s.min || s.def > s.max) return fail("default outside UI domain");
    if (s.isCount()) {
        if (s.quantumDecimals != 0 || s.baseStepTicks != 1)
            return fail("a count must have quantum 1 and base step 1");
        if (s.min != std::floor(s.min) || s.max != std::floor(s.max) ||
            s.def != std::floor(s.def))
            return fail("a count needs integral bounds and default");
    }
    if (std::isnan(s.engineMin) != std::isnan(s.engineMax))
        return fail("engine domain must be fully specified or absent");
    if (!std::isnan(s.engineMin) &&
        (!std::isfinite(s.engineMin) || !std::isfinite(s.engineMax) ||
         s.engineMin > s.min || s.engineMax < s.max))
        return fail("engine domain must contain the UI domain");
    return true;
}

} // namespace grain
