#include "core/preset_validation.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>

#include "core/base_adjust.h"
#include "grain/adjust_layers.h"
#include "grain/blur_layer.h"
#include "grain/bw_mixer.h"
#include "grain/cellular_noise.h"
#include "grain/clarity.h"
#include "grain/crystal.h"
#include "grain/film_grain.h"
#include "grain/gabor_noise.h"
#include "grain/halation.h"
#include "grain/high_pass.h"
#include "grain/ink_stipple.h"
#include "grain/pointillist.h"
#include "grain/physical_grain.h"
#include "grain/salt_pepper.h"
#include "grain/spectral.h"
#include "grain/stochastic.h"
#include "grain/voronoi_stipple.h"
#include "grain/wavelet_noise.h"

namespace grain {

namespace {

using nlohmann::json;

// ---- small shape/type validators -----------------------------------------
// Each of these mirrors an existing implicit default in stack.cpp's
// make*() helpers or parseBase(), so canonicalization never changes the
// resolved value for an already-valid preset — it only rejects shapes the
// engine previously accepted and silently ignored or truncated.

[[noreturn]] void fail(const std::string& path, const std::string& message) {
    throw PresetValidationError(path, message);
}

float requireFiniteNumber(const json& v, const std::string& path) {
    if (!v.is_number()) fail(path, "must be a number");
    float f = v.get<float>();
    if (!std::isfinite(f)) fail(path, "must be finite");
    return f;
}

float floatField(const json& obj, const char* key, float def,
                 const std::string& path) {
    if (!obj.contains(key)) return def;
    return requireFiniteNumber(obj[key], path + "/" + key);
}

// Reads `primary` if present, else `alias`, else `def` — the documented
// per-key legacy name migrations (e.g. discSizeMin/discMin).
float floatFieldAlias(const json& obj, const char* primary, const char* alias,
                      float def, const std::string& path) {
    if (obj.contains(primary)) return requireFiniteNumber(obj[primary], path + "/" + primary);
    if (obj.contains(alias)) return requireFiniteNumber(obj[alias], path + "/" + alias);
    return def;
}

// Sliders documented as 0-100% in the UI accept either 0..1 or 0..100 —
// the one established meaning of ">1" for percentage-style keys. Applied
// only to the specific keys stack.cpp already applies it to; never a
// blanket heuristic over every numeric field.
float pctField(const json& obj, const char* key, float def,
               const std::string& path, std::vector<std::string>& warnings) {
    if (!obj.contains(key)) return def;
    float f = requireFiniteNumber(obj[key], path + "/" + key);
    if (f > 1.0f) {
        warnings.push_back(path + "/" + key +
                           ": accepted as a 0..100 percentage, migrated to 0..1");
        return f / 100.0f;
    }
    return f;
}

// Finite float within [lo, hi], entered as-is — never percentage-scaled.
// For fields documented on their own explicit numeric scale (e.g. Ink
// Stipple's noiseAmount, 0..2) that happen to sit next to pct() fields in
// the same params object but must not share pct()'s >1-means-percent
// reinterpretation.
float floatFieldBounded(const json& obj, const char* key, float def, float lo,
                        float hi, const std::string& path) {
    if (!obj.contains(key)) return def;
    float f = requireFiniteNumber(obj[key], path + "/" + key);
    if (f < lo || f > hi)
        fail(path + "/" + key,
            "must be within [" + std::to_string(lo) + ", " + std::to_string(hi) +
                "] (not a percentage field: values above 1 are not divided by 100)");
    return f;
}

bool boolField(const json& obj, const char* key, bool def,
              const std::string& path) {
    if (!obj.contains(key)) return def;
    if (!obj[key].is_boolean()) fail(path + "/" + key, "must be a boolean");
    return obj[key].get<bool>();
}

bool boolFieldAlias(const json& obj, const char* primary, const char* alias,
                    bool def, const std::string& path) {
    if (obj.contains(primary)) return boolField(obj, primary, def, path);
    if (obj.contains(alias)) return boolField(obj, alias, def, path);
    return def;
}

// Integer-only counts: a fractional value (e.g. layers=5.7) must be
// rejected, not silently truncated by an implicit narrowing get<int>().
// A whole-number JSON *float* (5.0) is accepted: the GUI's generic slider
// callback always writes a C++ double regardless of the field's logical
// type (see main_window.cpp's `set(key)` lambda), so treating float vs.
// integer JSON representation as meaningful here would reject values the
// application itself produces for a perfectly valid count.
int intField(const json& obj, const char* key, int def,
            const std::string& path) {
    if (!obj.contains(key)) return def;
    const json& v = obj[key];
    if (!v.is_number()) fail(path + "/" + key, "must be an integer");
    double d = v.get<double>();
    double rounded = std::round(d);
    if (d != rounded) fail(path + "/" + key, "must be an integer, got " + std::to_string(d));
    return static_cast<int>(rounded);
}

int intFieldAlias(const json& obj, const char* primary, const char* alias,
                  int def, const std::string& path) {
    if (obj.contains(primary)) return intField(obj, primary, def, path);
    if (obj.contains(alias)) return intField(obj, alias, def, path);
    return def;
}

std::string stringField(const json& obj, const char* key,
                        const std::string& def, const std::string& path) {
    if (!obj.contains(key)) return def;
    if (!obj[key].is_string()) fail(path + "/" + key, "must be a string");
    return obj[key].get<std::string>();
}

std::string enumField(const json& obj, const char* key, const std::string& def,
                      std::initializer_list<const char*> allowed,
                      const std::string& path) {
    if (!obj.contains(key)) return def;
    if (!obj[key].is_string()) fail(path + "/" + key, "must be a string");
    std::string s = obj[key].get<std::string>();
    for (const char* a : allowed)
        if (s == a) return s;
    std::string list;
    for (const char* a : allowed) list += (list.empty() ? "" : "|") + std::string(a);
    fail(path + "/" + key, "unknown value \"" + s + "\" (expected one of " + list + ")");
}

// Exactly 3 finite numbers, or the model's default. A present-but-malformed
// array (wrong length, wrong element type) is rejected instead of being
// silently ignored the way the old readRgb/readCol lambdas did.
json rgb3Field(const json& obj, const char* key, const float def[3],
              const std::string& path) {
    if (!obj.contains(key)) return json::array({def[0], def[1], def[2]});
    const json& v = obj[key];
    std::string p = path + "/" + key;
    if (!v.is_array() || v.size() != 3)
        fail(p, "must be an array of exactly 3 numbers");
    json out = json::array();
    for (size_t i = 0; i < 3; ++i)
        out.push_back(requireFiniteNumber(v[i], p + "/" + std::to_string(i)));
    return out;
}

// blendIf ramp: exactly 4 finite numbers, accepting the documented legacy
// 0..255 (Photoshop) scale per entry. Default is the exact-no-op ramp.
json ramp4Field(const json& blendIf, const char* key, const std::string& path,
                std::vector<std::string>& warnings) {
    static const float kIdentity[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    if (blendIf.is_null() || !blendIf.contains(key))
        return json::array({kIdentity[0], kIdentity[1], kIdentity[2], kIdentity[3]});
    const json& v = blendIf[key];
    std::string p = path + "/" + key;
    if (!v.is_array() || v.size() != 4)
        fail(p, "must be an array of exactly 4 numbers");
    json out = json::array();
    bool scaled = false;
    for (size_t i = 0; i < 4; ++i) {
        float f = requireFiniteNumber(v[i], p + "/" + std::to_string(i));
        if (f > 1.0f) {
            f /= 255.0f;
            scaled = true;
        }
        out.push_back(f);
    }
    if (scaled)
        warnings.push_back(p + ": accepted as a 0..255 (Photoshop) ramp, migrated to 0..1");
    return out;
}

// seed: engine-side uint64_t. A JSON float (1.5) or a negative integer
// (-1) is rejected outright; an unsigned literal up to UINT64_MAX is
// retained exactly (nlohmann parses an unsuffixed non-negative integer
// literal as number_unsigned_t at full 64-bit precision).
uint64_t seedField(const json& obj, const std::string& path) {
    if (!obj.contains("seed")) return 1ull;
    const json& v = obj["seed"];
    std::string p = path + "/seed";
    if (v.is_number_unsigned()) return v.get<uint64_t>();
    if (v.is_number_integer()) {
        int64_t iv = v.get<int64_t>();
        if (iv < 0) fail(p, "must be a non-negative integer");
        return static_cast<uint64_t>(iv);
    }
    fail(p, "must be a non-negative integer");
}

// Canonicalizes a curve to an array of [x, y] pairs, accepting both the
// [x, y] and {x, y} point forms documented for every curve field. Absent
// entirely when the key is absent (Curve's engine default is "no curve",
// which is not representable as a finite JSON default value). A point that
// is neither shape is rejected instead of being silently dropped the way
// curveFromJson currently drops it.
bool canonicalizeCurveIfPresent(const json& obj, const char* key, json& out,
                                const std::string& path) {
    if (!obj.contains(key)) return false;
    const json& v = obj[key];
    std::string p = path + "/" + key;
    if (!v.is_array()) fail(p, "must be an array of curve points");
    json pts = json::array();
    for (size_t i = 0; i < v.size(); ++i) {
        const json& pt = v[i];
        std::string pp = p + "/" + std::to_string(i);
        float x, y;
        if (pt.is_array() && pt.size() == 2) {
            x = requireFiniteNumber(pt[0], pp + "/0");
            y = requireFiniteNumber(pt[1], pp + "/1");
        } else if (pt.is_object() && pt.contains("x") && pt.contains("y")) {
            x = requireFiniteNumber(pt["x"], pp + "/x");
            y = requireFiniteNumber(pt["y"], pp + "/y");
        } else {
            fail(pp, "curve point must be [x, y] or {\"x\":.., \"y\":..}");
        }
        pts.push_back(json::array({x, y}));
    }
    if (pts.size() < 2) fail(p, "needs at least 2 points");
    out[key] = std::move(pts);
    return true;
}

// Rejects a pair whose canonicalized max fell below its canonicalized min,
// naming both keys, instead of letting a model constructor silently raise
// max to min (e.g. Stochastic::discMax, Pointillist's size/spacing/length/
// warp pairs). Equal values are a valid boundary — only max < min fails.
void requireOrderedPair(const json& out, const char* minKey, const char* maxKey,
                        const std::string& path) {
    float lo = out.at(minKey).get<float>();
    float hi = out.at(maxKey).get<float>();
    if (hi < lo)
        fail(path + "/" + maxKey,
            std::string(maxKey) + " (" + std::to_string(hi) + ") must be >= " +
                minKey + " (" + std::to_string(lo) + "), not silently raised");
}

const std::vector<std::string>& knownLayerTypes() {
    static const std::vector<std::string> kTypes = {
        "filmGrain", "physicalGrain", "waveletNoise", "gaborNoise",
        "cellularNoise", "stochastic", "spectral",   "crystal",
        "halation",  "pointillist", "inkStipple",     "voronoiStipple",
        "blur",      "highPass",    "saltPepper",     "blackWhite",
        "invert",    "hueSat",      "gradientMap"};
    return kTypes;
}

bool isKnownLayerType(const std::string& t) {
    const auto& k = knownLayerTypes();
    return std::find(k.begin(), k.end(), t) != k.end();
}

// ---- per-model parameter canonicalization ---------------------------------
// Each function mirrors the corresponding make*() helper in stack.cpp
// field-for-field, sourcing its defaults from the real engine Params
// struct (default-constructed here purely to read its numeric/string
// defaults — never passed to a GrainModel constructor, never touching
// FFTW or render()).

json canonicalizeFilmGrain(const json& p, const std::string& path,
                           std::vector<std::string>& warnings) {
    FilmGrainParams d; // defaults only
    json out = json::object();
    out["stockProfile"] = stringField(p, "stockProfile", d.stockProfile, path);
    out["iso"] = floatField(p, "iso", d.iso, path);
    out["grainSize"] = floatField(p, "grainSize", d.grainSizeUm, path);
    out["grainSizePx"] = floatField(p, "grainSizePx", d.grainSizePx, path);
    out["colorSaturation"] = pctField(p, "colorSaturation", d.colorSaturation, path, warnings);
    out["amplitude"] = floatField(p, "amplitude", d.amplitude, path);
    canonicalizeCurveIfPresent(p, "toneCurve", out, path);
    out["seed"] = seedField(p, path);
    return out;
}

json canonicalizeStochastic(const json& p, const std::string& path,
                            std::vector<std::string>& warnings) {
    StochasticParams d;
    json out = json::object();
    out["density"] = floatField(p, "density", d.density, path);
    out["discSizeMin"] = floatFieldAlias(p, "discSizeMin", "discMin", d.discMin, path);
    out["discSizeMax"] = floatFieldAlias(p, "discSizeMax", "discMax", d.discMax, path);
    // The constructor floors discMin at 0.5px and silently raises discMax
    // to discMin if given a smaller value; reject both cases explicitly
    // instead of letting them through to be silently coerced.
    if (out["discSizeMin"].get<float>() < 0.5f)
        fail(path + "/discSizeMin", "must be >= 0.5");
    if (out["discSizeMax"].get<float>() < 0.5f)
        fail(path + "/discSizeMax", "must be >= 0.5");
    requireOrderedPair(out, "discSizeMin", "discSizeMax", path);
    out["colorNoise"] = boolField(p, "colorNoise", d.colorNoise, path);
    out["colorNoiseAmount"] = pctField(p, "colorNoiseAmount", d.colorNoiseAmount, path, warnings);
    out["amplitude"] = floatField(p, "amplitude", d.amplitude, path);
    out["seed"] = seedField(p, path);
    return out;
}

json canonicalizeSpectral(const json& p, const std::string& path,
                          std::vector<std::string>& warnings) {
    SpectralParams d;
    json out = json::object();
    out["spectrumType"] = enumField(p, "spectrumType", "blue",
                                    {"white", "blue", "pink", "brown", "custom"}, path);
    out["customExponent"] = floatField(p, "customExponent", d.customExponent, path);
    out["freqLow"] = floatField(p, "freqLow", d.freqLow, path);
    out["freqHigh"] = floatField(p, "freqHigh", d.freqHigh, path);
    {
        // Both fields are displayed 0..0.5 in the UI, but the constructor's
        // own clamp permits freqHigh up to 0.71 and silently raises it to
        // freqLow + 0.005 if the band is too narrow. Reject anything
        // outside the displayed domain or narrower than that minimum band
        // instead of letting the engine silently move it.
        constexpr float kMinBand = 0.005f;
        // Float-precision tolerance so an exact boundary value (freqHigh ==
        // freqLow + 0.005, computed in floating point by a caller) isn't
        // spuriously rejected by rounding in the literal/arithmetic below.
        constexpr float kEps = 1e-5f;
        float lo = out["freqLow"].get<float>();
        float hi = out["freqHigh"].get<float>();
        if (lo < 0.0f || lo > 0.5f) fail(path + "/freqLow", "must be within 0..0.5");
        if (hi < 0.0f || hi > 0.5f) fail(path + "/freqHigh", "must be within 0..0.5");
        if (hi + kEps < lo + kMinBand)
            fail(path + "/freqHigh",
                "freqHigh (" + std::to_string(hi) + ") must be at least freqLow (" +
                    std::to_string(lo) + ") + " + std::to_string(kMinBand) +
                    " (minimum band width)");
    }
    out["anisotropy"] = pctField(p, "anisotropy", d.anisotropy, path, warnings);
    out["angle"] = floatField(p, "angle", d.angleDeg, path);
    out["amplitude"] = floatField(p, "amplitude", d.amplitude, path);
    out["amplitudeModulation"] =
        boolFieldAlias(p, "amplitudeModulation", "toneModulate", d.toneModulate, path);
    canonicalizeCurveIfPresent(p, "toneCurve", out, path);
    out["seed"] = seedField(p, path);
    return out;
}

json canonicalizeCrystal(const json& p, const std::string& path,
                         std::vector<std::string>& /*warnings*/) {
    CrystalParams d;
    json out = json::object();
    out["grainSize"] = floatField(p, "grainSize", d.grainSize, path);
    out["variability"] =
        floatFieldAlias(p, "variability", "grainVariability", d.variability, path);
    out["layers"] = intFieldAlias(p, "layers", "nLayers", d.nLayers, path);
    out["filling"] = floatField(p, "filling", d.filling, path);
    out["sensitivity"] = floatField(p, "sensitivity", d.sensitivity, path);
    out["amplitude"] = floatField(p, "amplitude", d.amplitude, path);
    out["seed"] = seedField(p, path);
    return out;
}

json canonicalizeHalation(const json& p, const std::string& path,
                          std::vector<std::string>& warnings) {
    HalationParams d;
    json out = json::object();
    out["threshold"] = pctField(p, "threshold", d.threshold, path, warnings);
    out["radius"] = floatFieldAlias(p, "radius", "radiusUm", d.radiusUm, path);
    out["radiusPx"] = floatField(p, "radiusPx", d.radiusPx, path);
    out["strength"] = floatField(p, "strength", d.strength, path);
    out["knee"] = floatField(p, "knee", d.knee, path);
    const float defTint[3] = {d.tintR, d.tintG, d.tintB};
    out["tint"] = rgb3Field(p, "tint", defTint, path);
    return out;
}

json canonicalizePointillist(const json& p, const std::string& path,
                             std::vector<std::string>& warnings) {
    PointillistParams d;
    json out = json::object();
    out["markType"] = enumField(p, "markType", "dot",
                                {"dot", "circle", "square", "polygon", "line", "stroke"}, path);
    out["sizeMin"] = floatField(p, "sizeMin", d.sizeMin, path);
    out["sizeMax"] = floatField(p, "sizeMax", d.sizeMax, path);
    requireOrderedPair(out, "sizeMin", "sizeMax", path);
    out["vertices"] = intField(p, "vertices", d.vertices, path);
    out["angle"] = floatField(p, "angle", d.angleDeg, path);
    out["angleRange"] = floatField(p, "angleRange", d.angleRange, path);
    // Legacy single "warp" sets both warpMin and warpMax; an explicit
    // warpMin/warpMax always takes precedence over it, matching
    // makePointillist's read order exactly.
    float warpMin = d.warpMin, warpMax = d.warpMax;
    if (p.contains("warp")) {
        float w = pctField(p, "warp", d.warpMin, path, warnings);
        warpMin = warpMax = w;
    }
    warpMin = pctField(p, "warpMin", warpMin, path, warnings);
    warpMax = pctField(p, "warpMax", warpMax, path, warnings);
    out["warpMin"] = warpMin;
    out["warpMax"] = warpMax;
    requireOrderedPair(out, "warpMin", "warpMax", path);
    out["lengthMin"] = floatField(p, "lengthMin", d.lengthMin, path);
    out["lengthMax"] = floatField(p, "lengthMax", d.lengthMax, path);
    requireOrderedPair(out, "lengthMin", "lengthMax", path);
    out["segments"] = intField(p, "segments", d.segments, path);
    out["radial"] = boolField(p, "radial", d.radial, path);
    out["spacingMin"] = floatField(p, "spacingMin", d.spacingMin, path);
    out["spacingMax"] = floatField(p, "spacingMax", d.spacingMax, path);
    requireOrderedPair(out, "spacingMin", "spacingMax", path);
    out["invertTone"] = boolField(p, "invertTone", d.invertTone, path);
    out["phases"] = intField(p, "phases", d.phases, path);
    out["colorMode"] = enumField(p, "colorMode", "image",
                                 {"image", "fixed", "jitter", "random", "buckets", "primaries"},
                                 path);
    out["jitter"] = pctField(p, "jitter", d.jitter, path, warnings);
    out["buckets"] = intField(p, "buckets", d.buckets, path);
    out["bucketSaturation"] = pctField(p, "bucketSaturation", d.bucketSaturation, path, warnings);
    out["markColor"] = rgb3Field(p, "markColor", d.markColor, path);
    out["background"] = rgb3Field(p, "background", d.background, path);
    out["overpaint"] = boolField(p, "overpaint", d.overpaint, path);
    out["seed"] = seedField(p, path);
    return out;
}

json canonicalizeInkStipple(const json& p, const std::string& path,
                            std::vector<std::string>& warnings) {
    InkStippleParams d;
    json out = json::object();
    out["blurRadius"] = floatField(p, "blurRadius", d.blurRadius, path);
    out["lift"] = pctField(p, "lift", d.lift, path, warnings);
    out["noiseType"] =
        enumField(p, "noiseType", "white", {"white", "blue", "pink", "value", "lattice"}, path);
    out["noiseScale"] = floatField(p, "noiseScale", d.noiseScale, path);
    // noiseAmount is a plain 0..2 gain, not a percentage: unlike lift and
    // every other pct() field here, a value above 1 must stay exactly as
    // entered rather than being reinterpreted as 0..100%.
    out["noiseAmount"] = floatFieldBounded(p, "noiseAmount", d.noiseAmount, 0.0f, 2.0f, path);
    out["minRadius"] = floatField(p, "minRadius", d.minRadius, path);
    out["rippleAmount"] = floatField(p, "rippleAmount", d.rippleAmount, path);
    out["rippleScale"] = floatField(p, "rippleScale", d.rippleScale, path);
    out["sharpen"] = floatField(p, "sharpen", d.sharpen, path);
    out["inkMode"] =
        enumField(p, "inkMode", "fixed", {"fixed", "image", "primaries", "buckets"}, path);
    out["ink"] = rgb3Field(p, "ink", d.ink, path);
    out["paper"] = rgb3Field(p, "paper", d.paper, path);
    out["overpaint"] = boolField(p, "overpaint", d.overpaint, path);
    out["seed"] = seedField(p, path);
    return out;
}

json canonicalizeBlur(const json& p, const std::string& path,
                      std::vector<std::string>& warnings) {
    BlurLayerParams d;
    json out = json::object();
    out["mode"] = enumField(
        p, "mode", "gaussian",
        {"gaussian", "bokeh", "motion", "spin", "zoom", "surface", "kuwahara"}, path);
    out["radius"] = floatField(p, "radius", d.radius, path);
    out["angle"] = floatField(p, "angle", d.angle, path);
    out["threshold"] = pctField(p, "threshold", d.threshold, path, warnings);
    out["highlightBoost"] = floatField(p, "highlightBoost", d.highlightBoost, path);
    return out;
}

json canonicalizeVoronoiStipple(const json& p, const std::string& path,
                                std::vector<std::string>& warnings) {
    VoronoiStippleParams d;
    json out = json::object();
    out["spacing"] = floatField(p, "spacing", d.spacing, path);
    out["iterations"] = intField(p, "iterations", d.iterations, path);
    out["samples"] = intField(p, "samples", d.samples, path);
    out["dotScale"] = floatField(p, "dotScale", d.dotScale, path);
    out["minRadius"] = floatField(p, "minRadius", d.minRadius, path);
    out["maxRadius"] = floatField(p, "maxRadius", d.maxRadius, path);
    out["placement"] = enumField(p, "placement", "relax",
                                 {"relax", "lloyd", "adaptive", "lbg"}, path);
    {
        // maxRadius=0 is the documented Auto sentinel, resolved from
        // placement/spacing exactly as VoronoiStipple's constructor
        // resolves it (autoMax = spacing*0.25 for Adaptive, else spacing;
        // spacing itself is mirrored through the constructor's own [4,64]
        // clamp so the resolved value matches what the engine will
        // actually use). A negative maxRadius is not a documented sentinel
        // and must be rejected rather than silently treated as Auto.
        float spacing = out["spacing"].get<float>();
        float minRadius = out["minRadius"].get<float>();
        float maxRadius = out["maxRadius"].get<float>();
        const std::string& placement = out["placement"].get_ref<const std::string&>();
        if (maxRadius < 0.0f) fail(path + "/maxRadius", "must be 0 (Auto) or positive");
        bool adaptive = placement == "adaptive" || placement == "lbg";
        float clampedSpacing = std::clamp(spacing, 4.0f, 64.0f);
        float autoMax = adaptive ? clampedSpacing * 0.25f : clampedSpacing;
        float resolvedMax = maxRadius > 0.0f ? maxRadius : autoMax;
        if (minRadius > resolvedMax)
            fail(path + "/minRadius",
                "minRadius (" + std::to_string(minRadius) +
                    ") must be <= maxRadius (resolved to " + std::to_string(resolvedMax) +
                    (maxRadius > 0.0f
                         ? " from the explicit maxRadius"
                         : " from Auto: spacing-derived") +
                    ")");
    }
    out["jitter"] = pctField(p, "jitter", d.jitter, path, warnings);
    out["gamma"] = floatField(p, "gamma", d.gamma, path);
    out["invertTone"] = boolField(p, "invertTone", d.invertTone, path);
    out["hysteresis"] = floatField(p, "hysteresis", d.hysteresis, path);
    out["hysteresisDelta"] = floatField(p, "hysteresisDelta", d.hysteresisDelta, path);
    out["inkMode"] = enumField(p, "inkMode", "fixed", {"fixed", "image"}, path);
    out["ink"] = rgb3Field(p, "ink", d.ink, path);
    out["paper"] = rgb3Field(p, "paper", d.paper, path);
    out["overpaint"] = boolField(p, "overpaint", d.overpaint, path);
    out["seed"] = seedField(p, path);
    return out;
}

json canonicalizeSaltPepper(const json& p, const std::string& path,
                            std::vector<std::string>& warnings) {
    SaltPepperParams d;
    json out = json::object();
    out["amount"] = pctField(p, "amount", d.amount, path, warnings);
    out["balance"] = pctField(p, "balance", d.balance, path, warnings);
    out["size"] = intField(p, "size", d.size, path);
    out["colorful"] = boolField(p, "colorful", d.colorful, path);
    out["seed"] = seedField(p, path);
    return out;
}

json canonicalizeHighPass(const json& p, const std::string& path,
                          std::vector<std::string>& /*warnings*/) {
    HighPassParams d;
    json out = json::object();
    out["radius"] = floatField(p, "radius", d.radius, path);
    out["amount"] = floatField(p, "amount", d.amount, path);
    return out;
}

json canonicalizeBlackWhite(const json& p, const std::string& path,
                           std::vector<std::string>& /*warnings*/) {
    BwMixerParams d;
    json out = json::object();
    out["reds"] = floatField(p, "reds", d.reds, path);
    out["yellows"] = floatField(p, "yellows", d.yellows, path);
    out["greens"] = floatField(p, "greens", d.greens, path);
    out["cyans"] = floatField(p, "cyans", d.cyans, path);
    out["blues"] = floatField(p, "blues", d.blues, path);
    out["magentas"] = floatField(p, "magentas", d.magentas, path);
    return out;
}

json canonicalizeInvert(const json& p, const std::string& path,
                        std::vector<std::string>& /*warnings*/) {
    json out = json::object();
    out["amount"] = floatField(p, "amount", 1.0f, path);
    return out;
}

json canonicalizeHueSat(const json& p, const std::string& path,
                        std::vector<std::string>& /*warnings*/) {
    HueSatParams d;
    json out = json::object();
    out["hue"] = floatField(p, "hue", d.hue, path);
    out["saturation"] = floatField(p, "saturation", d.saturation, path);
    out["vibrancy"] = floatField(p, "vibrancy", d.vibrancy, path);
    out["lightness"] = floatField(p, "lightness", d.lightness, path);
    return out;
}

json canonicalizeGradientMap(const json& p, const std::string& path,
                            std::vector<std::string>& /*warnings*/) {
    GradientMapParams d;
    json out = json::object();
    out["shadowColor"] = rgb3Field(p, "shadowColor", d.shadow, path);
    out["midColor"] = rgb3Field(p, "midColor", d.mid, path);
    out["highColor"] = rgb3Field(p, "highColor", d.high, path);
    out["midPos"] = floatField(p, "midPos", d.midPos, path);
    return out;
}

json canonicalizePhysicalGrain(const json& p, const std::string& path,
                               std::vector<std::string>& /*warnings*/) {
    PhysicalGrainParams d; // defaults only
    json out = json::object();
    // stack.cpp reads "grainSize" first, then legacy "grainSizeUm".
    float gs = floatFieldAlias(p, "grainSize", "grainSizeUm", d.grainSizeUm, path);
    if (gs < 0.05f)
        fail(path + "/grainSize", "must be >= 0.05 (constructor floors, never silently)");
    out["grainSize"] = gs;
    out["sizeVariation"] =
        floatFieldBounded(p, "sizeVariation", d.sizeVariation, 0.0f, 0.95f, path);
    int samples = intField(p, "samples", d.samples, path);
    if (samples < 1 || samples > 64)
        fail(path + "/samples", "must be an integer within [1, 64]");
    out["samples"] = samples;
    out["filterSigma"] =
        floatFieldBounded(p, "filterSigma", d.filterSigma, 0.05f, 4.0f, path);
    out["amplitude"] = floatField(p, "amplitude", d.amplitude, path);
    out["seed"] = seedField(p, path);
    return out;
}

json canonicalizeWaveletNoise(const json& p, const std::string& path,
                              std::vector<std::string>& /*warnings*/) {
    WaveletNoiseParams d; // defaults only
    json out = json::object();
    float fs = floatField(p, "featureSize", d.featureSize, path);
    if (fs < 0.5f)
        fail(path + "/featureSize", "must be >= 0.5 (constructor floors, never silently)");
    out["featureSize"] = fs;
    int oct = intField(p, "octaves", d.octaves, path);
    if (oct < 1 || oct > 6)
        fail(path + "/octaves", "must be an integer within [1, 6]");
    out["octaves"] = oct;
    out["lacunarity"] =
        floatFieldBounded(p, "lacunarity", d.lacunarity, 1.2f, 4.0f, path);
    out["gain"] = floatFieldBounded(p, "gain", d.gain, 0.1f, 0.95f, path);
    out["amplitude"] = floatField(p, "amplitude", d.amplitude, path);
    out["seed"] = seedField(p, path);
    return out;
}

json canonicalizeGaborNoise(const json& p, const std::string& path,
                            std::vector<std::string>& warnings) {
    GaborNoiseParams d; // defaults only
    json out = json::object();
    float fs = floatField(p, "featureSize", d.featureSize, path);
    if (fs < 1.0f)
        fail(path + "/featureSize", "must be >= 1.0 (constructor floors, never silently)");
    out["featureSize"] = fs;
    out["frequency"] =
        floatFieldBounded(p, "frequency", d.frequency, 0.02f, 2.0f, path);
    float spread = pctField(p, "orientationSpread", d.orientationSpread, path, warnings);
    if (spread < 0.0f || spread > 1.0f)
        fail(path + "/orientationSpread", "must be within [0, 1] after percentage migration");
    out["orientationSpread"] = spread;
    out["impulses"] =
        floatFieldBounded(p, "impulses", d.impulses, 0.5f, 32.0f, path);
    out["amplitude"] = floatField(p, "amplitude", d.amplitude, path);
    out["seed"] = seedField(p, path);
    return out;
}

json canonicalizeCellularNoise(const json& p, const std::string& path,
                               std::vector<std::string>& warnings) {
    CellularNoiseParams d; // defaults only
    (void)d;
    json out = json::object();
    float cs = floatField(p, "cellSize", 8.0f, path);
    if (cs < 1.0f)
        fail(path + "/cellSize", "must be >= 1.0 (constructor floors, never silently)");
    out["cellSize"] = cs;
    // stack.cpp's fromString mappers silently map unknown strings to the
    // defaults; restrict to the documented vocabulary instead. The
    // product line stores F2minusF1 as "f2f1" (GUI default); normalize that
    // established spelling to the unambiguous "f2minusF1" — both map to the
    // same engine enum, so no preset changes behavior.
    std::string feature = enumField(p, "feature", "f2minusF1",
                                    {"f1", "f2", "f2minusF1", "f2f1"}, path);
    out["feature"] = (feature == "f2f1") ? "f2minusF1" : feature;
    out["metric"] = enumField(p, "metric", "euclidean",
                              {"euclidean", "manhattan", "chebyshev"}, path);
    float jitter = pctField(p, "jitter", 1.0f, path, warnings);
    if (jitter < 0.0f || jitter > 1.0f)
        fail(path + "/jitter", "must be within [0, 1] after percentage migration");
    out["jitter"] = jitter;
    out["amplitude"] = floatField(p, "amplitude", 1.0f, path);
    out["seed"] = seedField(p, path);
    return out;
}

json canonicalizeParameters(const std::string& type, const json& params,
                           const std::string& path,
                           std::vector<std::string>& warnings) {
    if (type == "filmGrain") return canonicalizeFilmGrain(params, path, warnings);
    if (type == "physicalGrain") return canonicalizePhysicalGrain(params, path, warnings);
    if (type == "waveletNoise") return canonicalizeWaveletNoise(params, path, warnings);
    if (type == "gaborNoise") return canonicalizeGaborNoise(params, path, warnings);
    if (type == "cellularNoise") return canonicalizeCellularNoise(params, path, warnings);
    if (type == "stochastic") return canonicalizeStochastic(params, path, warnings);
    if (type == "spectral") return canonicalizeSpectral(params, path, warnings);
    if (type == "crystal") return canonicalizeCrystal(params, path, warnings);
    if (type == "halation") return canonicalizeHalation(params, path, warnings);
    if (type == "pointillist") return canonicalizePointillist(params, path, warnings);
    if (type == "inkStipple") return canonicalizeInkStipple(params, path, warnings);
    if (type == "voronoiStipple") return canonicalizeVoronoiStipple(params, path, warnings);
    if (type == "blur") return canonicalizeBlur(params, path, warnings);
    if (type == "highPass") return canonicalizeHighPass(params, path, warnings);
    if (type == "saltPepper") return canonicalizeSaltPepper(params, path, warnings);
    if (type == "blackWhite") return canonicalizeBlackWhite(params, path, warnings);
    if (type == "invert") return canonicalizeInvert(params, path, warnings);
    if (type == "hueSat") return canonicalizeHueSat(params, path, warnings);
    if (type == "gradientMap") return canonicalizeGradientMap(params, path, warnings);
    fail(path, "internal: unhandled known layer type \"" + type + "\"");
}

// True for the "tap" layer types whose default input is the composite
// beneath them rather than the pre-grain original — matches stack.cpp's
// tapDefault list exactly.
bool defaultsToCompositeInput(const std::string& type) {
    return type == "halation" || type == "pointillist" || type == "inkStipple" ||
           type == "voronoiStipple" || type == "blur" || type == "highPass";
}

std::string defaultBlendModeFor(const std::string& type) {
    if (type == "halation") return "screen";
    if (type == "highPass") return "overlay";
    return "add";
}

json canonicalizeLayer(const json& jl, const std::string& path,
                       std::vector<std::string>& warnings) {
    if (!jl.is_object()) fail(path, "layer must be an object");
    if (!jl.contains("type") || !jl["type"].is_string())
        fail(path + "/type", "layer is missing a \"type\" string");
    std::string type = jl["type"].get<std::string>();
    if (!isKnownLayerType(type)) {
        std::string list;
        for (const auto& t : knownLayerTypes()) list += (list.empty() ? "" : ", ") + t;
        fail(path + "/type",
            "unknown grain layer type \"" + type + "\" (supported: " + list + ")");
    }

    json out = json::object();
    out["type"] = type;

    json params = jl.value("parameters", json::object());
    if (!params.is_object()) fail(path + "/parameters", "must be an object");
    out["parameters"] = canonicalizeParameters(type, params, path + "/parameters", warnings);

    out["opacity"] = pctField(jl, "opacity", 1.0f, path, warnings);
    out["blendMode"] = enumField(jl, "blendMode", defaultBlendModeFor(type),
                                 {"add", "overlay", "softLight", "hardLight", "screen",
                                  "multiply"},
                                 path);
    out["enabled"] = boolField(jl, "enabled", true, path);
    out["input"] = enumField(jl, "input",
                             defaultsToCompositeInput(type) ? "composite" : "original",
                             {"original", "composite"}, path);

    json blendIf = jl.value("blendIf", json::object());
    if (!blendIf.is_object()) fail(path + "/blendIf", "must be an object");
    json blendIfOut = json::object();
    blendIfOut["this"] = ramp4Field(blendIf, "this", path + "/blendIf", warnings);
    blendIfOut["underlying"] = ramp4Field(blendIf, "underlying", path + "/blendIf", warnings);
    out["blendIf"] = std::move(blendIfOut);

    out["shadows"] = floatField(jl, "shadows", 1.0f, path);
    out["highlights"] = floatField(jl, "highlights", 1.0f, path);
    const float kUnityGain[3] = {1.0f, 1.0f, 1.0f};
    out["channelGains"] = rgb3Field(jl, "channelGains", kUnityGain, path);

    return out;
}

// ---- base canonicalization -------------------------------------------------

void canonicalizeChannelLevels(const json& lv, json& out, const std::string& path) {
    ChannelLevels d;
    out["inBlack"] = floatField(lv, "inBlack", d.inBlack, path);
    out["inWhite"] = floatField(lv, "inWhite", d.inWhite, path);
    out["gamma"] = floatField(lv, "gamma", d.gamma, path);
    out["outBlack"] = floatField(lv, "outBlack", d.outBlack, path);
    out["outWhite"] = floatField(lv, "outWhite", d.outWhite, path);
}

json canonicalizeBase(const json& base, const std::string& path,
                      std::vector<std::string>& warnings) {
    BasePointOps d;
    json out = json::object();

    json wb = base.value("whiteBalance", json::object());
    if (!wb.is_object()) fail(path + "/whiteBalance", "must be an object");
    json wbOut = json::object();
    wbOut["temp"] = floatField(wb, "temp", d.temp, path + "/whiteBalance");
    wbOut["tint"] = floatField(wb, "tint", d.tint, path + "/whiteBalance");
    out["whiteBalance"] = std::move(wbOut);

    out["gamma"] = floatField(base, "gamma", d.gamma, path);

    json lv = base.value("levels", json::object());
    if (!lv.is_object()) fail(path + "/levels", "must be an object");
    json lvOut = json::object();
    canonicalizeChannelLevels(lv, lvOut, path + "/levels");
    static const char* kChKeys[3] = {"red", "green", "blue"};
    for (int c = 0; c < 3; ++c) {
        json ch = lv.value(kChKeys[c], json::object());
        if (!ch.is_object()) fail(path + "/levels/" + kChKeys[c], "must be an object");
        json chOut = json::object();
        canonicalizeChannelLevels(ch, chOut, path + "/levels/" + kChKeys[c]);
        lvOut[kChKeys[c]] = std::move(chOut);
    }
    out["levels"] = std::move(lvOut);

    out["brightness"] = floatField(base, "brightness", d.brightness, path);
    out["contrast"] = floatField(base, "contrast", d.contrast, path);
    out["highlights"] = floatField(base, "highlights", d.highlights, path);
    out["shadows"] = floatField(base, "shadows", d.shadows, path);
    // Product-line HDR toning block (absent = all-zero no-op). Ranges mirror
    // the engine's own clamps in base_adjust.cpp; out-of-range values would
    // otherwise be silently clamped.
    if (base.contains("hdr")) {
        const json& hj = base["hdr"];
        std::string hp = path + "/hdr";
        if (!hj.is_object()) fail(hp, "must be an object");
        json hdrOut = json::object();
        hdrOut["highlight"] =
            floatFieldBounded(hj, "highlight", d.hdrHighlight, -1.0f, 1.0f, hp);
        hdrOut["shadow"] =
            floatFieldBounded(hj, "shadow", d.hdrShadow, -1.0f, 1.0f, hp);
        hdrOut["white"] =
            floatFieldBounded(hj, "white", d.hdrWhite, -1.0f, 1.0f, hp);
        hdrOut["black"] =
            floatFieldBounded(hj, "black", d.hdrBlack, -1.0f, 1.0f, hp);
        out["hdr"] = std::move(hdrOut);
    }
    // Look version selects the legacy (1) vs reordered-stage (2+) base
    // evaluation order. Absent (legacy presets) resolves to 1, matching
    // stack.cpp's parseBase default.
    int lookVersion = intField(base, "lookVersion", 1, path);
    if (lookVersion != 1 && lookVersion != 2)
        fail(path + "/lookVersion", "must be 1 or 2");
    out["lookVersion"] = lookVersion;
    out["saturation"] = floatField(base, "saturation", d.saturation, path);
    out["vibrancy"] = floatField(base, "vibrancy", d.vibrancy, path);

    canonicalizeCurveIfPresent(base, "curve", out, path);
    canonicalizeCurveIfPresent(base, "curveLuma", out, path);
    static const char* kCurveKeys[3] = {"curveRed", "curveGreen", "curveBlue"};
    for (const char* k : kCurveKeys) canonicalizeCurveIfPresent(base, k, out, path);

    if (base.contains("clarity")) {
        const json& cj = base["clarity"];
        std::string cp = path + "/clarity";
        ClarityParams cd;
        json clarityOut = json::object();
        if (cj.is_number()) {
            clarityOut["amount"] = requireFiniteNumber(cj, cp);
            clarityOut["radius"] = cd.radiusUm;
        } else if (cj.is_object()) {
            clarityOut["amount"] = floatField(cj, "amount", cd.amount, cp);
            clarityOut["radius"] = floatField(cj, "radius", cd.radiusUm, cp);
        } else {
            fail(cp, "must be a number or an object");
        }
        out["clarity"] = std::move(clarityOut);
    }

    if (base.contains("halation")) {
        const json& hj = base["halation"];
        std::string hp = path + "/halation";
        if (!hj.is_object()) fail(hp, "must be an object");
        json halationOut = canonicalizeHalation(hj, hp, warnings);
        halationOut["enabled"] = boolField(hj, "enabled", true, hp);
        halationOut["opacity"] = pctField(hj, "opacity", 1.0f, hp, warnings);
        out["halation"] = std::move(halationOut);
    }

    return out;
}

} // namespace

CanonicalPreset canonicalizePreset(const json& root) {
    if (!root.is_object()) fail("", "preset must be a JSON object");

    CanonicalPreset result;
    json& canon = result.json;
    canon = json::object();

    canon["name"] = stringField(root, "name", "untitled", "");

    if (!root.contains("grainLayers") || !root["grainLayers"].is_array())
        fail("/grainLayers", "preset is missing \"grainLayers\" array");

    if (root.contains("base")) {
        if (!root["base"].is_object()) fail("/base", "must be an object");
        canon["base"] = canonicalizeBase(root["base"], "/base", result.warnings);
    }

    const json& layersIn = root["grainLayers"];
    json layersOut = json::array();
    for (size_t i = 0; i < layersIn.size(); ++i) {
        std::string layerPath = "/grainLayers/" + std::to_string(i);
        layersOut.push_back(canonicalizeLayer(layersIn[i], layerPath, result.warnings));
    }
    canon["grainLayers"] = std::move(layersOut);

    // Preserve unrecognized top-level metadata verbatim.
    for (auto it = root.begin(); it != root.end(); ++it) {
        if (it.key() != "name" && it.key() != "base" && it.key() != "grainLayers")
            canon[it.key()] = it.value();
    }

    return result;
}

} // namespace grain
