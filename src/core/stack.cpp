#include "core/stack.h"

#include "core/seed_util.h"

#include <fstream>
#include <sstream>
#include <stdexcept>

#include <nlohmann/json.hpp>

#include "core/preset_validation.h"
#include "grain/clarity.h"
#include "grain/crystal.h"
#include "grain/film_grain.h"
#include "grain/halation.h"
#include "grain/adjust_layers.h"
#include "grain/blur_layer.h"
#include "grain/high_pass.h"
#include "grain/bw_mixer.h"
#include "grain/ink_stipple.h"
#include "grain/pointillist.h"
#include "grain/salt_pepper.h"
#include "grain/spectral.h"
#include "grain/cellular_noise.h"
#include "grain/gabor_noise.h"
#include "grain/physical_grain.h"
#include "grain/wavelet_noise.h"
#include "grain/stochastic.h"
#include "grain/voronoi_stipple.h"

namespace grain {

namespace {

using nlohmann::json;

// Sliders documented as 0-100% in the UI accept either 0..1 or 0..100.
float pct(const json& v) {
    float f = v.get<float>();
    return f > 1.0f ? f / 100.0f : f;
}

uint64_t seedFromJson(const json& params) {
    return paramsSeed(params);
}

std::shared_ptr<const GrainModel> makeFilmGrain(const json& params) {
    FilmGrainParams p;
    p.stockProfile = params.value("stockProfile", std::string("custom"));
    FilmGrain::applyStockProfile(p);
    if (params.contains("iso")) p.iso = params["iso"].get<float>();
    if (params.contains("grainSize")) p.grainSizeUm = params["grainSize"].get<float>();
    if (params.contains("grainSizePx")) p.grainSizePx = params["grainSizePx"].get<float>();
    if (params.contains("colorSaturation")) p.colorSaturation = pct(params["colorSaturation"]);
    if (params.contains("amplitude")) p.amplitude = params["amplitude"].get<float>();
    if (params.contains("toneCurve")) p.toneCurve = curveFromJson(params["toneCurve"]);
    p.seed = seedFromJson(params);
    return std::make_shared<FilmGrain>(std::move(p));
}

std::shared_ptr<const GrainModel> makeWaveletNoise(const json& params) {
    WaveletNoiseParams p;
    p.featureSize = params.value("featureSize", p.featureSize);
    p.octaves = params.value("octaves", p.octaves);
    p.lacunarity = params.value("lacunarity", p.lacunarity);
    p.gain = params.value("gain", p.gain);
    p.amplitude = params.value("amplitude", p.amplitude);
    p.seed = seedFromJson(params);
    return std::make_shared<WaveletNoise>(std::move(p));
}

std::shared_ptr<const GrainModel> makeGaborNoise(const json& params) {
    GaborNoiseParams p;
    p.featureSize = params.value("featureSize", p.featureSize);
    p.frequency = params.value("frequency", p.frequency);
    p.angleDeg = params.value("angle", p.angleDeg);
    if (params.contains("orientationSpread"))
        p.orientationSpread = pct(params["orientationSpread"]);
    p.impulses = params.value("impulses", p.impulses);
    p.amplitude = params.value("amplitude", p.amplitude);
    p.seed = seedFromJson(params);
    return std::make_shared<GaborNoise>(std::move(p));
}

std::shared_ptr<const GrainModel> makeCellularNoise(const json& params) {
    CellularNoiseParams p;
    p.cellSize = params.value("cellSize", p.cellSize);
    if (params.contains("feature"))
        p.feature = cellularFeatureFromString(params["feature"].get<std::string>());
    if (params.contains("metric"))
        p.metric = cellularMetricFromString(params["metric"].get<std::string>());
    if (params.contains("jitter")) p.jitter = pct(params["jitter"]);
    p.amplitude = params.value("amplitude", p.amplitude);
    p.seed = seedFromJson(params);
    return std::make_shared<CellularNoise>(std::move(p));
}

std::shared_ptr<const GrainModel> makePhysicalGrain(const json& params) {
    PhysicalGrainParams p;
    p.grainSizeUm = params.value("grainSize", params.value("grainSizeUm", p.grainSizeUm));
    p.sizeVariation = params.value("sizeVariation", p.sizeVariation);
    p.samples = params.value("samples", p.samples);
    p.filterSigma = params.value("filterSigma", p.filterSigma);
    p.amplitude = params.value("amplitude", p.amplitude);
    p.seed = seedFromJson(params);
    return std::make_shared<PhysicalGrain>(std::move(p));
}

std::shared_ptr<const GrainModel> makeStochastic(const json& params) {
    StochasticParams p;
    p.density = params.value("density", p.density);
    p.discMin = params.value("discSizeMin", params.value("discMin", p.discMin));
    p.discMax = params.value("discSizeMax", params.value("discMax", p.discMax));
    p.colorNoise = params.value("colorNoise", p.colorNoise);
    if (params.contains("colorNoiseAmount")) p.colorNoiseAmount = pct(params["colorNoiseAmount"]);
    p.amplitude = params.value("amplitude", p.amplitude);
    p.seed = seedFromJson(params);
    return std::make_shared<Stochastic>(std::move(p));
}

std::shared_ptr<const GrainModel> makeSpectral(const json& params) {
    SpectralParams p;
    if (params.contains("spectrumType"))
        p.spectrum = spectrumTypeFromString(params["spectrumType"].get<std::string>());
    p.customExponent = params.value("customExponent", p.customExponent);
    p.freqLow = params.value("freqLow", p.freqLow);
    p.freqHigh = params.value("freqHigh", p.freqHigh);
    if (params.contains("anisotropy")) p.anisotropy = pct(params["anisotropy"]);
    p.angleDeg = params.value("angle", p.angleDeg);
    p.amplitude = params.value("amplitude", p.amplitude);
    p.toneModulate = params.value("amplitudeModulation", params.value("toneModulate", false));
    if (params.contains("toneCurve")) p.toneCurve = curveFromJson(params["toneCurve"]);
    p.seed = seedFromJson(params);
    return std::make_shared<Spectral>(std::move(p));
}

std::shared_ptr<const GrainModel> makeCrystal(const json& params) {
    CrystalParams p;
    p.grainSize = params.value("grainSize", p.grainSize);
    p.variability = params.value("variability", params.value("grainVariability", p.variability));
    p.nLayers = params.value("layers", params.value("nLayers", p.nLayers));
    p.filling = params.value("filling", p.filling);
    p.sensitivity = params.value("sensitivity", p.sensitivity);
    p.amplitude = params.value("amplitude", p.amplitude);
    p.seed = seedFromJson(params);
    return std::make_shared<Crystal>(std::move(p));
}

std::shared_ptr<const GrainModel> makeHalation(const json& params) {
    HalationParams p;
    if (params.contains("threshold")) p.threshold = pct(params["threshold"]);
    p.radiusUm = params.value("radius", params.value("radiusUm", p.radiusUm));
    p.radiusPx = params.value("radiusPx", p.radiusPx);
    if (params.contains("strength")) p.strength = params["strength"].get<float>();
    p.knee = params.value("knee", p.knee);
    if (params.contains("tint") && params["tint"].is_array() &&
        params["tint"].size() == 3) {
        p.tintR = params["tint"][0].get<float>();
        p.tintG = params["tint"][1].get<float>();
        p.tintB = params["tint"][2].get<float>();
    }
    return std::make_shared<Halation>(std::move(p));
}

std::shared_ptr<const GrainModel> makePointillist(const json& params) {
    PointillistParams p;
    if (params.contains("markType"))
        p.markType = markTypeFromString(params["markType"].get<std::string>());
    p.sizeMin = params.value("sizeMin", p.sizeMin);
    p.sizeMax = params.value("sizeMax", p.sizeMax);
    p.vertices = params.value("vertices", p.vertices);
    p.angleDeg = params.value("angle", p.angleDeg);
    p.angleRange = params.value("angleRange", p.angleRange);
    if (params.contains("warp")) // legacy single value: fixed warp
        p.warpMin = p.warpMax = pct(params["warp"]);
    if (params.contains("warpMin")) p.warpMin = pct(params["warpMin"]);
    if (params.contains("warpMax")) p.warpMax = pct(params["warpMax"]);
    p.lengthMin = params.value("lengthMin", p.lengthMin);
    p.lengthMax = params.value("lengthMax", p.lengthMax);
    p.segments = params.value("segments", p.segments);
    p.radial = params.value("radial", p.radial);
    p.spacingMin = params.value("spacingMin", p.spacingMin);
    p.spacingMax = params.value("spacingMax", p.spacingMax);
    p.invertTone = params.value("invertTone", p.invertTone);
    p.phases = params.value("phases", p.phases);
    if (params.contains("colorMode"))
        p.colorMode =
            markColorModeFromString(params["colorMode"].get<std::string>());
    if (params.contains("jitter")) p.jitter = pct(params["jitter"]);
    p.buckets = params.value("buckets", p.buckets);
    if (params.contains("bucketSaturation"))
        p.bucketSaturation = pct(params["bucketSaturation"]);
    auto readRgb = [&](const char* key, float* dst) {
        if (params.contains(key) && params[key].is_array() &&
            params[key].size() == 3)
            for (int c = 0; c < 3; ++c) dst[c] = params[key][c].get<float>();
    };
    readRgb("markColor", p.markColor);
    readRgb("background", p.background);
    p.overpaint = params.value("overpaint", p.overpaint);
    p.seed = seedFromJson(params);
    return std::make_shared<Pointillist>(std::move(p));
}

std::shared_ptr<const GrainModel> makeInkStipple(const json& params) {
    InkStippleParams p;
    p.blurRadius = params.value("blurRadius", p.blurRadius);
    if (params.contains("lift")) p.lift = pct(params["lift"]);
    if (params.contains("noiseType"))
        p.noiseType =
            stippleNoiseFromString(params["noiseType"].get<std::string>());
    p.noiseScale = params.value("noiseScale", p.noiseScale);
    // noiseAmount is a plain 0..2 gain, not a percentage — unlike lift
    // above, it must never go through pct()'s >1-means-percent scaling.
    p.noiseAmount = params.value("noiseAmount", p.noiseAmount);
    p.minRadius = params.value("minRadius", p.minRadius);
    p.rippleAmount = params.value("rippleAmount", p.rippleAmount);
    p.rippleScale = params.value("rippleScale", p.rippleScale);
    p.sharpen = params.value("sharpen", p.sharpen);
    if (params.contains("inkMode"))
        p.inkMode = inkColorModeFromString(params["inkMode"].get<std::string>());
    auto readRgb = [&](const char* key, float* dst) {
        if (params.contains(key) && params[key].is_array() &&
            params[key].size() == 3)
            for (int c = 0; c < 3; ++c) dst[c] = params[key][c].get<float>();
    };
    readRgb("ink", p.ink);
    readRgb("paper", p.paper);
    p.overpaint = params.value("overpaint", p.overpaint);
    p.seed = seedFromJson(params);
    return std::make_shared<InkStipple>(std::move(p));
}

std::shared_ptr<const GrainModel> makeBlur(const json& params) {
    BlurLayerParams p;
    if (params.contains("mode"))
        p.mode = blurModeFromString(params["mode"].get<std::string>());
    p.radius = params.value("radius", p.radius);
    p.angle = params.value("angle", p.angle);
    if (params.contains("threshold")) p.threshold = pct(params["threshold"]);
    p.highlightBoost = params.value("highlightBoost", p.highlightBoost);
    return std::make_shared<BlurLayer>(p);
}

std::shared_ptr<const GrainModel> makeVoronoiStipple(const json& params) {
    VoronoiStippleParams p;
    p.spacing = params.value("spacing", p.spacing);
    p.iterations = params.value("iterations", p.iterations);
    p.samples = params.value("samples", p.samples);
    p.dotScale = params.value("dotScale", p.dotScale);
    p.minRadius = params.value("minRadius", p.minRadius);
    p.maxRadius = params.value("maxRadius", p.maxRadius);
    if (params.contains("jitter")) p.jitter = pct(params["jitter"]);
    p.gamma = params.value("gamma", p.gamma);
    p.invertTone = params.value("invertTone", p.invertTone);
    if (params.contains("placement"))
        p.placement =
            voronoiPlacementFromString(params["placement"].get<std::string>());
    p.hysteresis = params.value("hysteresis", p.hysteresis);
    p.hysteresisDelta = params.value("hysteresisDelta", p.hysteresisDelta);
    if (params.contains("inkMode"))
        p.inkMode = voronoiInkFromString(params["inkMode"].get<std::string>());
    auto readRgb = [&](const char* key, float* dst) {
        if (params.contains(key) && params[key].is_array() &&
            params[key].size() == 3)
            for (int c = 0; c < 3; ++c) dst[c] = params[key][c].get<float>();
    };
    readRgb("ink", p.ink);
    readRgb("paper", p.paper);
    p.overpaint = params.value("overpaint", p.overpaint);
    p.seed = seedFromJson(params);
    return std::make_shared<VoronoiStipple>(std::move(p));
}

std::shared_ptr<const GrainModel> makeSaltPepper(const json& params) {
    SaltPepperParams p;
    if (params.contains("amount")) p.amount = pct(params["amount"]);
    if (params.contains("balance")) p.balance = pct(params["balance"]);
    p.size = params.value("size", p.size);
    p.colorful = params.value("colorful", p.colorful);
    p.seed = seedFromJson(params);
    return std::make_shared<SaltPepper>(p);
}

// Parses the optional "base" object: point ops into stack.pointOps,
// clarity/halation into hidden layers prepended to the grain stack.
void parseBase(const json& base, GrainStack& stack) {
    BasePointOps& ops = stack.pointOps;
    // Absent (legacy presets) => 1 => bit-identical interleaved order.
    ops.lookVersion = base.value("lookVersion", 1);
    if (base.contains("whiteBalance")) {
        const json& wb = base["whiteBalance"];
        ops.temp = wb.value("temp", 0.0f);
        ops.tint = wb.value("tint", 0.0f);
    }
    ops.gamma = base.value("gamma", 1.0f);
    auto parseLevels = [](const json& lv, ChannelLevels& out) {
        out.inBlack = lv.value("inBlack", 0.0f);
        out.inWhite = lv.value("inWhite", 1.0f);
        out.gamma = lv.value("gamma", 1.0f);
        out.outBlack = lv.value("outBlack", 0.0f);
        out.outWhite = lv.value("outWhite", 1.0f);
    };
    if (base.contains("levels")) {
        const json& lv = base["levels"];
        parseLevels(lv, ops.levels);
        const char* chKeys[3] = {"red", "green", "blue"};
        for (int c = 0; c < 3; ++c)
            if (lv.contains(chKeys[c]) && lv[chKeys[c]].is_object())
                parseLevels(lv[chKeys[c]], ops.levelsCh[c]);
    }
    ops.brightness = base.value("brightness", 0.0f);
    ops.contrast = base.value("contrast", 0.0f);
    ops.highlights = base.value("highlights", 0.0f);
    ops.shadows = base.value("shadows", 0.0f);
    if (base.contains("hdr") && base["hdr"].is_object()) {
        const json& h = base["hdr"];
        ops.hdrHighlight = h.value("highlight", 0.0f);
        ops.hdrShadow = h.value("shadow", 0.0f);
        ops.hdrWhite = h.value("white", 0.0f);
        ops.hdrBlack = h.value("black", 0.0f);
    }
    ops.saturation = base.value("saturation", 0.0f);
    ops.vibrancy = base.value("vibrancy", 0.0f);
    if (base.contains("curve")) ops.curve = curveFromJson(base["curve"]);
    if (base.contains("curveLuma")) ops.curveLuma = curveFromJson(base["curveLuma"]);
    const char* curveKeys[3] = {"curveRed", "curveGreen", "curveBlue"};
    for (int c = 0; c < 3; ++c)
        if (base.contains(curveKeys[c]))
            ops.curveCh[c] = curveFromJson(base[curveKeys[c]]);

    if (base.contains("clarity")) {
        const json& cj = base["clarity"];
        ClarityParams cp;
        cp.amount = cj.is_number() ? cj.get<float>() : cj.value("amount", 0.0f);
        if (cj.is_object()) cp.radiusUm = cj.value("radius", cp.radiusUm);
        if (cp.amount != 0.0f) {
            GrainLayer l;
            l.type = "clarity";
            l.model = std::make_shared<Clarity>(std::move(cp));
            l.blendMode = BlendMode::Add;
            stack.layers.push_back(std::move(l));
        }
    }
    if (base.contains("halation") && base["halation"].is_object()) {
        const json& hj = base["halation"];
        if (hj.value("enabled", true)) {
            GrainLayer l;
            l.type = "halation";
            l.model = makeHalation(hj);
            l.blendMode = BlendMode::Screen;
            if (hj.contains("opacity")) l.opacity = pct(hj["opacity"]);
            stack.layers.push_back(std::move(l));
        }
    }
}

} // namespace

Curve curveFromJson(const nlohmann::json& j) {
    std::vector<CurvePoint> pts;
    for (const auto& p : j) {
        if (p.is_array() && p.size() == 2)
            pts.push_back({p[0].get<float>(), p[1].get<float>()});
        else if (p.is_object())
            pts.push_back({p.at("x").get<float>(), p.at("y").get<float>()});
    }
    if (pts.size() < 2) throw std::runtime_error("toneCurve needs >= 2 points");
    return Curve(std::move(pts));
}

GrainStack loadStackFromJson(const std::string& jsonText) {
    json root = json::parse(jsonText);
    // canonicalizePreset() is the single validation boundary: it rejects
    // malformed shapes/enums that this construction loop would otherwise
    // silently ignore or truncate, and fills in every value the engine
    // structs below default implicitly. It never constructs a GrainModel,
    // so this remains the only place stacks are actually built.
    CanonicalPreset canonical = canonicalizePreset(root);
    const json& croot = canonical.json;

    GrainStack stack;
    stack.name = croot.value("name", std::string("untitled"));
    if (croot.contains("base") && croot["base"].is_object())
        parseBase(croot["base"], stack);

    for (const auto& jl : croot["grainLayers"]) {
        GrainLayer layer;
        layer.type = jl.at("type").get<std::string>();
        const json params = jl.value("parameters", json::object());
        if (layer.type == "filmGrain") layer.model = makeFilmGrain(params);
        else if (layer.type == "physicalGrain") layer.model = makePhysicalGrain(params);
        else if (layer.type == "waveletNoise") layer.model = makeWaveletNoise(params);
        else if (layer.type == "gaborNoise") layer.model = makeGaborNoise(params);
        else if (layer.type == "cellularNoise") layer.model = makeCellularNoise(params);
        else if (layer.type == "stochastic") layer.model = makeStochastic(params);
        else if (layer.type == "spectral") layer.model = makeSpectral(params);
        else if (layer.type == "crystal") layer.model = makeCrystal(params);
        else if (layer.type == "halation") layer.model = makeHalation(params);
        else if (layer.type == "pointillist")
            layer.model = makePointillist(params);
        else if (layer.type == "inkStipple")
            layer.model = makeInkStipple(params);
        else if (layer.type == "voronoiStipple")
            layer.model = makeVoronoiStipple(params);
        else if (layer.type == "blur") layer.model = makeBlur(params);
        else if (layer.type == "highPass") {
            HighPassParams hp;
            hp.radius = params.value("radius", hp.radius);
            hp.amount = params.value("amount", hp.amount);
            layer.model = std::make_shared<HighPassLayer>(hp);
        }
        else if (layer.type == "saltPepper")
            layer.model = makeSaltPepper(params);
        else if (layer.type == "blackWhite") {
            BwMixerParams bw;
            bw.reds = params.value("reds", bw.reds);
            bw.yellows = params.value("yellows", bw.yellows);
            bw.greens = params.value("greens", bw.greens);
            bw.cyans = params.value("cyans", bw.cyans);
            bw.blues = params.value("blues", bw.blues);
            bw.magentas = params.value("magentas", bw.magentas);
            layer.adjustment = std::make_shared<BwMixer>(bw);
        } else if (layer.type == "invert") {
            layer.adjustment = std::make_shared<InvertAdjust>(
                params.value("amount", 1.0f));
        } else if (layer.type == "hueSat") {
            HueSatParams hs;
            hs.hue = params.value("hue", hs.hue);
            hs.saturation = params.value("saturation", hs.saturation);
            hs.vibrancy = params.value("vibrancy", hs.vibrancy);
            hs.lightness = params.value("lightness", hs.lightness);
            layer.adjustment = std::make_shared<HueSatAdjust>(hs);
        } else if (layer.type == "gradientMap") {
            GradientMapParams gm;
            auto readCol = [&](const char* key, float* dst) {
                if (params.contains(key) && params[key].is_array() &&
                    params[key].size() == 3)
                    for (int i = 0; i < 3; ++i)
                        dst[i] = params[key][i].get<float>();
            };
            readCol("shadowColor", gm.shadow);
            readCol("midColor", gm.mid);
            readCol("highColor", gm.high);
            gm.midPos = params.value("midPos", gm.midPos);
            layer.adjustment = std::make_shared<GradientMapAdjust>(gm);
        } else
            throw std::runtime_error(
                "unknown grain layer type \"" + layer.type +
                "\" (supported: filmGrain, physicalGrain, waveletNoise, gaborNoise, "
                "cellularNoise, stochastic, spectral, crystal, "
                "halation, pointillist, inkStipple, voronoiStipple, blur, "
                "highPass, saltPepper, blackWhite, invert, hueSat, "
                "gradientMap)");
        if (jl.contains("opacity")) layer.opacity = pct(jl["opacity"]);
        // Halation is a glow: screen (lighten-only) is its natural default.
        std::string defaultBlend = layer.type == "halation"   ? "screen"
                                   : layer.type == "highPass" ? "overlay"
                                                              : "add";
        layer.blendMode = blendModeFromString(jl.value("blendMode", defaultBlend));
        layer.enabled = jl.value("enabled", true);
        // Context-reading (tap) layers default to serial chaining — the
        // Photoshop expectation; parallel taps from the source are the
        // explicit opt-in ("input": "original").
        bool tapDefault = layer.type == "halation" ||
                          layer.type == "pointillist" ||
                          layer.type == "inkStipple" ||
                          layer.type == "voronoiStipple" ||
                          layer.type == "blur" || layer.type == "highPass";
        layer.fromComposite =
            jl.value("input", tapDefault ? std::string("composite")
                                         : std::string("original")) ==
            "composite";
        auto readRamp = [&](const char* key, float* dst) {
            if (jl.contains("blendIf") && jl["blendIf"].contains(key) &&
                jl["blendIf"][key].is_array() &&
                jl["blendIf"][key].size() == 4)
                for (int i = 0; i < 4; ++i) {
                    float v = jl["blendIf"][key][i].get<float>();
                    dst[i] = v > 1.0f ? v / 255.0f : v; // accept PS 0-255
                }
        };
        readRamp("this", layer.blendIfThis);
        readRamp("underlying", layer.blendIfUnder);
        layer.shadowGrain = jl.value("shadows", 1.0f);
        layer.highlightGrain = jl.value("highlights", 1.0f);
        if (jl.contains("channelGains") && jl["channelGains"].is_array() &&
            jl["channelGains"].size() == 3)
            for (int c = 0; c < 3; ++c)
                layer.channelGain[c] = jl["channelGains"][c].get<float>();
        stack.layers.push_back(std::move(layer));
    }
    return stack;
}

GrainStack loadStackFromFile(const std::string& path) {
    std::ifstream f(path);
    if (!f) throw std::runtime_error("cannot open preset: " + path);
    std::stringstream ss;
    ss << f.rdbuf();
    return loadStackFromJson(ss.str());
}

} // namespace grain
