// Engine correctness tests. The headline test is tile invariance: rendering
// with different tile sizes must produce bit-identical output, which proves
// the out-of-core pipeline is seam-free by construction.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "core/base_adjust.h"
#include "core/blend.h"
#include "core/blendif_order.h"
#include "core/color.h"
#include "core/curve.h"
#include "core/gesture_commit.h"
#include "core/levels_edit.h"
#include "core/numeric_control.h"
#include "core/param_json.h"
#include "core/numeric_edit.h"
#include "core/parameter_spec.h"
#include "core/pipeline.h"
#include "core/rng.h"
#include "core/seed_util.h"
#include "core/source_document.h"
#include "core/stack.h"
#include "grain/adjust_layers.h"
#include "grain/blur_layer.h"
#include "grain/film_grain.h"
#include "grain/high_pass.h"
#include "grain/voronoi_stipple.h"
#include "gpu/voronoi_gpu.h"

using namespace grain;

namespace {

int failures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            ++failures;                                                      \
        }                                                                    \
    } while (0)

const char* kPresetJson = R"({
  "name": "test",
  "base": {
    "gamma": 1.2,
    "contrast": 0.15,
    "whiteBalance": {"temp": 0.2},
    "clarity": {"amount": 0.4, "radius": 400}
  },
  "grainLayers": [
    {"type": "filmGrain",
     "parameters": {"stockProfile": "kodakPortra400", "iso": 800,
                    "colorSaturation": 60, "seed": 42},
     "opacity": 0.8, "blendMode": "add"},
    {"type": "stochastic",
     "parameters": {"density": 0.4, "discSizeMin": 1, "discSizeMax": 6,
                    "colorNoise": true, "seed": 7},
     "opacity": 0.5, "blendMode": "softLight"},
    {"type": "spectral",
     "parameters": {"spectrumType": "blue", "freqLow": 0.05, "freqHigh": 0.5,
                    "anisotropy": 30, "angle": 45, "seed": 9},
     "opacity": 0.4, "blendMode": "overlay"},
    {"type": "crystal",
     "parameters": {"grainSize": 1.6, "layers": 5, "filling": 0.5,
                    "sensitivity": 0.5, "seed": 11},
     "opacity": 0.3, "blendMode": "add"},
    {"type": "halation",
     "parameters": {"threshold": 0.7, "radiusPx": 12, "strength": 0.8,
                    "tint": [1.0, 0.3, 0.12]},
     "opacity": 0.8,
     "shadows": 1.2, "highlights": 0.9, "channelGains": [1.0, 0.8, 1.1]},
    {"type": "pointillist",
     "parameters": {"markType": "dot", "sizeMin": 1, "sizeMax": 2,
                    "spacingMin": 3, "spacingMax": 14, "colorMode": "buckets",
                    "overpaint": true, "seed": 21},
     "opacity": 0.35, "blendMode": "add"},
    {"type": "inkStipple",
     "parameters": {"blurRadius": 2, "lift": 0.3, "minRadius": 1,
                    "rippleAmount": 1.5, "seed": 33},
     "opacity": 0.25, "blendMode": "add"},
    {"type": "blackWhite",
     "parameters": {"reds": 1.2, "yellows": -0.4},
     "opacity": 0.3}
  ]
})";

// Padded RGB context for the MemReader gradient after base point ops.
std::vector<float> gradientPaddedColor(const GrainStack& stack, int64_t x0,
                                       int64_t y0, int w, int h, int margin,
                                       int64_t imgW) {
    (void)y0;
    int pw = w + 2 * margin, ph = h + 2 * margin;
    std::vector<float> px(static_cast<size_t>(pw) * ph * 3);
    for (int y = 0; y < ph; ++y)
        for (int x = 0; x < pw; ++x) {
            int64_t gx = std::clamp<int64_t>(x0 - margin + x, 0, imgW - 1);
            float v = static_cast<float>(gx) / static_cast<float>(imgW - 1);
            for (int c = 0; c < 3; ++c)
                px[(static_cast<size_t>(y) * pw + x) * 3 + c] = v;
        }
    stack.pointOps.apply(px.data(), pw * ph, 3);
    return px;
}

// Padded input luma for the MemReader gradient (value = x/(w-1) in every
// channel) after the stack's base point ops, matching the pipeline's
// edge-clamped plane construction.
std::vector<float> gradientPaddedLuma(const GrainStack& stack, int64_t x0,
                                      int64_t y0, int w, int h, int margin,
                                      int64_t imgW, int64_t imgH) {
    (void)y0;
    (void)imgH;
    int pw = w + 2 * margin, ph = h + 2 * margin;
    std::vector<float> px(static_cast<size_t>(pw) * ph * 3);
    for (int y = 0; y < ph; ++y)
        for (int x = 0; x < pw; ++x) {
            int64_t gx = std::clamp<int64_t>(x0 - margin + x, 0, imgW - 1);
            float v = static_cast<float>(gx) / static_cast<float>(imgW - 1);
            for (int c = 0; c < 3; ++c)
                px[(static_cast<size_t>(y) * pw + x) * 3 + c] = v;
        }
    stack.pointOps.apply(px.data(), pw * ph, 3);
    std::vector<float> luma(static_cast<size_t>(pw) * ph);
    for (size_t i = 0; i < luma.size(); ++i)
        luma[i] = 0.2126f * px[i * 3] + 0.7152f * px[i * 3 + 1] +
                  0.0722f * px[i * 3 + 2];
    return luma;
}

// In-memory reader/writer to exercise the pipeline without touching disk.
class MemReader final : public ImageReader {
public:
    MemReader(int64_t w, int64_t h, int ch) {
        info_.width = w;
        info_.height = h;
        info_.channels = ch;
        info_.bitDepth = 16;
        data_.resize(static_cast<size_t>(w) * h * ch);
        for (int64_t y = 0; y < h; ++y)
            for (int64_t x = 0; x < w; ++x)
                for (int c = 0; c < ch; ++c)
                    data_[(static_cast<size_t>(y) * w + x) * ch + c] =
                        static_cast<float>(x) / static_cast<float>(w - 1);
    }
    const ImageInfo& info() const override { return info_; }
    void readRows(int count, float* dst) override {
        size_t n = static_cast<size_t>(count) * info_.width * info_.channels;
        std::memcpy(dst, data_.data() + pos_, n * sizeof(float));
        pos_ += n;
    }
    void rewind() { pos_ = 0; }

private:
    ImageInfo info_;
    std::vector<float> data_;
    size_t pos_ = 0;
};

class MemWriter final : public ImageWriter {
public:
    std::vector<float> data;
    void writeRows(int count, const float* src) override {
        data.insert(data.end(), src, src + static_cast<size_t>(count) * rowVals);
    }
    void finish() override {}
    size_t rowVals = 0;
};

std::vector<float> runPipeline(int tileSize, uint64_t seedOffset = 0) {
    GrainStack stack = loadStackFromJson(kPresetJson);
    (void)seedOffset;
    MemReader reader(200, 160, 3);
    MemWriter writer;
    writer.rowVals = 200 * 3;
    ColorManager cm({}, 3);
    PipelineOptions opt;
    opt.tileSize = tileSize;
    opt.threads = 2;
    applyGrain(reader, writer, stack, cm, opt);
    return writer.data;
}

void testRngDeterminism() {
    CHECK(hashCoords(1, 5, -7, 3) == hashCoords(1, 5, -7, 3));
    CHECK(hashCoords(1, 5, -7, 3) != hashCoords(2, 5, -7, 3));
    CHECK(hashCoords(1, 5, -7, 3) != hashCoords(1, -7, 5, 3));
    float u = u01(hashCoords(99, 1, 2));
    CHECK(u >= 0.0f && u < 1.0f);

    // gaussian sanity: mean ~0, std ~1 over many coordinate hashes
    double sum = 0, sum2 = 0;
    const int n = 100000;
    for (int i = 0; i < n; ++i) {
        float g = gauss(hashCoords(123, i, i * 31 + 1));
        sum += g;
        sum2 += static_cast<double>(g) * g;
    }
    double mean = sum / n;
    double std = std::sqrt(sum2 / n - mean * mean);
    CHECK(std::abs(mean) < 0.02);
    CHECK(std::abs(std - 1.0) < 0.03);
}

void testColorRoundTrip() {
    for (int i = 0; i <= 1000; ++i) {
        float v = static_cast<float>(i) / 1000.0f;
        float rt = linearToSrgb(srgbToLinear(v));
        CHECK(std::abs(rt - v) < 1e-5f);
    }
}

void testCurve() {
    Curve c = Curve::midtonePeak(0.5f);
    CHECK(std::abs(c.eval(0.5f) - 1.0f) < 0.05f);
    CHECK(c.eval(0.0f) < 0.05f);
    CHECK(c.eval(1.0f) < 0.05f);
    Curve user({{0.0f, 0.2f}, {1.0f, 0.8f}});
    CHECK(std::abs(user.eval(0.5f) - 0.5f) < 1e-5f);
    CHECK(std::abs(user.eval(-1.0f) - 0.2f) < 1e-6f);

    // curveFromJson is the one canonical point parser shared by the engine
    // (base curve parsing) and the GUI curve editor (main_window.cpp): the
    // pair [x, y] and object {x, y} forms must produce identical curves,
    // and the point-count guard must reject a degenerate single-point curve.
    Curve fromPairs = curveFromJson(
        nlohmann::json::parse(R"([[0.0, 0.2], [0.5, 0.6], [1.0, 0.8]])"));
    Curve fromObjects = curveFromJson(nlohmann::json::parse(
        R"([{"x":0.0,"y":0.2}, {"x":0.5,"y":0.6}, {"x":1.0,"y":0.8}])"));
    CHECK(fromPairs.points().size() == fromObjects.points().size());
    for (float t : {0.0f, 0.25f, 0.5f, 0.75f, 1.0f})
        CHECK(std::abs(fromPairs.eval(t) - fromObjects.eval(t)) < 1e-6f);
    // Canonical knot set (Task 47): non-finite dropped, sorted, duplicate x
    // resolved to the FIRST knot in input order, valid close knots kept.
    {
        std::vector<CurvePoint> in = {{1.0f, 1.0f}, {0.5f, 0.2f}, {0.0f, 0.0f},
                                      {0.5f, 0.9f}, {std::nanf(""), 0.3f}};
        auto c2 = canonicalCurvePoints(in);
        CHECK(c2.size() == 3);
        CHECK(c2[1].x == 0.5f && c2[1].y == 0.2f); // first duplicate wins
        CHECK(c2[0].x < c2[1].x && c2[1].x < c2[2].x);
        // Engine and editor consume the identical set.
        Curve eng(in);
        CHECK(eng.points().size() == c2.size());
        for (size_t i = 0; i < c2.size(); ++i)
            CHECK(eng.points()[i].x == c2[i].x && eng.points()[i].y == c2[i].y);
        // Closely spaced valid knots are not thinned or re-spaced.
        auto close = canonicalCurvePoints(
            {{0.0f, 0.0f}, {0.5f, 0.4f}, {0.505f, 0.5f}, {0.51f, 0.6f}, {1.0f, 1.0f}});
        CHECK(close.size() == 5);
    }
    // Drag interval never has lo > hi (std::clamp precondition), even for
    // the .500/.505/.510 knots the old fixed 0.01 spacing inverted.
    {
        double lo = 0, hi = 0;
        curveKnotDragInterval(0.500, 0.510, 0.505, lo, hi);
        CHECK(lo <= hi);
        CHECK(lo > 0.500 && hi < 0.510);
        // No room between neighbours: x is held fixed.
        curveKnotDragInterval(0.5, 0.5 + 2e-6, 0.5 + 1e-6, lo, hi);
        CHECK(lo == hi && lo == 0.5 + 1e-6);
        // Wide gap: the knot can still travel nearly the whole interval.
        curveKnotDragInterval(0.0, 1.0, 0.5, lo, hi);
        CHECK(lo < 0.001 && hi > 0.999);
    }

    bool threw = false;
    try {
        curveFromJson(nlohmann::json::parse(R"([[0.0, 0.2]])"));
    } catch (const std::exception&) {
        threw = true;
    }
    CHECK(threw);
}

void testBlendIdentity() {
    // Zero grain must be a no-op for every mode.
    for (BlendMode m : {BlendMode::Add, BlendMode::Overlay, BlendMode::SoftLight,
                        BlendMode::HardLight, BlendMode::Screen, BlendMode::Multiply}) {
        for (float b : {0.0f, 0.25f, 0.5f, 0.75f, 1.0f})
            CHECK(std::abs(blend(m, b, 0.0f) - b) < 1e-5f);
    }
}

void testPresetParsing() {
    GrainStack stack = loadStackFromJson(kPresetJson);
    // base clarity becomes a hidden layer at the front of the stack
    CHECK(stack.layers.size() == 9);
    CHECK(stack.layers[8].adjustment != nullptr); // blackWhite mixer
    CHECK(stack.layers[8].model == nullptr);
    CHECK(stack.layers[0].type == "clarity");
    CHECK(stack.layers[1].type == "filmGrain");
    CHECK(std::abs(stack.layers[1].opacity - 0.8f) < 1e-6f);
    CHECK(stack.layers[2].blendMode == BlendMode::SoftLight);
    CHECK(stack.layers[5].blendMode == BlendMode::Screen); // halation default
    CHECK(std::abs(stack.layers[5].shadowGrain - 1.2f) < 1e-6f);
    CHECK(std::abs(stack.layers[5].channelGain[1] - 0.8f) < 1e-6f);
    CHECK(!stack.pointOps.isIdentity());

    bool threw = false;
    try {
        loadStackFromJson(R"({"grainLayers": [{"type": "nope"}]})");
    } catch (const std::exception&) {
        threw = true;
    }
    CHECK(threw);
}

void testDeterminismAndTileInvariance() {
    std::vector<float> a = runPipeline(64);
    std::vector<float> b = runPipeline(64);
    CHECK(a == b); // same seed, same output, bit-exact

    // Different tile sizes must not change a single pixel: proves the
    // streaming pipeline is seam-free.
    std::vector<float> c = runPipeline(128);
    std::vector<float> d = runPipeline(512);
    CHECK(a == c);
    CHECK(a == d);

    // And the grain actually did something.
    MemReader clean(200, 160, 3);
    std::vector<float> orig(static_cast<size_t>(200) * 160 * 3);
    clean.readRows(160, orig.data());
    CHECK(a != orig);
}

void testRegionMatchesPipeline() {
    // The GUI crop renderer must produce exactly the same pixels as the
    // streaming export pipeline — including for multi-pass stacks (tap
    // layers now default to composite routing).
    GrainStack stack = loadStackFromJson(kPresetJson);
    std::vector<float> full = runPipeline(64);

    const int64_t x0 = 37, y0 = 11;
    const int w = 90, h = 100;
    int grow = stackTotalGrow(stack, 200);
    int bw = w + 2 * grow, bh = h + 2 * grow;
    std::vector<float> big(static_cast<size_t>(bw) * bh * 3);
    for (int y = 0; y < bh; ++y)
        for (int x = 0; x < bw; ++x) {
            int64_t gx = std::clamp<int64_t>(x0 - grow + x, 0, 199);
            for (int c = 0; c < 3; ++c)
                big[(static_cast<size_t>(y) * bw + x) * 3 + c] =
                    static_cast<float>(gx) / 199.0f;
        }
    stack.pointOps.apply(big.data(), bw * bh, 3);
    RenderRegion core{x0, y0, w, h, 200, 160};
    renderStackOnCrop(big.data(), core, 3, stack, 64, 2);

    bool equal = true;
    for (int y = 0; y < h && equal; ++y)
        for (int x = 0; x < w * 3; ++x)
            if (big[(static_cast<size_t>(grow + y) * bw + grow) * 3 + x] !=
                full[(static_cast<size_t>(y0 + y) * 200 + x0) * 3 + x]) {
                equal = false;
                break;
            }
    CHECK(equal);
}

void testBasePointOps() {
    // Defaults are an exact no-op.
    BasePointOps identity;
    CHECK(identity.isIdentity());
    std::vector<float> px = {0.1f, 0.4f, 0.9f, 0.25f, 0.5f, 0.75f};
    std::vector<float> orig = px;
    identity.apply(px.data(), 2, 3);
    CHECK(px == orig);

    // Gamma > 1 lifts midtones, keeps endpoints fixed.
    BasePointOps g;
    g.gamma = 2.0f;
    std::vector<float> tones = {0.0f, 0.5f, 1.0f};
    g.apply(tones.data(), 3, 1);
    CHECK(tones[0] == 0.0f);
    CHECK(tones[1] > 0.6f);
    CHECK(std::abs(tones[2] - 1.0f) < 1e-6f);

    // Highlight-preserving brightness: white stays exactly white.
    BasePointOps b;
    b.brightness = 0.8f;
    std::vector<float> hi = {0.5f, 1.0f};
    b.apply(hi.data(), 2, 1);
    CHECK(hi[0] > 0.5f);
    CHECK(std::abs(hi[1] - 1.0f) < 1e-6f);

    // Saturation -1 fully desaturates to luma.
    BasePointOps s;
    s.saturation = -1.0f;
    std::vector<float> col = {0.8f, 0.2f, 0.1f};
    s.apply(col.data(), 1, 3);
    CHECK(std::abs(col[0] - col[1]) < 1e-5f && std::abs(col[1] - col[2]) < 1e-5f);

    // Levels remap black/white points.
    BasePointOps lv;
    lv.levels.inBlack = 0.1f;
    lv.levels.inWhite = 0.9f;
    std::vector<float> e = {0.1f, 0.9f};
    lv.apply(e.data(), 2, 1);
    CHECK(e[0] < 1e-6f && e[1] > 1.0f - 1e-6f);

    // Per-channel levels touch only their channel.
    BasePointOps chl;
    chl.levelsCh[2].inWhite = 0.5f; // blue boost
    std::vector<float> cpx = {0.4f, 0.4f, 0.4f};
    chl.apply(cpx.data(), 1, 3);
    CHECK(cpx[0] == 0.4f && cpx[1] == 0.4f);
    CHECK(std::abs(cpx[2] - 0.8f) < 1e-5f);

    // Luma curve lifts all channels together (additive shift).
    BasePointOps lc;
    lc.curveLuma = Curve({{0.0f, 0.0f}, {0.5f, 0.7f}, {1.0f, 1.0f}});
    std::vector<float> lpx = {0.5f, 0.5f, 0.5f};
    lc.apply(lpx.data(), 1, 3);
    CHECK(lpx[0] > 0.65f && std::abs(lpx[0] - lpx[2]) < 1e-5f);

    // PCHIP smooth curve stays monotone and hits its points.
    Curve smooth({{0.0f, 0.0f}, {0.25f, 0.15f}, {0.75f, 0.85f}, {1.0f, 1.0f}});
    CHECK(std::abs(smooth.eval(0.25f) - 0.15f) < 1e-5f);
    float prev = -1.0f;
    bool monotone = true;
    for (int i = 0; i <= 100; ++i) {
        float v = smooth.eval(static_cast<float>(i) / 100.0f);
        if (v < prev - 1e-6f) monotone = false;
        prev = v;
    }
    CHECK(monotone);
}

void testLayerResponseControls() {
    // shadows=0, highlights=2: grain vanishes on the dark side and is
    // strong on the bright side. channelGains [0,0,1]: only blue carries it.
    GrainStack stack = loadStackFromJson(R"({"grainLayers": [
        {"type": "spectral",
         "parameters": {"spectrumType": "white", "freqLow": 0.1,
                        "freqHigh": 0.5, "amplitude": 2.0, "seed": 3},
         "opacity": 1.0,
         "shadows": 0.0, "highlights": 2.0, "channelGains": [0, 0, 1]}
    ]})");
    MemReader reader(200, 160, 3);
    MemWriter writer;
    writer.rowVals = 200 * 3;
    ColorManager cm({}, 3);
    PipelineOptions opt;
    opt.tileSize = 64;
    applyGrain(reader, writer, stack, cm, opt);

    auto dev = [&](int xlo, int xhi, int c) {
        double sum = 0;
        int n = 0;
        for (int y = 0; y < 160; ++y)
            for (int x = xlo; x < xhi; ++x, ++n)
                sum += std::abs(
                    writer.data[(static_cast<size_t>(y) * 200 + x) * 3 + c] -
                    static_cast<float>(x) / 199.0f);
        return sum / n;
    };
    // Tone ramp: shadow grain far weaker than highlight grain.
    CHECK(dev(0, 20, 2) < dev(150, 190, 2) / 5.0);
    CHECK(dev(150, 190, 2) > 0.01);  // bright side, blue: strong grain
    CHECK(dev(150, 190, 0) < 1e-6);  // red gain 0: bit-exact untouched
    CHECK(dev(150, 190, 1) < 1e-6);  // green gain 0: bit-exact untouched
}

void testInkStipple() {
    // Thresholded-noise stipple on the gradient: heavy ink coverage on the
    // dark side, mostly paper on the bright side, organic mid transition.
    GrainStack stack = loadStackFromJson(R"({"grainLayers": [
        {"type": "inkStipple",
         "parameters": {"blurRadius": 2, "lift": 0.3, "noiseAmount": 1.0,
                        "minRadius": 1.5, "rippleAmount": 2, "seed": 5},
         "opacity": 1.0, "blendMode": "add"}
    ]})");
    MemReader reader(200, 160, 3);
    MemWriter writer;
    writer.rowVals = 200 * 3;
    ColorManager cm({}, 3);
    PipelineOptions opt;
    opt.tileSize = 64;
    applyGrain(reader, writer, stack, cm, opt);

    auto meanRegion = [&](int xlo, int xhi) {
        double sum = 0;
        int n = 0;
        for (int y = 20; y < 140; ++y)
            for (int x = xlo; x < xhi; ++x, ++n)
                sum += writer.data[(static_cast<size_t>(y) * 200 + x) * 3];
        return sum / n;
    };
    double dark = meanRegion(5, 45);
    double bright = meanRegion(155, 195);
    CHECK(dark < 0.45);           // dense merged ink
    CHECK(bright - dark > 0.3);   // strong tone-driven density gradient
}

void testChainedRouting() {
    // Pointillist with input:"composite" stipples the ink stipple's OUTPUT
    // (serial), not the original (parallel). The multi-pass pipeline must
    // stay bit-identical across tile sizes, the crop renderer must match
    // the streaming pipeline, and serial must differ from parallel.
    const char* chained = R"({"grainLayers": [
        {"type": "inkStipple",
         "parameters": {"blurRadius": 2, "lift": 0.3, "minRadius": 1,
                        "rippleAmount": 1.5, "seed": 5},
         "opacity": 1.0},
        {"type": "pointillist",
         "parameters": {"markType": "dot", "sizeMin": 2, "sizeMax": 4,
                        "spacingMin": 4, "spacingMax": 12,
                        "colorMode": "image", "overpaint": true, "seed": 6},
         "opacity": 1.0, "input": "composite"}
    ]})";
    auto run = [&](const char* js, int tile) {
        GrainStack stack = loadStackFromJson(js);
        MemReader reader(200, 160, 3);
        MemWriter writer;
        writer.rowVals = 200 * 3;
        ColorManager cm({}, 3);
        PipelineOptions opt;
        opt.tileSize = tile;
        opt.threads = 2;
        applyGrain(reader, writer, stack, cm, opt);
        return writer.data;
    };
    std::vector<float> a = run(chained, 64);
    std::vector<float> b = run(chained, 512);
    CHECK(a == b); // multi-pass streaming is tile-invariant

    // Parallel version (explicit original tap) must differ.
    std::string parallel = chained;
    auto pos = parallel.find("\"input\": \"composite\"");
    parallel.replace(pos, std::string("\"input\": \"composite\"").size(),
                     "\"input\": \"original\"");
    CHECK(run(parallel.c_str(), 64) != a);

    // Crop renderer (GUI path) matches the streaming pipeline on the core.
    GrainStack stack = loadStackFromJson(chained);
    int grow = stackTotalGrow(stack, 200);
    const int64_t cx0 = 40, cy0 = 30;
    const int cw = 80, chh = 70;
    int bw = cw + 2 * grow, bh = chh + 2 * grow;
    std::vector<float> big(static_cast<size_t>(bw) * bh * 3);
    for (int y = 0; y < bh; ++y)
        for (int x = 0; x < bw; ++x) {
            int64_t gx = std::clamp<int64_t>(cx0 - grow + x, 0, 199);
            for (int c = 0; c < 3; ++c)
                big[(static_cast<size_t>(y) * bw + x) * 3 + c] =
                    static_cast<float>(gx) / 199.0f;
        }
    RenderRegion core{cx0, cy0, cw, chh, 200, 160};
    renderStackOnCrop(big.data(), core, 3, stack, 64, 2);
    bool match = true;
    for (int y = 0; y < chh && match; ++y)
        for (int x = 0; x < cw * 3; ++x)
            if (big[(static_cast<size_t>(grow + y) * bw + grow) * 3 + x] !=
                a[(static_cast<size_t>(cy0 + y) * 200 + cx0) * 3 + x]) {
                match = false;
                break;
            }
    CHECK(match);
}

void testPointillistPrimaries() {
    // Every mark is a pure RGB-cube corner; on the neutral gradient the
    // independent channel rolls must produce plenty of truly colored dots.
    GrainStack stack = loadStackFromJson(R"({"grainLayers": [
        {"type": "pointillist",
         "parameters": {"markType": "dot", "sizeMin": 2, "sizeMax": 3,
                        "spacingMin": 3, "spacingMax": 6,
                        "colorMode": "primaries",
                        "background": [1, 1, 1], "seed": 12},
         "opacity": 1.0, "blendMode": "add"}
    ]})");
    MemReader reader(200, 160, 3);
    MemWriter writer;
    writer.rowVals = 200 * 3;
    ColorManager cm({}, 3);
    PipelineOptions opt;
    opt.tileSize = 64;
    applyGrain(reader, writer, stack, cm, opt);
    int colored = 0;
    for (size_t pix = 0; pix < writer.data.size() / 3; ++pix) {
        int ones = 0, zeros = 0;
        for (int c = 0; c < 3; ++c) {
            float v = writer.data[pix * 3 + c];
            if (v > 0.999f) ++ones;
            else if (v < 0.001f) ++zeros;
        }
        if (ones + zeros == 3 && ones >= 1 && ones <= 2) ++colored;
    }
    CHECK(colored > 1500); // dot interiors are pure R/G/B/C/M/Y
}

void testInkPrimaries() {
    // Primaries mode with black ink / white paper and no soft stages must
    // posterize every pixel to an RGB-cube corner (each channel exactly 0
    // or 1) — the Photoshop non-mono-noise + Hard Mix mechanism. The
    // neutral gradient must still yield plenty of pure COLOR corners
    // (channels split by independent noise), and tiling must not matter.
    const char* js = R"({"grainLayers": [
        {"type": "inkStipple",
         "parameters": {"blurRadius": 1, "lift": 0.2, "minRadius": 0,
                        "rippleAmount": 0, "sharpen": 0,
                        "inkMode": "primaries",
                        "ink": [0, 0, 0], "paper": [1, 1, 1], "seed": 9},
         "opacity": 1.0, "blendMode": "add"}
    ]})";
    auto run = [&](int tile) {
        GrainStack stack = loadStackFromJson(js);
        MemReader reader(200, 160, 3);
        MemWriter writer;
        writer.rowVals = 200 * 3;
        ColorManager cm({}, 3);
        PipelineOptions opt;
        opt.tileSize = tile;
        opt.threads = 2;
        applyGrain(reader, writer, stack, cm, opt);
        return writer.data;
    };
    std::vector<float> a = run(64);
    CHECK(a == run(512)); // tile-invariant

    int offCorner = 0, colored = 0;
    for (int y = 0; y < 160; ++y)
        for (int x = 0; x < 200; ++x) {
            float px[3];
            int ones = 0;
            bool corner = true;
            for (int c = 0; c < 3; ++c) {
                px[c] = a[(static_cast<size_t>(y) * 200 + x) * 3 + c];
                if (px[c] > 0.999f) ++ones;
                else if (px[c] >= 0.001f) corner = false;
            }
            if (!corner) ++offCorner;
            else if (ones == 1 || ones == 2) ++colored; // R/G/B/C/M/Y
        }
    CHECK(offCorner == 0);   // every pixel is a cube corner
    CHECK(colored > 2000);   // independent channel noise makes real color
}

void testBlendIf() {
    // Underlying ramp restricted to shadows: grain must vanish above the
    // feather (bit-exact passthrough) and remain below it.
    const char* js = R"({"grainLayers": [
        {"type": "filmGrain",
         "parameters": {"stockProfile": "kodakTriX", "iso": 1600, "seed": 3},
         "opacity": 1.0,
         "blendIf": {"underlying": [0, 0, 0.3, 0.5]}}
    ]})";
    GrainStack stack = loadStackFromJson(js);
    CHECK(stack.layers[0].blendIfActive());
    MemReader reader(200, 160, 3);
    MemWriter writer;
    writer.rowVals = 200 * 3;
    ColorManager cm({}, 3);
    PipelineOptions opt;
    opt.tileSize = 64;
    applyGrain(reader, writer, stack, cm, opt);
    auto dev = [&](int xlo, int xhi) {
        double sum = 0;
        int n = 0;
        for (int y = 0; y < 160; ++y)
            for (int x = xlo; x < xhi; ++x, ++n)
                sum += std::abs(
                    writer.data[(static_cast<size_t>(y) * 200 + x) * 3] -
                    static_cast<float>(x) / 199.0f);
        return sum / n;
    };
    CHECK(dev(5, 50) > 0.01);    // shadows: full grain
    CHECK(dev(120, 195) < 1e-7); // above whiteHi 0.5: bit-exact passthrough
}

void testSaltPepper() {
    // Impulse density matches the amount, balance splits salt/pepper, and
    // rendering is tile-invariant.
    const char* js = R"({"grainLayers": [
        {"type": "saltPepper",
         "parameters": {"amount": 0.05, "balance": 0.7, "seed": 4},
         "opacity": 1.0}]})";
    auto run = [&](int tile) {
        GrainStack stack = loadStackFromJson(js);
        MemReader reader(200, 160, 3);
        MemWriter writer;
        writer.rowVals = 200 * 3;
        ColorManager cm({}, 3);
        PipelineOptions opt;
        opt.tileSize = tile;
        opt.threads = 2;
        applyGrain(reader, writer, stack, cm, opt);
        return writer.data;
    };
    std::vector<float> a = run(64);
    CHECK(a == run(512));
    int salt = 0, pepper = 0, total = 200 * 160;
    for (int y = 0; y < 160; ++y)
        for (int x = 2; x < 198; ++x) { // skip ramp endpoints (0 and 1)
            float v = a[(static_cast<size_t>(y) * 200 + x) * 3];
            if (v > 0.999f) ++salt;
            else if (v < 0.001f) ++pepper;
        }
    double saltFrac = static_cast<double>(salt) / total;
    double pepFrac = static_cast<double>(pepper) / total;
    CHECK(std::abs(saltFrac - 0.05 * 0.7) < 0.01);
    CHECK(std::abs(pepFrac - 0.05 * 0.3) < 0.01);
}

void testBlurLayer() {
    // Blur after an input:composite checkpoint must smooth the stipple
    // beneath it (mean neighbor-difference drops), and every mode must be
    // tile-invariant.
    auto run = [&](const char* js, int tile) {
        GrainStack stack = loadStackFromJson(js);
        MemReader reader(200, 160, 3);
        MemWriter writer;
        writer.rowVals = 200 * 3;
        ColorManager cm({}, 3);
        PipelineOptions opt;
        opt.tileSize = tile;
        opt.threads = 2;
        applyGrain(reader, writer, stack, cm, opt);
        return writer.data;
    };
    auto roughness = [](const std::vector<float>& img) {
        double sum = 0;
        int n = 0;
        for (int y = 40; y < 120; ++y)
            for (int x = 40; x < 160; ++x, ++n)
                sum += std::abs(img[(static_cast<size_t>(y) * 200 + x) * 3] -
                                img[(static_cast<size_t>(y) * 200 + x + 1) * 3]);
        return sum / n;
    };
    const char* stippleOnly = R"({"grainLayers": [
        {"type": "inkStipple",
         "parameters": {"blurRadius": 2, "lift": 0.3, "minRadius": 1,
                        "rippleAmount": 0, "seed": 5}, "opacity": 1.0}]})";
    const char* stippleBlur = R"({"grainLayers": [
        {"type": "inkStipple",
         "parameters": {"blurRadius": 2, "lift": 0.3, "minRadius": 1,
                        "rippleAmount": 0, "seed": 5}, "opacity": 1.0},
        {"type": "blur", "parameters": {"mode": "gaussian", "radius": 5},
         "opacity": 1.0, "input": "composite"}]})";
    std::vector<float> raw = run(stippleOnly, 64);
    std::vector<float> blurred = run(stippleBlur, 64);
    CHECK(roughness(blurred) < roughness(raw) * 0.5);
    CHECK(blurred == run(stippleBlur, 512)); // invariance through checkpoint

    for (const char* mode : {"bokeh", "motion", "spin", "zoom", "surface",
                             "kuwahara"}) {
        char js[512];
        std::snprintf(js, sizeof(js),
                      R"({"grainLayers": [{"type": "blur",
                          "parameters": {"mode": "%s", "radius": 6,
                                         "angle": 30},
                          "opacity": 1.0}]})",
                      mode);
        std::vector<float> a = run(js, 64);
        CHECK(a == run(js, 512));
    }
}

void testBlurPrecision() {
    // The canonical "effective" radius each mode actually consumes, per
    // grain/blur_layer.h's effectiveBlurRadius. These are the task's own
    // canonicalisation examples: Kuwahara only ever resolves to an integer
    // quadrant window (1..16); Surface and Motion stay genuinely continuous
    // (Surface capped at 16, Motion unclamped below 64).
    CHECK(std::abs(effectiveBlurRadius(BlurMode::Kuwahara, 0.5f) - 1.0f) < 1e-6f);
    CHECK(std::abs(effectiveBlurRadius(BlurMode::Kuwahara, 6.01f) - 7.0f) < 1e-6f);
    CHECK(std::abs(effectiveBlurRadius(BlurMode::Kuwahara, 64.0f) - 16.0f) < 1e-6f);
    CHECK(std::abs(effectiveBlurRadius(BlurMode::Surface, 16.01f) - 16.0f) < 1e-6f);
    CHECK(std::abs(effectiveBlurRadius(BlurMode::Surface, 6.01f) - 6.01f) < 1e-4f);
    CHECK(std::abs(effectiveBlurRadius(BlurMode::Motion, 6.01f) - 6.01f) < 1e-4f);

    // Motion: place a single spike two samples beyond the L=1 kernel's
    // reach, along a 0-degree (purely horizontal) path so tap t samples
    // exactly offset t. Before this fix, every radius in [1, 2) truncated
    // to ceil(radius) == 2 and consumed the SAME kernel -- 1.1, 1.5, and
    // 1.9 were indistinguishable from radius 2.0 itself. This proves
    // fractional input actually changes the consumed value, at a
    // fine-grained sweep (1.0, 1.1, 1.5, 1.9, 2.0) around the boundary.
    auto motionAtOffset = [](float radius, int spikeOffset, float spikeValue) {
        BlurLayerParams p;
        p.mode = BlurMode::Motion;
        p.angle = 0.0f; // horizontal path: dx == t, dy == 0
        p.radius = radius;
        BlurLayer layer(p);
        const int m = layer.lumaMarginFor(64);
        // sample() indexes a full padded P x Q grid (P = width + 2*m,
        // Q = height + 2*m), not a single row -- even for a 1x1 output
        // region the buffer must hold Q rows.
        const int P = 1 + 2 * m, Q = 1 + 2 * m;
        std::vector<float> ctx(static_cast<size_t>(P) * Q * 3, 0.0f);
        int row = m, col = m + spikeOffset; // dy == 0 at angle 0
        for (int c = 0; c < 3; ++c)
            ctx[(static_cast<size_t>(row) * P + col) * 3 + c] = spikeValue;
        RenderRegion r{0, 0, 1, 1, 64, 64};
        r.lumaMargin = m;
        r.lumaStride = P;
        r.colorCtx = ctx.data();
        float out[3];
        layer.render(r, nullptr, out);
        // writeDelta subtracts sample(0,0,c), which is 0 here (the spike
        // is at offset +2, not 0), so out IS the blended mean directly.
        return out[0];
    };
    const float spike = 5.0f;
    float r10 = motionAtOffset(1.0f, 2, spike);
    float r11 = motionAtOffset(1.1f, 2, spike);
    float r15 = motionAtOffset(1.5f, 2, spike);
    float r19 = motionAtOffset(1.9f, 2, spike);
    float r20 = motionAtOffset(2.0f, 2, spike);
    // Exact integers: unchanged single-kernel accumulation.
    CHECK(std::abs(r10 - 0.0f) < 1e-6f);          // L=1 excludes offset +2
    CHECK(std::abs(r20 - spike / 5.0f) < 1e-6f);  // L=2 includes it, n=5
    // Fractional radii interpolate linearly by frac = radius - floor(radius).
    CHECK(std::abs(r11 - 0.1f * (spike / 5.0f)) < 1e-4f);
    CHECK(std::abs(r15 - 0.5f * (spike / 5.0f)) < 1e-4f);
    CHECK(std::abs(r19 - 0.9f * (spike / 5.0f)) < 1e-4f);
    CHECK(r10 < r11 && r11 < r15 && r15 < r19 && r19 < r20); // monotonic
    CHECK(std::abs(r11 - r19) > 1e-3f); // not both truncated to the same L=2
}

void testLevelsEdit() {
    // Keyed edits: changing one field must leave every other component
    // bit-for-bit unchanged (the old widget re-read all five fields from
    // 8-bit-rounded spin displays after any single edit).
    LevelsValues v;
    v.inBlack = 0.123456;
    v.inWhite = 0.876543;
    v.gamma = 1.234;
    LevelsValues e = editLevel(v, LevelsField::OutBlack, 40.0 / 255.0);
    CHECK(e.inBlack == v.inBlack && e.inWhite == v.inWhite && e.gamma == v.gamma);
    CHECK(e.outWhite == v.outWhite && e.outBlack == 40.0 / 255.0);
    // Repeated identical edits / sanitising a valid import are lossless.
    LevelsValues s = sanitizeLevels(v);
    CHECK(s.inBlack == v.inBlack && s.inWhite == v.inWhite && s.gamma == v.gamma);
    for (LevelsField f : {LevelsField::Gamma, LevelsField::OutWhite}) {
        LevelsValues g = editLevel(v, f, 0.5);
        CHECK(g.inBlack == v.inBlack && g.inWhite == v.inWhite);
    }
    // Input black 255 with white 1 clamps inward; neither endpoint exceeds 1
    // (the old max(white, black + .02) produced white = 1.02).
    LevelsValues w;
    LevelsValues b255 = editLevel(w, LevelsField::InBlack, 255.0 / 255.0);
    CHECK(std::abs(b255.inBlack - 0.98) < 1e-12 && b255.inWhite == 1.0);
    LevelsValues w0 = editLevel(w, LevelsField::InWhite, 0.0);
    CHECK(std::abs(w0.inWhite - 0.02) < 1e-12 && w0.inBlack == 0.0);
    // Degenerate imported pair (white < gap) never inverts a clamp interval.
    LevelsValues deg;
    deg.inWhite = 0.01;
    LevelsValues d = editLevel(deg, LevelsField::InBlack, 0.5);
    CHECK(d.inBlack == 0.0 && d.inWhite == 0.01);
    CHECK(clampInWhite(0.0, 1.0) == 1.0); // lo capped at 1
    // Out-of-range / non-finite imports are validated; reversal is allowed.
    LevelsValues bad;
    bad.inBlack = std::nanf("");
    bad.outWhite = 3.0;
    bad.gamma = -1.0;
    LevelsValues fixed = sanitizeLevels(bad);
    CHECK(fixed.inBlack == 0.0 && fixed.outWhite == 1.0 && fixed.gamma == 0.10);
    LevelsValues rev = editLevel(w, LevelsField::OutBlack, 0.9);
    rev = editLevel(rev, LevelsField::OutWhite, 0.1);
    CHECK(rev.outBlack == 0.9 && rev.outWhite == 0.1);
    // Gamma edits stay in the editor range.
    CHECK(editLevel(w, LevelsField::Gamma, 99.0).gamma == kLevelsGammaEditMax);
}

void testBlendIfOrdering() {
    // The old forward-only repair left [.1,.2,0,0] after dragging handle 3
    // to 0 (index 1 still above index 2); pushing must go both ways.
    const BlendIfRamp start = {0.1f, 0.2f, 0.3f, 0.4f};
    BlendIfRamp a = moveBlendIfHandle(start, 3, 0.0f);
    CHECK(a[0] == 0.0f && a[1] == 0.0f && a[2] == 0.0f && a[3] == 0.0f);
    BlendIfRamp b = moveBlendIfHandle(start, 0, 1.0f);
    CHECK(b[0] == 1.0f && b[1] == 1.0f && b[2] == 1.0f && b[3] == 1.0f);
    // Middle handles push only the neighbours they cross.
    BlendIfRamp c = moveBlendIfHandle(start, 2, 0.0f);
    CHECK(c[0] == 0.0f && c[1] == 0.0f && c[2] == 0.0f && c[3] == 0.4f);
    BlendIfRamp d = moveBlendIfHandle(start, 1, 0.35f);
    CHECK(d[0] == 0.1f && d[1] == 0.35f && d[2] == 0.35f && d[3] == 0.4f);
    // A drag that crosses nothing changes only the dragged handle.
    BlendIfRamp e = moveBlendIfHandle(start, 1, 0.25f);
    CHECK(e[0] == 0.1f && e[1] == 0.25f && e[2] == 0.3f && e[3] == 0.4f);
    // Every handle, every target on a grid, from several starting ramps:
    // 0 <= v0 <= v1 <= v2 <= v3 <= 1 always holds, and the dragged handle
    // lands exactly on the (clamped) target.
    const BlendIfRamp starts[] = {{0.0f, 0.0f, 1.0f, 1.0f}, start,
                                  {0.5f, 0.5f, 0.5f, 0.5f}, {0.0f, 1.0f, 1.0f, 1.0f}};
    for (const BlendIfRamp& s0 : starts)
        for (int h = 0; h < 4; ++h)
            for (int g = -2; g <= 12; ++g) {
                float t = static_cast<float>(g) / 10.0f;
                BlendIfRamp r = moveBlendIfHandle(s0, h, t);
                CHECK(r[0] >= 0.0f && r[0] <= r[1] && r[1] <= r[2] &&
                      r[2] <= r[3] && r[3] <= 1.0f);
                CHECK(r[static_cast<size_t>(h)] == std::clamp(t, 0.0f, 1.0f));
            }
    // No-edit / invalid inputs.
    BlendIfRamp same = moveBlendIfHandle(start, 4, 0.5f);
    CHECK(same == start);
    CHECK(moveBlendIfHandle(start, 1, std::nanf("")) == start);
    CHECK(sanitizeBlendIf(start) == start); // ordered import is unchanged
    BlendIfRamp bad = sanitizeBlendIf({0.9f, std::nanf(""), 0.3f, 7.0f});
    CHECK(bad[0] == 0.9f && bad[1] == 0.9f && bad[2] == 0.9f && bad[3] == 1.0f);
}

void testSeedExact() {
    // Seeds round-trip exactly through the editor text helpers AND through
    // JSON dump/parse + the engine's unsigned accessor (no double/int hop).
    const uint64_t seeds[] = {0ull, 2147483648ull, 9007199254740993ull,
                              18446744073709551615ull};
    for (uint64_t s : seeds) {
        auto parsed = parseSeedText(seedToText(s));
        CHECK(parsed.has_value() && *parsed == s);
        nlohmann::json params;
        params["seed"] = s;
        auto reparsed = nlohmann::json::parse(params.dump());
        CHECK(paramsSeed(reparsed) == s);
        // The engine reads it through the same function.
        std::string preset = std::string(R"({"grainLayers":[{"type":"filmGrain",)") +
                             R"("parameters":{"seed":)" + seedToText(s) + "}}]}";
        CHECK(loadStackFromJson(preset).layers.size() >= 1);
    }
    CHECK(paramsSeed(nlohmann::json::object()) == 1ull); // default preserved
    // Invalid text is rejected (caller keeps the old seed).
    for (const char* bad : {"18446744073709551616", "-1", "1.5", "nan", "inf",
                            "", "  ", "12x", "+5", "1e3", "0x10"})
        CHECK(!parseSeedText(bad).has_value());
    CHECK(parseSeedText(" 42 ").value() == 42ull); // surrounding spaces only
    // Saturating steps: +/-1 and +/-10, clamped at both ends.
    CHECK(stepSeed(5, 1) == 6 && stepSeed(5, 10) == 15 && stepSeed(5, -1) == 4);
    CHECK(stepSeed(3, -10) == 0 && stepSeed(0, -1) == 0);
    CHECK(stepSeed(18446744073709551615ull, 1) == 18446744073709551615ull);
    CHECK(stepSeed(18446744073709551610ull, 10) == 18446744073709551615ull);
    CHECK(stepSeed(9007199254740993ull, 1) == 9007199254740994ull); // > 2^53 exact
    // Capability: seeded models offer a seed; highPass and deterministic
    // layers do not.
    for (const char* t : {"filmGrain", "stochastic", "spectral", "crystal",
                          "pointillist", "inkStipple", "voronoiStipple",
                          "saltPepper"})
        CHECK(layerTypeUsesSeed(t));
    for (const char* t : {"highPass", "halation", "blur", "blackWhite",
                          "invert", "hueSat", "gradientMap"})
        CHECK(!layerTypeUsesSeed(t));
}

void testParameterSpecTable() {
    // Independent inventory of every scalar control the editors expose (the
    // sliderRow sites of MainWindow::rebuildEditor/rebuildBaseEditor plus
    // export DPI). Each must have exactly one descriptor, and there must be
    // no undeclared extras.
    struct K { const char* m; const char* k; const char* v; };
    static const K kExpected[] = {
        {"filmGrain","iso",""},{"filmGrain","grainSize",""},{"filmGrain","colorSaturation",""},{"filmGrain","amplitude",""},
        {"stochastic","density",""},{"stochastic","discSizeMin",""},{"stochastic","discSizeMax",""},{"stochastic","colorNoiseAmount",""},{"stochastic","amplitude",""},
        {"spectral","customExponent",""},{"spectral","freqLow",""},{"spectral","freqHigh",""},{"spectral","anisotropy",""},{"spectral","angle",""},{"spectral","amplitude",""},
        {"crystal","grainSize",""},{"crystal","variability",""},{"crystal","layers",""},{"crystal","filling",""},{"crystal","sensitivity",""},{"crystal","amplitude",""},
        {"pointillist","sizeMin",""},{"pointillist","sizeMax",""},{"pointillist","vertices",""},{"pointillist","angle",""},{"pointillist","angleRange",""},
        {"pointillist","warpMin",""},{"pointillist","warpMax",""},{"pointillist","lengthMin",""},{"pointillist","lengthMax",""},{"pointillist","segments",""},
        {"pointillist","spacingMin",""},{"pointillist","spacingMax",""},{"pointillist","phases",""},{"pointillist","jitter",""},{"pointillist","buckets",""},{"pointillist","bucketSaturation",""},
        {"inkStipple","blurRadius",""},{"inkStipple","lift",""},{"inkStipple","noiseScale",""},{"inkStipple","noiseAmount",""},{"inkStipple","minRadius",""},
        {"inkStipple","rippleAmount",""},{"inkStipple","rippleScale",""},{"inkStipple","sharpen",""},
        {"voronoiStipple","spacing",""},{"voronoiStipple","hysteresis",""},{"voronoiStipple","maxRadius",""},{"voronoiStipple","iterations",""},{"voronoiStipple","samples",""},
        {"voronoiStipple","dotScale",""},{"voronoiStipple","minRadius",""},{"voronoiStipple","jitter",""},{"voronoiStipple","gamma",""},
        {"saltPepper","amount",""},{"saltPepper","balance",""},{"saltPepper","size",""},
        {"blur","radius","gaussian"},{"blur","radius","bokeh"},{"blur","radius","motion"},{"blur","radius","spin"},{"blur","radius","zoom"},
        {"blur","radius","surface"},{"blur","radius","kuwahara"},{"blur","angle","motion"},{"blur","threshold","surface"},{"blur","highlightBoost","bokeh"},
        {"blackWhite","reds",""},{"blackWhite","yellows",""},{"blackWhite","greens",""},{"blackWhite","cyans",""},{"blackWhite","blues",""},{"blackWhite","magentas",""},
        {"highPass","radius",""},{"highPass","amount",""},{"invert","amount",""},
        {"hueSat","hue",""},{"hueSat","saturation",""},{"hueSat","vibrancy",""},{"hueSat","lightness",""},{"gradientMap","midPos",""},
        {"halation","threshold",""},{"halation","radius",""},{"halation","strength",""},{"halation","tint.r",""},{"halation","tint.g",""},{"halation","tint.b",""},
        {"layer","opacity",""},{"layer","shadows",""},{"layer","highlights",""},{"layer","channelGain.r",""},{"layer","channelGain.g",""},{"layer","channelGain.b",""},
        {"base","gamma",""},{"base","brightness",""},{"base","contrast",""},{"base","highlights",""},{"base","shadows",""},{"base","clarity.amount",""},
        {"base","whiteBalance.temp",""},{"base","whiteBalance.tint",""},{"base","saturation",""},{"base","vibrancy",""},
        {"export","dpi",""},
    };
    const size_t nExpected = sizeof(kExpected) / sizeof(kExpected[0]);
    CHECK(parameterSpecs().size() == nExpected);
    for (const K& e : kExpected) {
        const ParameterSpec* s = findParameterSpec(e.m, e.k, e.v);
        CHECK(s != nullptr);
        if (!s) std::printf("  missing descriptor %s.%s[%s]\n", e.m, e.k, e.v);
    }
    // Every descriptor is structurally valid and ids are unique.
    std::vector<std::string> ids;
    for (const ParameterSpec& s : parameterSpecs()) {
        std::string why;
        bool ok = validateParameterSpec(s, &why);
        CHECK(ok);
        if (!ok) std::printf("  invalid spec: %s\n", why.c_str());
        CHECK(s.baseStepTicks >= 1);
        CHECK(s.minTicks() <= s.defaultTicks() && s.defaultTicks() <= s.maxTicks());
        ids.push_back(s.id());
    }
    std::sort(ids.begin(), ids.end());
    CHECK(std::adjacent_find(ids.begin(), ids.end()) == ids.end());

    // True counts are integer (quantum 1, base step 1); the fractional Poisson
    // impulse-style parameters are not counts.
    for (auto id : std::vector<std::pair<const char*, const char*>>{
             {"crystal","layers"},{"pointillist","vertices"},{"pointillist","segments"},
             {"pointillist","phases"},{"pointillist","buckets"},{"voronoiStipple","iterations"},
             {"voronoiStipple","samples"},{"saltPepper","size"}}) {
        const ParameterSpec* s = findParameterSpec(id.first, id.second);
        CHECK(s && s->isCount() && s->quantumDecimals == 0 && s->baseStepTicks == 1);
    }
    const ParameterSpec* kuw = findParameterSpec("blur", "radius", "kuwahara");
    CHECK(kuw && kuw->isCount() && kuw->min == 1 && kuw->max == 16);
    const ParameterSpec* surf = findParameterSpec("blur", "radius", "surface");
    CHECK(surf && !surf->isCount() && surf->min == 0.5 && surf->max == 16);
    CHECK(findParameterSpec("gaborNoise", "impulses") == nullptr); // not in this tree
    // Continuous controls keep their base nudge and gain one finer tick.
    const ParameterSpec* amp = findParameterSpec("filmGrain", "amplitude");
    CHECK(amp && amp->quantumDecimals == 3 && amp->baseStepTicks == 10);
    const ParameterSpec* iso = findParameterSpec("filmGrain", "iso");
    CHECK(iso && !iso->isCount() && iso->quantumDecimals == 1 && iso->baseStepTicks == 10);
    // Deliberate quantisation is marked, not "corrected".
    CHECK(findParameterSpec("blur", "radius", "bokeh")->quantisation ==
          Quantisation::DeliberatelyQuantised);
    CHECK(findParameterSpec("inkStipple", "minRadius")->quantisation ==
          Quantisation::DeliberatelyQuantised);
    // UI edit domain is separate from the wider engine preset domain.
    const ParameterSpec* hr = findParameterSpec("halation", "radius");
    CHECK(hr && hr->inEngineDomain(2500) && !hr->inUiDomain(2500));
    // Blur radius descriptors agree with the engine's effective radius.
    const std::pair<const char*, BlurMode> modes[] = {
        {"gaussian", BlurMode::Gaussian}, {"bokeh", BlurMode::Bokeh},
        {"motion", BlurMode::Motion}, {"spin", BlurMode::Spin},
        {"zoom", BlurMode::Zoom}, {"surface", BlurMode::Surface},
        {"kuwahara", BlurMode::Kuwahara}};
    for (const auto& m : modes) {
        const ParameterSpec* s = findParameterSpec("blur", "radius", m.first);
        CHECK(s != nullptr);
        if (!s) continue;
        CHECK(effectiveBlurRadius(m.second, static_cast<float>(s->min)) == static_cast<float>(s->min));
        CHECK(effectiveBlurRadius(m.second, static_cast<float>(s->max)) == static_cast<float>(s->max));
        CHECK(effectiveBlurRadius(m.second, 1000.0f) == static_cast<float>(s->max));
    }
}

void testNumericEdit() {
    ParameterSpec unit{"t", "u", "", "", ParamKind::Continuous, 0, 1,
                       std::nan(""), std::nan(""), 0.5, 3, 10, Quantisation::None};
    ParameterSpec whole{"t", "n", "", "", ParamKind::Count, 0, 100,
                        std::nan(""), std::nan(""), 5, 0, 1, Quantisation::None};
    CHECK(validateParameterSpec(unit) && validateParameterSpec(whole));

    // 100 Up nudges end exactly at 1, 100 Down return exactly to 0 (no
    // accumulated binary drift: this is integer tick arithmetic).
    int64_t t = 0;
    for (int i = 0; i < 100; ++i) t = nudgeTicks(t, +1, false, false, unit);
    CHECK(t == 1000 && ticksToValue(t, unit) == 1.0);
    for (int i = 0; i < 100; ++i) t = nudgeTicks(t, -1, false, false, unit);
    CHECK(t == 0 && ticksToValue(t, unit) == 0.0);
    CHECK(nudgeTicks(1000, +1, false, false, unit) == 1000); // clamps
    CHECK(nudgeTicks(0, -1, false, false, unit) == 0);
    // Modifiers from 0.1: Shift x10, Option /10, Shift+Option cancel.
    CHECK(nudgeTicks(100, +1, true, false, unit) == 200);  // .1 -> .2
    CHECK(nudgeTicks(100, +1, false, true, unit) == 101);  // .1 -> .101
    CHECK(nudgeTicks(100, +1, true, true, unit) == 110);   // .1 -> .11
    // Grid origin is zero: an off-grid start lands on the next multiple.
    CHECK(nudgeTicks(123, +1, false, false, unit) == 130);
    CHECK(nudgeTicks(123, -1, false, false, unit) == 120);
    // Integers never gain fractional values.
    CHECK(nudgeTicks(5, +1, false, true, whole) == 6);
    CHECK(nudgeTicks(5, +1, true, false, whole) == 10);
    CHECK(nudgeTicks(5, -1, false, true, whole) == 4);

    // Committed parsing: clamp finite out-of-range, reject junk and overflow.
    CHECK(parseCommittedNumber("-2", unit).value() == 0);
    CHECK(parseCommittedNumber("2", unit).value() == 1000);
    CHECK(parseCommittedNumber("0.25", unit).value() == 250);
    CHECK(parseCommittedNumber(" +.5 ", unit).value() == 500);
    for (const char* bad : {"", " ", "nan", "inf", "-inf", "1x", "1e3", "--1",
                            "1.2.3", ".", "+", "99999999999999999999999",
                            "1,000.5", "1,5", "0x10"})
        CHECK(!parseCommittedNumber(bad, unit).has_value());
    // Ties round away from zero on the exact decimal text.
    CHECK(decimalToTicks("0.0005", 3).value() == 1);
    CHECK(decimalToTicks("-0.0005", 3).value() == -1);
    CHECK(decimalToTicks("0.0004999", 3).value() == 0);
    CHECK(decimalToTicks("1.5", 0).value() == 2);
    CHECK(snapToTicks(0.0005, unit).value() == 1);
    CHECK(snapToTicks(0.30000000000000004, unit).value() == 300); // 0.1 + 0.2
    CHECK(!snapToTicks(std::nan(""), unit).has_value());
    CHECK(snapToTicks(1e300, unit).value() == 1000 && snapToTicks(-1e-300 - 5, unit).value() == 0);
    CHECK(snapToTicks(1e-300, unit).value() == 0);
    // Locale: exactly one decimal separator is accepted, passed explicitly.
    CHECK(decimalToTicks("1,5", 3, ',').value() == 1500);
    CHECK(!decimalToTicks("1.5", 3, ',').has_value());
    // Parse/format round trips are identical.
    for (int64_t k : {int64_t(0), int64_t(1), int64_t(123), int64_t(999), int64_t(1000), int64_t(-1), int64_t(-1500)}) {
        std::string txt = formatTicks(k, unit);
        CHECK(decimalToTicks(txt, 3).value() == k);
        CHECK(formatTicks(decimalToTicks(txt, 3).value(), unit) == txt);
    }
    CHECK(formatTicks(1, unit) == "0.001" && formatTicks(-1500, unit) == "-1.500");
    CHECK(formatTicks(7, whole) == "7");
    // Imported values are never re-quantised for display.
    CHECK(!isOnGrid(0.123456, unit) && isOnGrid(0.123, unit));
    CHECK(formatValue(0.123456, unit) == "0.123456");
    CHECK(formatValue(0.123, unit) == "0.123");
    CHECK(formatValue(0.5, unit) == "0.500");
}

void testNumericController() {
    using NC = NumericController;
    ParameterSpec unit{"t", "u", "", "", ParamKind::Continuous, 0, 1,
                       std::nan(""), std::nan(""), 0.5, 3, 10, Quantisation::None};
    ParameterSpec neg{"t", "n", "", "", ParamKind::Continuous, -1, 1,
                      std::nan(""), std::nan(""), 0.0, 3, 10, Quantisation::None};
    const ParameterSpec* iter = findParameterSpec("voronoiStipple", "iterations");
    const ParameterSpec* layers = findParameterSpec("crystal", "layers");
    CHECK(iter && layers);

    // --- click/drag position -> tick mapping: exact integer arithmetic ---
    CHECK(NC::ticksFromSliderPosition(0, 200, unit) == 0);
    CHECK(NC::ticksFromSliderPosition(200, 200, unit) == 1000);
    CHECK(NC::ticksFromSliderPosition(100, 200, unit) == 500);
    CHECK(NC::ticksFromSliderPosition(1, 200, unit) == 5);
    CHECK(NC::ticksFromSliderPosition(1, 400, unit) == 3);     // 2.5 rounds half up
    CHECK(NC::ticksFromSliderPosition(-50, 200, unit) == 0);   // clamps
    CHECK(NC::ticksFromSliderPosition(999, 200, unit) == 1000);
    CHECK(NC::ticksFromSliderPosition(7, 0, unit) == 0);       // degenerate span
    CHECK(NC::ticksFromSliderPosition(0, 200, neg) == -1000);
    CHECK(NC::ticksFromSliderPosition(100, 200, neg) == 0);    // exact centre
    CHECK(NC::ticksFromSliderPosition(200, 200, neg) == 1000);
    // Every pixel position lands on a tick inside the range, monotonically,
    // and the same input always gives the same output (no drift).
    int64_t prev = -1;
    for (int p = 0; p <= 173; ++p) {
        int64_t t = NC::ticksFromSliderPosition(p, 173, unit);
        CHECK(t >= 0 && t <= 1000 && t >= prev);
        CHECK(t == NC::ticksFromSliderPosition(p, 173, unit));
        prev = t;
    }
    CHECK(prev == 1000);
    // Counts map onto integers only.
    for (int p = 0; p <= 97; ++p) {
        int64_t t = NC::ticksFromSliderPosition(p, 97, *iter);
        CHECK(t >= 0 && t <= 12);
    }

    // --- live vs commit lifecycle ---
    {
        NC c(unit, 0.25);
        CHECK(!c.liveToTicks(300)); // no gesture: ignored
        CHECK(c.value() == 0.25);
        c.beginGesture();
        int live = 0;
        for (int64_t t = 260; t <= 700; t += 4) live += c.liveToTicks(t) ? 1 : 0;
        CHECK(live == 111); // one live update per changed tick
        auto committed = c.endGesture();
        CHECK(committed.has_value() && *committed == 0.7); // exactly one commit
        CHECK(!c.endGesture().has_value());                 // not again
        CHECK(!c.gestureActive());
        // Press + release with no change: nothing to commit.
        c.beginGesture();
        CHECK(!c.endGesture().has_value());
        // A drag that returns to where it began commits nothing.
        c.beginGesture();
        c.liveToTicks(900);
        c.liveToTicks(700);
        CHECK(!c.endGesture().has_value());
        // Live values clamp at the exact UI bounds.
        c.beginGesture();
        c.liveToTicks(99999);
        CHECK(c.value() == 1.0);
        c.liveToTicks(-99999);
        CHECK(c.value() == 0.0);
        CHECK(c.endGesture().value() == 0.0);
    }

    // --- imported off-grid value: shown unchanged, snapped only on edit ---
    {
        NC c(unit, 0.123456);
        CHECK(c.value() == 0.123456 && c.text() == "0.123456");
        CHECK(c.sliderPosition() == 123);
        c.beginGesture(); // grabbing the handle without moving...
        CHECK(!c.endGesture().has_value());
        CHECK(c.value() == 0.123456); // ...does not quantise
        NC::Result r;
        CHECK(c.commitText("0.123456", '.', &r) == NC::TextOutcome::Unchanged); // Enter on unedited text
        CHECK(c.value() == 0.123456);
        CHECK(c.commitText("0.123", '.', &r) == NC::TextOutcome::Committed);    // a real edit snaps
        CHECK(r.changed && c.value() == 0.123 && c.text() == "0.123");
        // Nudging an off-grid value never skips a step.
        NC up(unit, 0.123456), down(unit, 0.123456), near(unit, 0.1296);
        CHECK(up.nudge(+1, false, false).value == 0.13);
        CHECK(down.nudge(-1, false, false).value == 0.12);
        CHECK(near.nudge(+1, false, false).value == 0.13); // 0.1296 -> 0.130, not 0.140
        // programmatic set is exact and silent
        NC s(unit, 0.5);
        s.setValueSilently(0.123456);
        CHECK(s.value() == 0.123456 && s.text() == "0.123456");
        // An imported value beyond the UI range is shown as-is until edited.
        NC out(unit, 7.5);
        CHECK(out.value() == 7.5 && out.text() == "7.5");
        CHECK(out.nudge(-1, false, false).value == 0.99); // brought inside on edit
    }

    // --- all modifier combinations on an on-grid value ---
    {
        auto from = [&](bool shift, bool option, int dir) {
            NC c(unit, 0.1);
            return c.nudge(dir, shift, option).value;
        };
        CHECK(from(false, false, +1) == 0.11);
        CHECK(from(true, false, +1) == 0.2);   // Shift x10
        CHECK(from(false, true, +1) == 0.101); // Option /10
        CHECK(from(true, true, +1) == 0.11);   // both cancel
        CHECK(from(false, false, -1) == 0.09);
        CHECK(from(true, false, -1) == 0.0);
        CHECK(from(false, true, -1) == 0.099);
        CHECK(from(true, true, -1) == 0.09);
    }

    // --- counts never gain fractional values, Option included ---
    {
        NC c(*iter, 8);
        CHECK(c.nudge(+1, false, true).value == 9);   // Option: no fraction
        CHECK(c.nudge(+1, true, false).value == 10);  // Shift: next multiple of 10
        CHECK(c.nudge(+1, true, false).value == 12);  // then clamps at the max
        CHECK(c.nudge(-1, true, true).value == 11);   // Shift+Option cancel: step 1
        NC d(*layers, 6);
        CHECK(d.nudge(-1, false, true).value == 5);
        for (int i = 0; i < 40; ++i) {
            double v = d.nudge(i % 2 ? -1 : +1, i % 3 == 0, i % 5 == 0).value;
            CHECK(v == std::floor(v) && v >= 1 && v <= 12);
        }
        NC::Result r;
        CHECK(c.commitText("7.6", '.', &r) == NC::TextOutcome::Committed);
        CHECK(r.value == std::floor(r.value)); // rounded to an integer, never fractional
    }

    // --- exact boundary clamping through every path ---
    {
        NC c(unit, 1.0);
        CHECK(!c.nudge(+1, false, false).changed && c.value() == 1.0);
        CHECK(!c.nudge(+1, true, false).changed && c.value() == 1.0);
        NC lo(unit, 0.0);
        CHECK(!lo.nudge(-1, true, false).changed && lo.value() == 0.0);
        NC::Result r;
        NC t(unit, 0.5);
        CHECK(t.commitText("2", '.', &r) == NC::TextOutcome::Committed && t.value() == 1.0);
        CHECK(t.commitText("-5", '.', &r) == NC::TextOutcome::Committed && t.value() == 0.0);
        NC n(neg, 0.5);
        CHECK(n.commitText("-3", '.', &r) == NC::TextOutcome::Committed && n.value() == -1.0);
        CHECK(NC(unit, 0.999).nudge(+1, true, false).value == 1.0);
        // 100 Up nudges from 0 land exactly on 1.
        NC a(unit, 0.0);
        for (int i = 0; i < 100; ++i) a.nudge(+1, false, false);
        CHECK(a.value() == 1.0);
    }

    // --- text entry: reject junk, keep the old value ---
    {
        NC c(unit, 0.4);
        NC::Result r;
        for (const char* bad : {"", " ", "nan", "NaN", "inf", "-inf", "abc", "1x",
                                "1e3", "1,000.5", "0x10", "99999999999999999999999"}) {
            CHECK(c.commitText(bad, '.', &r) == NC::TextOutcome::Rejected);
            CHECK(c.value() == 0.4);
        }
        CHECK(c.commitText("0,25", ',', &r) == NC::TextOutcome::Committed && c.value() == 0.25);
        CHECK(c.commitText("0.25", ',', &r) == NC::TextOutcome::Rejected); // wrong separator
        CHECK(c.commitText("0.3", '.', &r) == NC::TextOutcome::Committed && c.value() == 0.3);
    }

    // --- reset ---
    {
        NC c(unit, 0.9);
        CHECK(c.reset().changed && c.value() == 0.5);
        CHECK(!c.reset().changed); // already at the default
        NC odd(unit, 0.123456);
        CHECK(odd.reset().value == 0.5);
        NC bad(unit, std::nan(""));
        CHECK(bad.value() == 0.5); // non-finite falls back to the default
    }
}

// Source text of a repo file (path relative to the source root).
std::string readSourceFile(const char* rel) {
    std::ifstream f(std::string(GRAIN_SOURCE_DIR) + "/" + rel, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// Text of the balanced call starting at src[open] == '('.
std::string balancedCall(const std::string& src, size_t open) {
    int depth = 0;
    for (size_t i = open; i < src.size(); ++i) {
        if (src[i] == '(') ++depth;
        else if (src[i] == ')' && --depth == 0) return src.substr(open, i - open + 1);
    }
    return {};
}

void testNumericControlMigration() {
    const std::string src = readSourceFile("src/gui/main_window.cpp");
    CHECK(!src.empty());

    // Every descriptor-driven call site, whichever helper builds it:
    //   addNumeric(label, "model", "key"[, "variant"...])      params-backed
    //   addNumericField(label, "model", "key", value, commit)   field-backed
    //   addTint / addChannelGain(label, "tint.r" / "channelGain.r")
    //   addBase(form, label, "key")                              base JSON path
    struct Call { std::string model, key, variant, text; };
    std::vector<Call> calls;
    const std::string kLabel = R"re((?:QStringLiteral\("[^"]*"\)|\w+))re";
    struct Form { const char* name; std::regex re; const char* fixedModel; };
    const std::vector<Form> forms = {
        {"addNumeric(", std::regex("^\\(\\s*" + kLabel + R"re(\s*,\s*"(\w+)"\s*,\s*"([\w.]+)"(?:\s*,\s*"(\w*)")?)re"), nullptr},
        {"addNumericField(", std::regex("^\\(\\s*" + kLabel + R"re(\s*,\s*"(\w+)"\s*,\s*"([\w.]+)")re"), nullptr},
        {"addTint(", std::regex("^\\(\\s*" + kLabel + R"re(\s*,\s*"([\w.]+)")re"), "halation"},
        {"addChannelGain(", std::regex("^\\(\\s*" + kLabel + R"re(\s*,\s*"([\w.]+)")re"), "layer"},
        {"addBase(", std::regex(R"re(^\(\s*\w+\s*,\s*)re" + kLabel + R"re(\s*,\s*"([\w.]+)")re"), "base"},
    };
    for (const Form& f : forms) {
        const size_t n = std::strlen(f.name);
        for (size_t pos = 0; (pos = src.find(f.name, pos)) != std::string::npos; pos += n) {
            std::string text = balancedCall(src, pos + n - 1);
            std::smatch m;
            if (!std::regex_search(text, m, f.re)) continue; // a lambda definition / helper-internal call
            if (f.fixedModel)
                calls.push_back({f.fixedModel, m[1], "", text});
            else
                calls.push_back({m[1], m[2], (m.size() > 3 && m[3].matched) ? std::string(m[3]) : std::string(), text});
        }
    }
    CHECK(!calls.empty());

    // Every call names a real descriptor (a call whose variant is computed,
    // like the blur radius mode, needs at least one variant of that key), and
    // passes NO literal min/max/decimals/default - all of that comes from the
    // ParameterSpec.
    for (const Call& c : calls) {
        bool exists = findParameterSpec(c.model, c.key, c.variant) != nullptr;
        if (!exists && c.variant.empty())
            for (const ParameterSpec* s : parameterSpecsForModel(c.model)) exists = exists || c.key == s->key;
        CHECK(exists);
        if (!exists) std::printf("  no descriptor for %s.%s\n", c.model.c_str(), c.key.c_str());
        std::string bare = std::regex_replace(c.text, std::regex("\"[^\"]*\""), "\"\"");
        CHECK(!std::regex_search(bare, std::regex("[0-9]")));
    }

    // Task 41: filmGrain, spectral and crystal - each scalar exactly once.
    struct K { const char* m; const char* k; };
    static const K kTask41[] = {
        {"filmGrain","iso"},{"filmGrain","grainSize"},{"filmGrain","colorSaturation"},{"filmGrain","amplitude"},
        {"spectral","customExponent"},{"spectral","freqLow"},{"spectral","freqHigh"},
        {"spectral","anisotropy"},{"spectral","angle"},{"spectral","amplitude"},
        {"crystal","grainSize"},{"crystal","variability"},{"crystal","layers"},
        {"crystal","filling"},{"crystal","sensitivity"},{"crystal","amplitude"},
    };
    for (const K& e : kTask41) {
        int n = 0;
        for (const Call& c : calls) n += (c.model == e.m && c.key == e.k) ? 1 : 0;
        CHECK(n == 1);
        if (n != 1) std::printf("  %s.%s migrated %d times\n", e.m, e.k, n);
    }
    // Task 42: the mark/stipple models - each scalar exactly once.
    static const K kTask42[] = {
        {"stochastic","density"},{"stochastic","discSizeMin"},{"stochastic","discSizeMax"},
        {"stochastic","colorNoiseAmount"},{"stochastic","amplitude"},
        {"pointillist","sizeMin"},{"pointillist","sizeMax"},{"pointillist","vertices"},
        {"pointillist","angle"},{"pointillist","angleRange"},{"pointillist","warpMin"},
        {"pointillist","warpMax"},{"pointillist","lengthMin"},{"pointillist","lengthMax"},
        {"pointillist","segments"},{"pointillist","spacingMin"},{"pointillist","spacingMax"},
        {"pointillist","phases"},{"pointillist","jitter"},{"pointillist","buckets"},
        {"pointillist","bucketSaturation"},
        {"inkStipple","blurRadius"},{"inkStipple","lift"},{"inkStipple","noiseScale"},
        {"inkStipple","noiseAmount"},{"inkStipple","minRadius"},{"inkStipple","rippleAmount"},
        {"inkStipple","rippleScale"},{"inkStipple","sharpen"},
        {"voronoiStipple","spacing"},{"voronoiStipple","hysteresis"},{"voronoiStipple","maxRadius"},
        {"voronoiStipple","iterations"},{"voronoiStipple","samples"},{"voronoiStipple","dotScale"},
        {"voronoiStipple","minRadius"},{"voronoiStipple","jitter"},{"voronoiStipple","gamma"},
        {"saltPepper","amount"},{"saltPepper","balance"},{"saltPepper","size"},
    };
    CHECK(sizeof(kTask42) / sizeof(kTask42[0]) == 41);
    for (const K& e : kTask42) {
        int n = 0;
        for (const Call& c : calls) n += (c.model == e.m && c.key == e.k) ? 1 : 0;
        CHECK(n == 1);
        if (n != 1) std::printf("  %s.%s migrated %d times\n", e.m, e.k, n);
    }
    // No sliderRow remains anywhere in the filmGrain..saltPepper editor
    // branches (Tasks 41 + 42); blur onward is Task 44's.
    auto segment = [&](const char* from, const char* to) {
        size_t a = src.find(from), b = src.find(to, a);
        return (a == std::string::npos || b == std::string::npos) ? std::string() : src.substr(a, b - a);
    };
    std::string marks = segment("if (l.type == \"filmGrain\") {", "} else if (l.type == \"blur\") {");
    CHECK(!marks.empty());
    CHECK(marks.find("sliderRow(") == std::string::npos);
    // Legacy pointillist "warp" is only the displayed fallback, not Reset.
    CHECK(src.find("std::nullopt, legacyWarp") != std::string::npos);

    // Task 44 closes the checklist: EVERY descriptor in the table has exactly
    // one call site (blur radius's per-mode variants share one), except export
    // DPI, which is a QSpinBox with a "none" special value and was never a
    // sliderRow. And no sliderRow is left anywhere in this file (Tile Studio
    // still uses the shared sliderRow(), just not from here).
    std::vector<std::pair<std::string, std::string>> pairs;
    for (const ParameterSpec& s : parameterSpecs()) {
        std::pair<std::string, std::string> pr{s.model, s.key};
        if (std::find(pairs.begin(), pairs.end(), pr) == pairs.end()) pairs.push_back(pr);
    }
    int checked = 0;
    for (const auto& pr : pairs) {
        if (pr.first == "export" && pr.second == "dpi") continue;
        int n = 0;
        for (const Call& c : calls) n += (c.model == pr.first && c.key == pr.second) ? 1 : 0;
        CHECK(n == 1);
        if (n != 1) std::printf("  %s.%s has %d call sites\n", pr.first.c_str(), pr.second.c_str(), n);
        ++checked;
    }
    CHECK(checked == static_cast<int>(pairs.size()) - 1);
    CHECK(calls.size() == static_cast<size_t>(checked)); // no call without a descriptor pair
    CHECK(src.find("sliderRow(") == std::string::npos);
    CHECK(src.find("addOpacity();") != std::string::npos);
    { // the common Opacity row is one helper used by the four adjustment branches + the common section
        int uses = 0;
        for (size_t p = 0; (p = src.find("addOpacity();", p)) != std::string::npos; p += 13) ++uses;
        CHECK(uses == 5);
    }
    // Blur bounds come from the descriptor variants now, not hand-coded literals.
    CHECK(src.find("radMin") == std::string::npos && src.find("radDecimals") == std::string::npos);
    CHECK(src.find("effectiveBlurRadius(") != std::string::npos);
    // Blur display rule: a stored radius the engine will not use as-is is shown
    // as the effective value; an ordinary in-range one is left exactly alone.
    CHECK(effectiveBlurRadius(BlurMode::Kuwahara, 40.0f) == 16.0f);
    CHECK(effectiveBlurRadius(BlurMode::Kuwahara, 6.4f) == 7.0f);
    CHECK(effectiveBlurRadius(BlurMode::Kuwahara, 7.0f) == 7.0f);
    CHECK(effectiveBlurRadius(BlurMode::Surface, 40.0f) == 16.0f);
    { const float stored = static_cast<float>(6.123456789);
      CHECK(effectiveBlurRadius(BlurMode::Surface, stored) == stored); }
    // Kuwahara radius is a count: JSON integer; the others stay numbers.
    CHECK(parameterJsonValue(*findParameterSpec("blur", "radius", "kuwahara"), 7.0).is_number_integer());
    CHECK(parameterJsonValue(*findParameterSpec("blur", "radius", "gaussian"), 7.0).is_number_float());
    // Commit-only: the migrated controls never connect valueLive to a rebuild.
    CHECK(src.find("valueLive") == std::string::npos);
    CHECK(src.find("&NumericControl::valueCommitted") != std::string::npos);
    CHECK(src.find("parameterJsonValue(spec, v)") != std::string::npos);

    // Counts serialise as JSON integers, continuous values as numbers.
    const ParameterSpec* layers = findParameterSpec("crystal", "layers");
    const ParameterSpec* size = findParameterSpec("crystal", "grainSize");
    CHECK(layers && layers->isCount() && size && !size->isCount());
    nlohmann::json j;
    j["layers"] = parameterJsonValue(*layers, 6.0);
    j["grainSize"] = parameterJsonValue(*size, 1.6);
    CHECK(j["layers"].is_number_integer() && j["layers"].get<int>() == 6);
    CHECK(j["grainSize"].is_number_float() && j["grainSize"].get<double>() == 1.6);
    CHECK(j.dump() == R"({"grainSize":1.6,"layers":6})");
    CHECK(loadStackFromJson(R"({"grainLayers":[{"type":"crystal","parameters":)" +
                            j.dump() + "}]}").layers.size() == 1);

    // Every count descriptor serialises as a JSON integer, and integer counts
    // load through the engine for each Task 42 model.
    for (const K& e : kTask42) {
        const ParameterSpec* s = findParameterSpec(e.m, e.k);
        CHECK(s != nullptr);
        if (!s) continue;
        nlohmann::json v = parameterJsonValue(*s, s->def);
        CHECK(s->isCount() ? v.is_number_integer() : v.is_number_float());
    }
    CHECK(loadStackFromJson(R"({"grainLayers":[
        {"type":"pointillist","parameters":{"markType":"polygon","vertices":6,"segments":4,
                                            "phases":2,"buckets":7,"colorMode":"buckets"}},
        {"type":"voronoiStipple","parameters":{"iterations":5,"samples":24}},
        {"type":"saltPepper","parameters":{"size":2}}]})").layers.size() == 3);

    // Stock-dependent defaults: every stock's grainSize / colorSaturation /
    // amplitude, as a decimal, is a valid on-grid default for its descriptor.
    CHECK(floatAsDecimal(2.2f) == 2.2 && floatAsDecimal(1.55f) == 1.55 && floatAsDecimal(0.0f) == 0.0);
    for (const char* stock : {"custom", "kodakPortra400", "kodakPortra800", "kodakGold200",
                              "fujiSuperia400", "ilfordHp5", "kodakTriX"}) {
        FilmGrainParams d;
        d.stockProfile = stock;
        FilmGrain::applyStockProfile(d);
        const std::pair<const char*, float> vals[] = {{"grainSize", d.grainSizeUm},
                                                      {"colorSaturation", d.colorSaturation},
                                                      {"amplitude", d.amplitude}};
        for (const auto& v : vals) {
            ParameterSpec s = *findParameterSpec("filmGrain", v.first);
            s.def = floatAsDecimal(v.second);
            std::string why;
            CHECK(validateParameterSpec(s, &why));
            if (!why.empty()) std::printf("  %s %s: %s\n", stock, v.first, why.c_str());
        }
    }
}

void testCommitOnlyRebuild() {
    // --- the gesture rule: many live updates, at most ONE commit, none if
    // the value ended where it began ---
    {
        GestureCommit<int> g;
        CHECK(!g.end(5));                       // no gesture in progress
        g.begin(0);
        CHECK(g.active());
        for (int v = 1; v <= 50; ++v) { (void)v; } // live updates commit nothing
        CHECK(g.end(5));                        // one commit at the end
        CHECK(!g.active() && !g.end(5));        // ...and only one
        g.begin(3);
        CHECK(!g.end(3));                       // press + release, no change
        g.begin(3);
        CHECK(!g.end(3));                       // dragged away and back: same value
        g.begin(1);
        g.cancel();
        CHECK(!g.end(9));                       // a cancelled gesture never commits
        GestureCommit<std::array<float, 4>> ramp;
        ramp.begin({0.1f, 0.2f, 0.3f, 0.4f});
        CHECK(ramp.end({0.1f, 0.2f, 0.3f, 0.35f}));
        ramp.begin({0.1f, 0.2f, 0.3f, 0.4f});
        CHECK(!ramp.end({0.1f, 0.2f, 0.3f, 0.4f}));
        GestureCommit<LevelsValues> lv;
        LevelsValues a;
        lv.begin(a);
        LevelsValues b = editLevel(a, LevelsField::OutBlack, 0.25);
        CHECK(lv.end(b));
        lv.begin(b);
        CHECK(!lv.end(editLevel(b, LevelsField::OutBlack, 0.25))); // an edit that changes nothing
    }

    // --- source assertions: rebuilds happen on COMMIT only ---
    const std::string src = readSourceFile("src/gui/main_window.cpp");
    CHECK(!src.empty());
    auto count = [](const std::string& s, const std::string& needle) {
        int n = 0;
        for (size_t p = 0; (p = s.find(needle, p)) != std::string::npos; p += needle.size()) ++n;
        return n;
    };
    // No live signal is connected to a rebuild in Grain Studio.
    CHECK(src.find("valueLive") == std::string::npos);
    CHECK(src.find("&BlendIfBar::valuesChanged") == std::string::npos);
    CHECK(src.find("&LevelsWidget::valuesChanged") == std::string::npos);
    CHECK(src.find("&CurveWidget::pointsChanged") == std::string::npos);
    // The drag-driven editors and every numeric control connect to their COMMIT signal.
    CHECK(count(src, "&BlendIfBar::valuesCommitted") == 1);
    CHECK(count(src, "&LevelsWidget::valuesCommitted") == 1);
    CHECK(count(src, "&CurveWidget::pointsCommitted") == 1);
    CHECK(count(src, "&NumericControl::valueCommitted") == 3); // addNumeric, addNumericField, addBase
    // Each numeric commit handler performs exactly ONE rebuild.
    for (size_t p = 0; (p = src.find("&NumericControl::valueCommitted", p)) != std::string::npos; p += 10) {
        size_t open = src.rfind("connect(", p);
        CHECK(open != std::string::npos);
        std::string call = balancedCall(src, open + 7);
        CHECK(count(call, "rebuildStack()") == 1);
    }
    // ...because the writer callbacks only WRITE: none of them rebuild.
    {
        size_t a = src.find("auto addNumericField ="), b = src.find("if (l.type == \"filmGrain\") {");
        CHECK(a != std::string::npos && b != std::string::npos && a < b);
        CHECK(count(src.substr(a, b - a), "rebuildStack()") == 1); // only addNumericField's own
        size_t sa = src.find("auto setp ="), sb = src.find("auto addBase =");
        CHECK(sa != std::string::npos && sb != std::string::npos && sa < sb);
        CHECK(count(src.substr(sa, sb - sa), "rebuildStack()") == 0);
        size_t ta = src.find("auto setTint ="), tb = src.find("auto addTint =");
        CHECK(ta != std::string::npos && tb != std::string::npos && ta < tb);
        CHECK(count(src.substr(ta, tb - ta), "rebuildStack()") == 0);
    }
    // The custom widgets emit their COMMIT signal only at the end of a
    // gesture (release / discrete edit), never from the per-move handler.
    auto moveBody = [&](const char* file, const char* from, const char* to) {
        const std::string w = readSourceFile(file);
        size_t a = w.find(from), b = w.find(to, a);
        return (a == std::string::npos || b == std::string::npos) ? std::string() : w.substr(a, b - a);
    };
    std::string bm = moveBody("src/gui/blendif_bar.cpp", "void BlendIfBar::mouseMoveEvent", "void BlendIfBar::mouseReleaseEvent");
    std::string lm = moveBody("src/gui/levels_widget.cpp", "void LevelsWidget::mouseMoveEvent", "void LevelsWidget::mouseReleaseEvent");
    std::string cm = moveBody("src/gui/curve_widget.cpp", "void CurveWidget::mouseMoveEvent", "void CurveWidget::mouseReleaseEvent");
    CHECK(!bm.empty() && !lm.empty() && !cm.empty());
    CHECK(bm.find("Committed") == std::string::npos && bm.find("valuesChanged") != std::string::npos);
    CHECK(lm.find("Committed") == std::string::npos && lm.find("valuesChanged") != std::string::npos);
    CHECK(cm.find("Committed") == std::string::npos && cm.find("pointsChanged") != std::string::npos);
    // Tile Studio keeps its live connections (its own preview relies on them).
    const std::string tile = readSourceFile("src/tilegui/tile_window.cpp");
    CHECK(tile.find("&LevelsWidget::valuesChanged") != std::string::npos);
    CHECK(tile.find("&CurveWidget::pointsChanged") != std::string::npos);
    // Model reconstruction is not triggered by anything but the paths above:
    // GUI code constructs a stack from JSON in exactly these four places.
    CHECK(count(src, "loadStackFromJson(") == 4);
    // Histograms are computed when the SOURCE changes - image open and RAW
    // redevelopment - never per edit.
    CHECK(count(src, "computeHistograms();") == 2);
    {
        size_t o = src.find("bool MainWindow::openImagePath"), r = src.find("bool MainWindow::redevelopRaw");
        size_t a = src.find("void MainWindow::addRecentFile");
        CHECK(o != std::string::npos && r != std::string::npos && a != std::string::npos && o < r && r < a);
        CHECK(count(src.substr(o, r - o), "computeHistograms();") == 1);
        CHECK(count(src.substr(r, a - r), "computeHistograms();") == 1);
    }
}

// A stand-in for the RAW reader: like the real RawReader it consults the
// global RawDevelopOptions when it is constructed, so changing the option
// really changes the decoded pixels. Every pixel of one decode carries the
// same mode "block" (value / 40 == mode + 1), which makes a torn or mixed
// snapshot detectable.
class MockRawReader final : public ImageReader {
public:
    explicit MockRawReader(int w = 8, int h = 6, bool throwMidRead = false)
        : mode_(rawDevelopOptions().highlightMode), throwMidRead_(throwMidRead) {
        info_.width = w;
        info_.height = h;
        info_.channels = 3;
        info_.bitDepth = 16;
    }
    const ImageInfo& info() const override { return info_; }
    void readRows(int count, float* dst) override {
        if (throwMidRead_) throw std::runtime_error("read failed part-way");
        for (int r = 0; r < count; ++r, ++row_)
            for (int x = 0; x < info_.width; ++x)
                for (int c = 0; c < 3; ++c)
                    *dst++ = static_cast<float>((mode_ + 1) * 40 + (x + row_ + c) % 16) / 255.0f;
    }
private:
    ImageInfo info_;
    int mode_;
    bool throwMidRead_;
    int row_ = 0;
};

void testRawRedevelop() {
    const RawDevelopOptions savedOptions = rawDevelopOptions();
    const ReaderFactory mock = [](const std::string&) {
        return std::unique_ptr<ImageReader>(new MockRawReader());
    };
    const ReaderFactory failing = [](const std::string&) -> std::unique_ptr<ImageReader> {
        throw std::runtime_error("cannot decode this file");
    };
    const ReaderFactory failsMidRead = [](const std::string&) {
        return std::unique_ptr<ImageReader>(new MockRawReader(8, 6, true));
    };
    const ReaderFactory otherGeometry = [](const std::string&) {
        return std::unique_ptr<ImageReader>(new MockRawReader(9, 6));
    };
    const ReaderFactory tooBig = [](const std::string&) {
        return std::unique_ptr<ImageReader>(new MockRawReader(20000, 10000));
    };
    auto block = [](uint16_t px) { return (px / 257) / 40; }; // == mode + 1

    // The Grain Studio session state that must ride out a redevelopment.
    const std::string stackJson = kPresetJson;
    const size_t layerCount = loadStackFromJson(stackJson).layers.size();

    SourceDocument doc;
    const SourceDocument* const identity = &doc;
    std::string err;
    CHECK(!doc.loaded() && !doc.snapshot() && doc.revision() == 0);
    CHECK(!doc.redevelop(&err, mock) && !err.empty()); // nothing loaded: nothing to redevelop

    setRawDevelopOptions({2});
    CHECK(doc.load("/photos/shot.dng", &err, mock));
    const auto before = doc.snapshot();
    CHECK(before && doc.revision() == 1 && doc.path() == "/photos/shot.dng");
    CHECK(block(before->pixels.front()) == 3 && block(before->pixels.back()) == 3);

    // --- changing the RAW option and redeveloping changes the decoded source
    setRawDevelopOptions({0});
    CHECK(doc.redevelop(&err, mock));
    const auto after = doc.snapshot();
    CHECK(after && after != before && after->pixels != before->pixels);
    CHECK(block(after->pixels.front()) == 1 && block(after->pixels.back()) == 1);
    // ...while the document keeps its identity and geometry
    CHECK(&doc == identity && doc.path() == "/photos/shot.dng" && doc.revision() == 2);
    CHECK(after->info.width == before->info.width && after->info.height == before->info.height &&
          after->info.channels == before->info.channels);
    // A reader holding the OLD snapshot still sees it intact (never mutated).
    CHECK(block(before->pixels.front()) == 3 && block(before->pixels.back()) == 3);
    // Session state is not something redevelopment can touch.
    CHECK(stackJson == kPresetJson && loadStackFromJson(stackJson).layers.size() == layerCount);

    // --- every failure leaves the old decode, path and revision exactly as they were
    for (const ReaderFactory* bad : {&failing, &failsMidRead, &otherGeometry, &tooBig}) {
        setRawDevelopOptions({3});
        err.clear();
        CHECK(!doc.redevelop(&err, *bad));
        CHECK(!err.empty());
        CHECK(doc.snapshot() == after);        // the very same snapshot object
        CHECK(doc.revision() == 2 && doc.path() == "/photos/shot.dng");
        CHECK(block(doc.snapshot()->pixels.front()) == 1);
    }
    // A failed load of a DIFFERENT file also leaves the loaded document alone.
    CHECK(!doc.load("/photos/other.dng", &err, failing));
    CHECK(doc.snapshot() == after && doc.path() == "/photos/shot.dng" && doc.revision() == 2);
    // A geometry change is reported as such, not swallowed.
    err.clear();
    CHECK(!doc.redevelop(&err, otherGeometry) && err.find("geometry") != std::string::npos);
    // The 150MP preview cap trips before anything is allocated.
    CHECK(!doc.load("/photos/huge.dng", &err, tooBig) && err.find("150MP") != std::string::npos);

    // --- redevelopment is repeatable and reversible (switching back restores the look)
    setRawDevelopOptions({2});
    CHECK(doc.redevelop(&err, mock));
    CHECK(doc.snapshot()->pixels == before->pixels && doc.revision() == 3);

    // --- render threads read snapshots while redevelopment swaps them: every
    // snapshot is internally consistent (one mode), never a mix
    {
        std::atomic<bool> stop{false};
        std::atomic<int> torn{0}, reads{0};
        std::vector<std::thread> readers;
        for (int i = 0; i < 4; ++i)
            readers.emplace_back([&] {
                while (!stop.load()) {
                    auto s = doc.snapshot();
                    if (!s) continue;
                    const int b0 = block(s->pixels.front());
                    for (uint16_t px : s->pixels)
                        if (block(px) != b0) ++torn;
                    if (b0 != 1 && b0 != 3 && b0 != 4) ++torn;
                    ++reads;
                }
            });
        for (int i = 0; i < 60; ++i) {
            setRawDevelopOptions({i % 3 == 0 ? 0 : i % 3 == 1 ? 2 : 3});
            CHECK(doc.redevelop(&err, mock));
        }
        stop.store(true);
        for (auto& th : readers) th.join();
        CHECK(torn.load() == 0 && reads.load() > 0);
    }
    setRawDevelopOptions(savedOptions);

    // --- only RAW documents are redevelopable; every other image never is
    for (const char* raw : {"/a/IMG_1.dng", "x.CR2", "x.Nef", "/p/q.arw", "x.RAF"})
        CHECK(isRedevelopablePath(raw));
    for (const char* other : {"x.tif", "x.tiff", "x.png", "x.jpg", "x.jpeg", "noext",
                              "/dir.with.dots/photo", "x.dng.tif", ""})
        CHECK(!isRedevelopablePath(other));

    // --- source assertions: the redevelop path is NOT the new-document path
    const std::string src = readSourceFile("src/gui/main_window.cpp");
    auto between = [&](const std::string& s, const char* from, const char* to) {
        size_t a = s.find(from), b = s.find(to, a == std::string::npos ? 0 : a + 1);
        return (a == std::string::npos || b == std::string::npos) ? std::string() : s.substr(a, b - a);
    };
    const std::string body = between(src, "bool MainWindow::redevelopRaw", "void MainWindow::addRecentFile");
    CHECK(!body.empty());
    for (const char* needed : {"isRedevelopablePath(", "doc_->redevelop(", "setRawDevelopOptions(previous)",
                               "discardLock(", "computeHistograms()", "++stackRev_",
                               "renderGen_.fetch_add", "previewCache_.clear()", "lastReqView_",
                               "schedulePreview()"}) {
        CHECK(body.find(needed) != std::string::npos);
        if (body.find(needed) == std::string::npos) std::printf("  redevelopRaw is missing %s\n", needed);
    }
    // It never runs the full new-document reset, and never touches the layer
    // stack, edit state, file association, view, or any panel.
    for (const char* forbidden : {"openImagePath(", "make_shared<ImageDocument>", "doc_ =", "doc_.reset",
                                  "layers_", "baseJson_", "rebuildStack", "loadStackFromJson", "stackJson",
                                  "setImageSize", "addRecentFile", "rebuildBaseEditor", "rebuildEditor",
                                  "refreshLayerList", "selectedLayer_", "flow_", "statusInfo_", "viewport_"}) {
        CHECK(body.find(forbidden) == std::string::npos);
        if (body.find(forbidden) != std::string::npos) std::printf("  redevelopRaw must not use %s\n", forbidden);
    }
    // Failure restores the previous option BEFORE the choice is persisted, and
    // the failure branch has its own return (no fallback to another mode).
    {
        const size_t restore = body.find("setRawDevelopOptions(previous)");
        const size_t persist = body.find("QSettings().setValue(QStringLiteral(\"rawHighlight\")");
        const size_t warn = body.find("QMessageBox::warning");
        CHECK(restore != std::string::npos && persist != std::string::npos && warn != std::string::npos);
        CHECK(restore < persist && warn < persist);
        CHECK(body.find("return false;", restore) < persist);
    }
    // The RAW combo goes through redevelopRaw, never a reopen, and persists nothing itself.
    const std::string combo = between(src, "QPointer<QComboBox> rawCombo", "rrf->addRow(QStringLiteral(\"Highlights\")");
    CHECK(!combo.empty());
    CHECK(combo.find("redevelopRaw(") != std::string::npos);
    CHECK(combo.find("openImagePath(") == std::string::npos);
    CHECK(combo.find("rawHighlight") == std::string::npos);
    // The RAW section is only built for RAW documents.
    {
        const size_t box = src.find("auto* rawBox = new QGroupBox");
        CHECK(box != std::string::npos && box > 200);
        CHECK(src.substr(box - 200, 200).find("isRawExtension(") != std::string::npos);
    }
    // A normal open is unchanged: it still applies the saved option and builds a fresh document.
    const std::string open = between(src, "bool MainWindow::openImagePath", "bool MainWindow::redevelopRaw");
    CHECK(open.find("setRawDevelopOptions(ro)") != std::string::npos);
    CHECK(open.find("make_shared<ImageDocument>") != std::string::npos);
    CHECK(open.find("viewport_->setImageSize") != std::string::npos);
    // ImageDocument::redevelop delegates to the in-place snapshot swap, not load().
    const std::string docSrc = readSourceFile("src/gui/image_document.cpp");
    const std::string docRedevelop = between(docSrc, "bool ImageDocument::redevelop", "ImageInfo ImageDocument::info");
    CHECK(docRedevelop.find("src_.redevelop(") != std::string::npos && docRedevelop.find("load(") == std::string::npos);
    // Task 50 is untouched: redevelopment triggers no stack rebuild and adds no live connection.
    CHECK(src.find("valueLive") == std::string::npos);
}

void testBwMixer() {
    // Pure red at reds weight w -> gray = w exactly (PS decomposition).
    GrainStack stack = loadStackFromJson(R"({"grainLayers": [
        {"type": "blackWhite",
         "parameters": {"reds": 0.9, "yellows": 0.1, "blues": 0.0}}
    ]})");
    const PixelAdjustment* bw = stack.layers[0].adjustment.get();
    float red[3] = {1.0f, 0.0f, 0.0f};
    bw->apply(red);
    CHECK(std::abs(red[0] - 0.9f) < 1e-5f && red[0] == red[1] && red[1] == red[2]);
    // Pure yellow -> yellows weight.
    float yellow[3] = {1.0f, 1.0f, 0.0f};
    bw->apply(yellow);
    CHECK(std::abs(yellow[0] - 0.1f) < 1e-5f);
    // Pure blue with blues 0 -> black.
    float blue[3] = {0.0f, 0.0f, 1.0f};
    bw->apply(blue);
    CHECK(blue[0] < 1e-5f);
    // Neutral gray is untouched by any weights.
    float gray[3] = {0.42f, 0.42f, 0.42f};
    bw->apply(gray);
    CHECK(std::abs(gray[0] - 0.42f) < 1e-5f);
}

void testPointillistStipple() {
    // Ink stipple on the gradient: dark side should be densely covered by
    // near-black dots, bright side mostly paper. Full replacement (add,
    // opacity 1) means output far from the original gradient everywhere.
    GrainStack stack = loadStackFromJson(R"({"grainLayers": [
        {"type": "pointillist",
         "parameters": {"markType": "dot", "sizeMin": 1.5, "sizeMax": 2.5,
                        "spacingMin": 2.5, "spacingMax": 16,
                        "colorMode": "fixed", "markColor": [0.1, 0.1, 0.1],
                        "background": [0.95, 0.95, 0.95], "seed": 77},
         "opacity": 1.0, "blendMode": "add"}
    ]})");
    MemReader reader(200, 160, 3);
    MemWriter writer;
    writer.rowVals = 200 * 3;
    ColorManager cm({}, 3);
    PipelineOptions opt;
    opt.tileSize = 64;
    applyGrain(reader, writer, stack, cm, opt);

    auto meanRegion = [&](int xlo, int xhi) {
        double sum = 0;
        int n = 0;
        for (int y = 20; y < 140; ++y)
            for (int x = xlo; x < xhi; ++x, ++n)
                sum += writer.data[(static_cast<size_t>(y) * 200 + x) * 3];
        return sum / n;
    };
    double dark = meanRegion(5, 45);    // dense ink -> low mean
    double bright = meanRegion(155, 195); // sparse -> mostly paper
    CHECK(dark < 0.55);
    CHECK(bright > 0.75);
    CHECK(bright - dark > 0.2); // tone-adaptive density is working
}

void testHalationGlow() {
    // Halation alone on the gradient: pixels just below the threshold edge
    // must be lifted by the glow bleeding from the bright side, and the
    // dark far side must stay untouched.
    GrainStack stack = loadStackFromJson(R"({"grainLayers": [
        {"type": "halation",
         "parameters": {"threshold": 0.7, "radiusPx": 12, "strength": 1.0}}
    ]})");
    MemReader reader(200, 160, 3);
    MemWriter writer;
    writer.rowVals = 200 * 3;
    ColorManager cm({}, 3);
    PipelineOptions opt;
    opt.tileSize = 64;
    applyGrain(reader, writer, stack, cm, opt);

    auto at = [&](int x, int c) {
        return writer.data[(static_cast<size_t>(80) * 200 + x) * 3 + c];
    };
    auto orig = [&](int x) { return static_cast<float>(x) / 199.0f; };
    // x=145: inside the glow zone — red is lifted by the halo.
    CHECK(at(145, 0) > orig(145) + 0.005f);
    // x=136: just below the threshold edge — glow bleeds leftward.
    CHECK(at(136, 0) > orig(136) + 0.001f);
    // Tint: red lifted more than blue.
    CHECK(at(145, 0) - orig(145) > at(145, 2) - orig(145));
    // Far dark side: no glow reaches x=20.
    CHECK(std::abs(at(20, 0) - orig(20)) < 1e-4f);
}

void testHighlightShadowRecovery() {
    BasePointOps id;
    CHECK(id.isIdentity()); // new fields default to a no-op
    BasePointOps op;
    op.highlights = -1.0f; // recover
    op.shadows = 0.5f;     // open shadows
    CHECK(!op.isIdentity());
    float prev = -1.0f;
    bool mono = true;
    float atHi = 0.0f;
    for (int i = 0; i <= 100; ++i) {
        float e = static_cast<float>(i) / 100.0f;
        float px[3] = {e, e, e};
        op.apply(px, 1, 3);
        if (px[0] < prev - 1e-5f) mono = false;
        prev = px[0];
        if (i == 0) CHECK(px[0] < 1e-4f);           // black pinned
        if (i == 100) CHECK(px[0] > 1.0f - 1e-4f);  // white pinned
        if (i == 75) atHi = px[0];
    }
    CHECK(mono);           // endpoint-fixed bells never invert
    CHECK(atHi < 0.75f);   // highlights=-1 recovered (darkened) the highlight
    float g0[1] = {0.0f}, g1[1] = {1.0f};
    op.apply(g0, 1, 1);
    op.apply(g1, 1, 1); // gray path: endpoints still pinned
    CHECK(g0[0] < 1e-4f && g1[0] > 1.0f - 1e-4f);
}

void testRawReaderOnWorkerThread() {
    // Regression: RawReader must be constructible on a std::thread with the
    // default 512KB macOS stack (LibRaw state used to live on the stack and
    // blew the guard page during GUI export). The error path constructs the
    // full decoder, which is what matters here.
    std::thread([] {
        bool threw = false;
        try {
            openReader("/nonexistent/file.dng");
        } catch (const std::exception&) {
            threw = true;
        }
        CHECK(threw);
    }).join();
}

void testGrayAndAlphaChannels() {
    GrainStack stack = loadStackFromJson(kPresetJson);
    ColorManager cm({}, 1);
    // Grayscale: must run and produce grain.
    {
        MemReader reader(100, 80, 1);
        MemWriter writer;
        writer.rowVals = 100;
        PipelineOptions opt;
        opt.tileSize = 64;
        applyGrain(reader, writer, stack, cm, opt);
        CHECK(writer.data.size() == 100u * 80u);
        double dev = 0;
        for (size_t i = 0; i < writer.data.size(); ++i) {
            float x = static_cast<float>(i % 100) / 99.0f;
            dev += std::abs(writer.data[i] - x);
        }
        CHECK(dev / static_cast<double>(writer.data.size()) > 1e-4);
    }
    // RGBA: alpha must pass through bit-exact.
    {
        MemReader reader(100, 80, 4);
        MemWriter writer;
        writer.rowVals = 100 * 4;
        ColorManager cm4({}, 4);
        PipelineOptions opt;
        opt.tileSize = 64;
        applyGrain(reader, writer, stack, cm4, opt);
        bool alphaIntact = true;
        for (size_t p = 0; p < writer.data.size() / 4; ++p) {
            float expected = static_cast<float>(p % 100) / 99.0f;
            // Multi-pass stacks materialize 16-bit intermediates; alpha
            // survives within one quantization step.
            if (std::abs(writer.data[p * 4 + 3] - expected) > 1.0f / 65535.0f)
                alphaIntact = false;
        }
        CHECK(alphaIntact);
    }
}

void testGrainPlateStats() {
    // A plate over mid-gray should stay centered near 0.5 with modest
    // spread. Uses grain-only layers: replacement-style layers (pointillist,
    // inkStipple) legitimately re-render the plate and are excluded.
    GrainStack stack = loadStackFromJson(R"({
      "grainLayers": [
        {"type": "filmGrain",
         "parameters": {"stockProfile": "kodakPortra400", "iso": 800,
                        "colorSaturation": 60, "seed": 42},
         "opacity": 0.8, "blendMode": "add"},
        {"type": "stochastic",
         "parameters": {"density": 0.4, "discSizeMin": 1, "discSizeMax": 6,
                        "colorNoise": true, "seed": 7},
         "opacity": 0.5, "blendMode": "softLight"},
        {"type": "spectral",
         "parameters": {"spectrumType": "blue", "freqLow": 0.05,
                        "freqHigh": 0.5, "seed": 9},
         "opacity": 0.4, "blendMode": "overlay"},
        {"type": "crystal",
         "parameters": {"grainSize": 1.6, "layers": 5, "filling": 0.5,
                        "sensitivity": 0.5, "seed": 11},
         "opacity": 0.3, "blendMode": "add"},
        {"type": "halation",
         "parameters": {"threshold": 0.7, "radiusPx": 12, "strength": 0.8},
         "opacity": 0.8}
      ]})");
    MemWriter writer;
    writer.rowVals = 256 * 3;
    PipelineOptions opt;
    opt.tileSize = 128;
    renderGrainPlate(256, 256, writer, stack, opt);
    double sum = 0, sum2 = 0;
    for (float v : writer.data) {
        sum += v;
        sum2 += static_cast<double>(v) * v;
    }
    double mean = sum / static_cast<double>(writer.data.size());
    double std = std::sqrt(sum2 / static_cast<double>(writer.data.size()) - mean * mean);
    CHECK(std::abs(mean - 0.5) < 0.01);
    CHECK(std > 0.005 && std < 0.15);
}

void testAdjustAndHighPass() {
    // Invert: amount 1 is the negative; applying twice restores.
    {
        InvertAdjust inv(1.0f);
        float px[3] = {0.25f, 0.5f, 0.8f};
        inv.apply(px);
        CHECK(std::fabs(px[0] - 0.75f) < 1e-6f);
        inv.apply(px);
        CHECK(std::fabs(px[0] - 0.25f) < 1e-6f);
        CHECK(std::fabs(px[2] - 0.8f) < 1e-6f);
    }
    // HueSat: all-zero parameters are an exact no-op.
    {
        HueSatAdjust hs(HueSatParams{});
        float px[3] = {0.3f, 0.6f, 0.1f};
        hs.apply(px);
        CHECK(std::fabs(px[0] - 0.3f) < 1e-5f);
        CHECK(std::fabs(px[1] - 0.6f) < 1e-5f);
        CHECK(std::fabs(px[2] - 0.1f) < 1e-5f);
    }
    // GradientMap: black lands on the shadow stop, white on the highlight.
    {
        GradientMapParams gm;
        gm.shadow[0] = 0.1f; gm.shadow[2] = 0.2f;
        gm.high[1] = 1.0f; gm.high[2] = 0.8f;
        GradientMapAdjust g(gm);
        float lo[3] = {0, 0, 0}, hi[3] = {1, 1, 1};
        g.apply(lo);
        g.apply(hi);
        CHECK(std::fabs(lo[0] - 0.1f) < 1e-5f);
        CHECK(std::fabs(lo[2] - 0.2f) < 1e-5f);
        CHECK(std::fabs(hi[2] - 0.8f) < 1e-5f);
    }
    // High pass: tile-invariant, and flat input has zero detail energy.
    {
        HighPassParams hp;
        hp.radius = 4;
        hp.amount = 1.5f;
        HighPassLayer layer(hp);
        const int m = layer.lumaMarginFor(64);
        const int w = 32, h = 24;
        auto renderAt = [&](int64_t x0, int64_t y0, int cw, int ch,
                            bool flat) {
            std::vector<float> ctx(static_cast<size_t>(cw + 2 * m) *
                                   (ch + 2 * m) * 3);
            for (int y = -m; y < ch + m; ++y)
                for (int x = -m; x < cw + m; ++x) {
                    float v = flat ? 0.5f
                                   : 0.5f + 0.4f *
                                         std::sin((x0 + x) * 0.35f) *
                                         std::cos((y0 + y) * 0.21f);
                    for (int c = 0; c < 3; ++c)
                        ctx[(static_cast<size_t>(y + m) * (cw + 2 * m) +
                             (x + m)) * 3 + c] = v * (c == 1 ? 0.9f : 1.0f);
                }
            RenderRegion r{x0, y0, cw, ch, 64, 64};
            r.lumaMargin = m;
            r.lumaStride = cw + 2 * m;
            r.colorCtx = ctx.data();
            std::vector<float> out(static_cast<size_t>(cw) * ch * 3);
            layer.render(r, nullptr, out.data());
            return out;
        };
        auto whole = renderAt(5, 3, w, h, false);
        auto top = renderAt(5, 3, w, h / 2, false);
        auto bot = renderAt(5, 3 + h / 2, w, h / 2, false);
        bool same = true;
        for (int y = 0; y < h && same; ++y)
            for (int x = 0; x < w * 3; ++x) {
                float a = whole[static_cast<size_t>(y) * w * 3 + x];
                float b = y < h / 2
                              ? top[static_cast<size_t>(y) * w * 3 + x]
                              : bot[static_cast<size_t>(y - h / 2) * w * 3 + x];
                if (a != b) { same = false; break; }
            }
        CHECK(same);
        auto flat = renderAt(0, 0, w, h, true);
        float peak = 0.0f;
        for (float v : flat) peak = std::max(peak, std::fabs(v));
        CHECK(peak < 1e-5f);
    }
    // Ink stipple pre-blur off (radius 0): parses and renders
    // tile-invariantly with the blur passes skipped.
    {
        GrainStack st = loadStackFromJson(R"({"name":"t","grainLayers":[
            {"type":"inkStipple","parameters":{"blurRadius":0,"seed":7},
             "input":"original"}]})");
        CHECK(st.layers.size() == 1 && st.layers[0].model != nullptr);
        const GrainModel& mdl = *st.layers[0].model;
        const int m = mdl.lumaMarginFor(64);
        const int w = 32, h = 24;
        auto renderAt = [&](int64_t x0, int64_t y0, int cw, int ch) {
            const int Pw = cw + 2 * m, Ph = ch + 2 * m;
            std::vector<float> luma(static_cast<size_t>(Pw) * Ph);
            std::vector<float> ctx(static_cast<size_t>(Pw) * Ph * 3);
            for (int y = 0; y < Ph; ++y)
                for (int x = 0; x < Pw; ++x) {
                    int64_t gx = x0 - m + x, gy = y0 - m + y;
                    float v = 0.5f + 0.45f * std::sin(gx * 0.23f) *
                                          std::cos(gy * 0.17f);
                    luma[static_cast<size_t>(y) * Pw + x] = v;
                    for (int c = 0; c < 3; ++c)
                        ctx[(static_cast<size_t>(y) * Pw + x) * 3 + c] = v;
                }
            RenderRegion r{x0, y0, cw, ch, 64, 64};
            r.lumaMargin = m;
            r.lumaStride = Pw;
            r.colorCtx = ctx.data();
            std::vector<float> out(static_cast<size_t>(cw) * ch * 3);
            mdl.render(r, luma.data(), out.data());
            return out;
        };
        auto whole = renderAt(3, 2, w, h);
        auto top = renderAt(3, 2, w, h / 2);
        auto bot = renderAt(3, 2 + h / 2, w, h / 2);
        bool same = true;
        for (int y = 0; y < h && same; ++y)
            for (int x = 0; x < w * 3; ++x) {
                float a = whole[static_cast<size_t>(y) * w * 3 + x];
                float b = y < h / 2
                              ? top[static_cast<size_t>(y) * w * 3 + x]
                              : bot[static_cast<size_t>(y - h / 2) * w * 3 + x];
                if (a != b) { same = false; break; }
            }
        CHECK(same);
    }
    // Voronoi stippling: bounded-light-cone Lloyd must be tile-invariant.
    {
        VoronoiStippleParams vp;
        vp.spacing = 6;
        vp.iterations = 2;
        vp.samples = 16;
        vp.seed = 11;
        VoronoiStipple mdl(vp);
        const int m = mdl.lumaMarginFor(256);
        CHECK(m > 0 && m < 200);
        const int w = 48, h = 32;
        auto renderAt = [&](int64_t x0, int64_t y0, int cw, int ch) {
            const int Pw = cw + 2 * m, Ph = ch + 2 * m;
            std::vector<float> luma(static_cast<size_t>(Pw) * Ph);
            std::vector<float> ctx(static_cast<size_t>(Pw) * Ph * 3);
            for (int y = 0; y < Ph; ++y)
                for (int x = 0; x < Pw; ++x) {
                    int64_t gx = x0 - m + x, gy = y0 - m + y;
                    float v = 0.5f + 0.45f * std::sin(gx * 0.05f) *
                                          std::cos(gy * 0.041f);
                    luma[static_cast<size_t>(y) * Pw + x] = v;
                    for (int c = 0; c < 3; ++c)
                        ctx[(static_cast<size_t>(y) * Pw + x) * 3 + c] = v;
                }
            RenderRegion r{x0, y0, cw, ch, 4096, 4096};
            r.lumaMargin = m;
            r.lumaStride = Pw;
            r.colorCtx = ctx.data();
            std::vector<float> out(static_cast<size_t>(cw) * ch * 3);
            mdl.render(r, luma.data(), out.data());
            return out;
        };
        auto whole = renderAt(100, 60, w, h);
        auto left = renderAt(100, 60, w / 2, h);
        auto right = renderAt(100 + w / 2, 60, w / 2, h);
        bool same = true;
        for (int y = 0; y < h && same; ++y)
            for (int x = 0; x < w; ++x)
                for (int c = 0; c < 3; ++c) {
                    float a = whole[(static_cast<size_t>(y) * w + x) * 3 + c];
                    float b =
                        x < w / 2
                            ? left[(static_cast<size_t>(y) * (w / 2) + x) * 3 + c]
                            : right[(static_cast<size_t>(y) * (w / 2) + x -
                                     w / 2) * 3 + c];
                    if (a != b) { same = false; break; }
                }
        CHECK(same);
        // The field must not be empty: some ink coverage somewhere.
        float mn = 0.0f;
        for (float v : whole) mn = std::min(mn, v);
        CHECK(mn < -0.01f); // dots darken the mid-tone canvas delta
    }
    // Adaptive (Linde-Buzo-Gray) placement: split/remove decisions are
    // per-cell and bounded, so the field must stay tile-invariant.
    {
        VoronoiStippleParams vp;
        vp.spacing = 6;
        vp.iterations = 3;
        vp.samples = 16;
        vp.seed = 23;
        vp.placement = VoronoiPlacement::Adaptive;
        VoronoiStipple mdl(vp);
        const int m = mdl.lumaMarginFor(256);
        CHECK(m > 0 && m < 250);
        const int w = 48, h = 32;
        auto renderAt = [&](int64_t x0, int64_t y0, int cw, int ch) {
            const int Pw = cw + 2 * m, Ph = ch + 2 * m;
            std::vector<float> luma(static_cast<size_t>(Pw) * Ph);
            std::vector<float> ctx(static_cast<size_t>(Pw) * Ph * 3);
            for (int y = 0; y < Ph; ++y)
                for (int x = 0; x < Pw; ++x) {
                    int64_t gx = x0 - m + x, gy = y0 - m + y;
                    float v = 0.5f + 0.45f * std::sin(gx * 0.05f) *
                                          std::cos(gy * 0.041f);
                    luma[static_cast<size_t>(y) * Pw + x] = v;
                    for (int c = 0; c < 3; ++c)
                        ctx[(static_cast<size_t>(y) * Pw + x) * 3 + c] = v;
                }
            RenderRegion r{x0, y0, cw, ch, 4096, 4096};
            r.lumaMargin = m;
            r.lumaStride = Pw;
            r.colorCtx = ctx.data();
            std::vector<float> out(static_cast<size_t>(cw) * ch * 3);
            mdl.render(r, luma.data(), out.data());
            return out;
        };
        auto whole = renderAt(200, 90, w, h);
        auto top = renderAt(200, 90, w, h / 2);
        auto bot = renderAt(200, 90 + h / 2, w, h / 2);
        bool same = true;
        for (int y = 0; y < h && same; ++y)
            for (int x = 0; x < w * 3; ++x) {
                float a = whole[static_cast<size_t>(y) * w * 3 + x];
                float b = y < h / 2
                              ? top[static_cast<size_t>(y) * w * 3 + x]
                              : bot[static_cast<size_t>(y - h / 2) * w * 3 + x];
                if (a != b) { same = false; break; }
            }
        CHECK(same);
        float mn = 0.0f;
        for (float v : whole) mn = std::min(mn, v);
        CHECK(mn < -0.01f);
    }
    // The new types parse, with their routing/blend defaults.
    {
        GrainStack st = loadStackFromJson(R"({"name":"t","grainLayers":[
            {"type":"highPass","parameters":{"radius":6,"amount":2}},
            {"type":"invert"},
            {"type":"hueSat","parameters":{"hue":90}},
            {"type":"gradientMap","parameters":{"midPos":0.4}}]})");
        CHECK(st.layers.size() == 4);
        CHECK(st.layers[0].model != nullptr);
        CHECK(st.layers[0].blendMode == BlendMode::Overlay);
        CHECK(st.layers[0].fromComposite);
        CHECK(st.layers[1].adjustment != nullptr);
        CHECK(st.layers[2].adjustment != nullptr);
        CHECK(st.layers[3].adjustment != nullptr);
    }
}

void testVoronoiGpuDraft() {
    if (!gpuVoronoiAvailable()) {
        std::printf("  (no Metal device — GPU draft test skipped)\n");
        return;
    }
    for (int mode = 0; mode < 2; ++mode) {
    VoronoiStippleParams vp;
    vp.spacing = 8;
    vp.iterations = 3;
    vp.samples = 24;
    vp.seed = 5;
    if (mode == 1) vp.placement = VoronoiPlacement::Adaptive;
    if (const char* vi = std::getenv("VITER")) vp.iterations = std::atoi(vi);
    VoronoiStipple mdl(vp);
    const int m = mdl.lumaMarginFor(256);
    const int w = 64, h = 48;
    auto renderIt = [&](bool draft) {
        const int Pw = w + 2 * m, Ph = h + 2 * m;
        std::vector<float> luma(static_cast<size_t>(Pw) * Ph);
        std::vector<float> ctx(static_cast<size_t>(Pw) * Ph * 3);
        for (int y = 0; y < Ph; ++y)
            for (int x = 0; x < Pw; ++x) {
                int64_t gx = 40 - m + x, gy = 30 - m + y;
                float v = 0.5f + 0.45f * std::sin(gx * 0.05f) *
                                      std::cos(gy * 0.041f);
                luma[static_cast<size_t>(y) * Pw + x] = v;
                for (int c = 0; c < 3; ++c)
                    ctx[(static_cast<size_t>(y) * Pw + x) * 3 + c] = v;
            }
        RenderRegion r{40, 30, w, h, 4096, 4096};
        r.lumaMargin = m;
        r.lumaStride = Pw;
        r.colorCtx = ctx.data();
        r.draft = draft;
        std::vector<float> out(static_cast<size_t>(w) * h * 3);
        mdl.render(r, luma.data(), out.data());
        return out;
    };
    auto exact = renderIt(false);
    auto gpu = renderIt(true);
    double sumAbs = 0.0, sumE = 0.0, sumG = 0.0;
    for (size_t i = 0; i < exact.size(); ++i) {
        sumAbs += std::fabs(static_cast<double>(exact[i]) - gpu[i]);
        sumE += exact[i];
        sumG += gpu[i];
    }
    const double n = static_cast<double>(exact.size());
    std::printf("  gpu draft mode=%d absdiff=%.4f ink cpu=%.4f gpu=%.4f\n",
                mode, sumAbs / n, sumE / n, sumG / n);
    // Adaptive split thresholds cascade in fp32 (one flipped Monte-
    // Carlo sample shifts a cell's mass ~4%), so dots ARRANGE
    // differently — draft-grade by contract. Bound the arrangement
    // drift loosely and the deposited tone more tightly.
    CHECK(sumAbs / n < 0.15);
    CHECK(std::fabs(sumE - sumG) / n < 0.04); // tonal equivalence
    float mn = 0.0f;
    for (float v : gpu) mn = std::min(mn, v);
    CHECK(mn < -0.01f); // the GPU draft actually drew ink
    }
}

} // namespace

int main() {
    testRngDeterminism();
    testColorRoundTrip();
    testCurve();
    testBlendIdentity();
    testPresetParsing();
    testDeterminismAndTileInvariance();
    testRegionMatchesPipeline();
    testBasePointOps();
    testHighlightShadowRecovery();
    testLayerResponseControls();
    testPointillistStipple();
    testInkStipple();
    testInkPrimaries();
    testPointillistPrimaries();
    testBlurLayer();
    testBlurPrecision();
    testLevelsEdit();
    testBlendIfOrdering();
    testSeedExact();
    testParameterSpecTable();
    testNumericEdit();
    testNumericController();
    testNumericControlMigration();
    testCommitOnlyRebuild();
    testRawRedevelop();
    testSaltPepper();
    testBlendIf();
    testChainedRouting();
    testBwMixer();
    testHalationGlow();
    testRawReaderOnWorkerThread();
    testGrayAndAlphaChannels();
    testGrainPlateStats();
    testAdjustAndHighPass();
    testVoronoiGpuDraft();
    if (failures == 0) {
        std::printf("all tests passed\n");
        return 0;
    }
    std::printf("%d check(s) failed\n", failures);
    return 1;
}
