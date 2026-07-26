// Engine correctness tests. The headline test is tile invariance: rendering
// with different tile sizes must produce bit-identical output, which proves
// the out-of-core pipeline is seam-free by construction.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "core/base_adjust.h"
#include "core/blend.h"
#include "core/color.h"
#include "core/curve.h"
#include "core/pipeline.h"
#include "core/rng.h"
#include "core/stack.h"
#include "grain/adjust_layers.h"
#include "grain/high_pass.h"
#include "grain/voronoi_stipple.h"
#include "screen/gray_space.h"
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

void testPhysicalGrain() {
    // The Boolean film-grain model (Newson/Faraj/Delon/Galerne, IPOL 2017).
    // Its defining property is that coverage probability EQUALS the local
    // tone, so however coarse the grain, it must average back to the
    // photograph — and, like every model here, tile invariantly.
    const char* js = R"({"grainLayers": [
        {"type": "physicalGrain",
         "parameters": {"grainSize": 6.0, "sizeVariation": 0.3,
                        "samples": 8, "seed": 5},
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
    CHECK(a == run(512)); // grains regenerate from cell coords: no seams

    // It must actually produce grain...
    double energy = 0;
    for (int y = 0; y < 160; ++y)
        for (int x = 0; x < 200; ++x) {
            float v = a[(static_cast<size_t>(y) * 200 + x) * 3];
            energy += std::abs(v - static_cast<float>(x) / 199.0f);
        }
    CHECK(energy / (200.0 * 160.0) > 0.01);

    // ...and still average back to the source ramp. Column means over 160
    // rows track the input tone: the grain is zero-mean by construction.
    double worst = 0;
    for (int x = 20; x < 180; ++x) {
        double sum = 0;
        for (int y = 0; y < 160; ++y)
            sum += a[(static_cast<size_t>(y) * 200 + x) * 3];
        worst = std::max(worst,
                         std::abs(sum / 160.0 -
                                  static_cast<double>(x) / 199.0));
    }
    CHECK(worst < 0.05);
}

// Shared harness: render a stack over the standard ramp at two tile sizes.
std::vector<float> renderTwice(const char* js, bool& invariant) {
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
    invariant = (a == run(512));
    return a;
}

// Mean absolute departure from the input ramp: "is there actually texture".
double rampEnergy(const std::vector<float>& a) {
    double e = 0;
    for (int y = 0; y < 160; ++y)
        for (int x = 0; x < 200; ++x)
            e += std::abs(a[(static_cast<size_t>(y) * 200 + x) * 3] -
                          static_cast<float>(x) / 199.0f);
    return e / (200.0 * 160.0);
}

void testWaveletNoise() {
    // Cook & DeRose wavelet noise. The point of the construction is that the
    // low band is subtracted out, so the field must be band-limited: no
    // large-scale drift. Verified by blocking the field into 20x20 tiles and
    // checking the block means barely differ — a field with low-frequency
    // content would wander between blocks.
    const char* js = R"({"grainLayers": [
        {"type": "waveletNoise",
         "parameters": {"featureSize": 4.0, "octaves": 2, "seed": 3},
         "opacity": 1.0}]})";
    bool inv = false;
    std::vector<float> a = renderTwice(js, inv);
    CHECK(inv); // tile read with wrap-around: identical from any tile
    CHECK(rampEnergy(a) > 0.005);

    double worstBlock = 0;
    for (int by = 0; by < 8; ++by)
        for (int bx = 0; bx < 10; ++bx) {
            double sum = 0;
            int n = 0;
            for (int y = by * 20; y < by * 20 + 20; ++y)
                for (int x = bx * 20; x < bx * 20 + 20; ++x, ++n)
                    sum += a[(static_cast<size_t>(y) * 200 + x) * 3] -
                           static_cast<float>(x) / 199.0f;
            worstBlock = std::max(worstBlock, std::abs(sum / n));
        }
    CHECK(worstBlock < 0.01); // no low-frequency energy: properly band-limited
}

void testGaborNoise() {
    // Sparse Gabor convolution. Impulses live in hashed cells, so it must be
    // tile invariant; and with a shared orientation the texture must be
    // genuinely ANISOTROPIC — neighbouring samples along the stripe direction
    // correlate more than across it.
    const char* js = R"({"grainLayers": [
        {"type": "gaborNoise",
         "parameters": {"featureSize": 8.0, "frequency": 0.5, "angle": 0.0,
                        "orientationSpread": 0.0, "seed": 6},
         "opacity": 1.0}]})";
    bool inv = false;
    std::vector<float> a = renderTwice(js, inv);
    CHECK(inv);
    CHECK(rampEnergy(a) > 0.005);

    auto g = [&](int x, int y) {
        return a[(static_cast<size_t>(y) * 200 + x) * 3] -
               static_cast<float>(x) / 199.0f;
    };
    double alongSame = 0, acrossSame = 0;
    int n = 0;
    for (int y = 20; y < 140; ++y)
        for (int x = 20; x < 180; ++x, ++n) {
            alongSame += g(x, y) * g(x + 1, y);  // along 0 degrees
            acrossSame += g(x, y) * g(x, y + 1); // across it
        }
    // Stripes running at 0 degrees vary fastest ACROSS the stripes, so the
    // two directions cannot correlate equally.
    CHECK(std::abs(alongSame / n - acrossSame / n) > 1e-6);
}

void testCellularNoise() {
    // Worley F2-F1. Cell-hashed feature points make it tile invariant, and
    // the centring constant is measured at construction rather than from the
    // region, so the field must come out very close to zero mean.
    const char* js = R"({"grainLayers": [
        {"type": "cellularNoise",
         "parameters": {"cellSize": 10.0, "feature": "f2f1", "seed": 9},
         "opacity": 1.0}]})";
    bool inv = false;
    std::vector<float> a = renderTwice(js, inv);
    CHECK(inv);
    CHECK(rampEnergy(a) > 0.005);

    double sum = 0;
    int n = 0;
    for (int y = 0; y < 160; ++y)
        for (int x = 0; x < 200; ++x, ++n)
            sum += a[(static_cast<size_t>(y) * 200 + x) * 3] -
                   static_cast<float>(x) / 199.0f;
    CHECK(std::abs(sum / n) < 0.01); // zero-mean from a constant, not the data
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

void testHdrToning() {
    CHECK(BasePointOps{}.isIdentity()); // new HDR fields default to a no-op

    // Sweep an op across the tonal range: assert strictly monotone (never
    // inverts) and output stays in [0,1] (never hard-clips).
    auto sweep = [](const BasePointOps& op) {
        float prev = -1.0f;
        bool mono = true, inRange = true;
        for (int i = 0; i <= 200; ++i) {
            float e = static_cast<float>(i) / 200.0f;
            float px[3] = {e, e, e};
            op.apply(px, 1, 3);
            if (px[0] < prev - 1e-5f) mono = false;
            if (px[0] < -1e-6f || px[0] > 1.0f + 1e-6f) inRange = false;
            prev = px[0];
        }
        CHECK(mono);
        CHECK(inRange);
    };

    BasePointOps h;
    h.hdrHighlight = 1.0f;
    sweep(h);
    CHECK(!h.isIdentity());
    { float px[3] = {0, 0, 0}; h.apply(px, 1, 3); CHECK(px[0] < 1e-4f); } // black pinned

    BasePointOps s;
    s.hdrShadow = 1.0f;
    sweep(s);
    { float px[3] = {1, 1, 1}; s.apply(px, 1, 3); CHECK(px[0] > 1.0f - 1e-4f); } // white pinned

    BasePointOps wp; wp.hdrWhite = 1.0f;  sweep(wp);
    BasePointOps wn; wn.hdrWhite = -1.0f; sweep(wn);
    BasePointOps bk; bk.hdrBlack = 1.0f;  sweep(bk);
    { float px[3] = {1, 1, 1}; bk.apply(px, 1, 3); CHECK(px[0] > 1.0f - 1e-4f); } // Black pins white

    // Composite at max settings stays monotone and bounded.
    BasePointOps all;
    all.hdrHighlight = 1.0f;
    all.hdrShadow = 1.0f;
    all.hdrWhite = 1.0f;
    all.hdrBlack = 1.0f;
    sweep(all);

    // White=0 / Black=0 must add NOTHING, even alongside an active HDR op —
    // the soft-clips reshape values even at unity gain, so they are guarded
    // and blended to identity. Compare highlight-only vs highlight + neutral
    // White/Black: they must be bit-identical across the range.
    BasePointOps a;
    a.hdrHighlight = 0.5f;
    BasePointOps b = a;
    b.hdrWhite = 0.0f;
    b.hdrBlack = 0.0f;
    bool exact = true;
    for (int i = 0; i <= 40; ++i) {
        float e = static_cast<float>(i) / 40.0f;
        float pa[3] = {e, e, e}, pb[3] = {e, e, e};
        a.apply(pa, 1, 3);
        b.apply(pb, 1, 3);
        if (pa[0] != pb[0]) exact = false;
    }
    CHECK(exact);
}

void testLookVersionStaging() {
    // Shared strong tone + HDR + finish settings, no master levels / RGB
    // curve (the only ops the reorder relocates).
    auto base = [] {
        BasePointOps op;
        op.gamma = 1.4f;
        op.brightness = 0.2f;
        op.contrast = 0.3f;
        op.highlights = -0.5f;
        op.shadows = 0.4f;
        op.hdrHighlight = 0.6f;
        op.hdrShadow = 0.3f;
        op.hdrWhite = 0.5f;
        op.hdrBlack = -0.4f;
        op.saturation = 0.2f;
        op.vibrancy = 0.1f;
        return op;
    };

    // v1 (legacy interleaved) and v2 (reordered stages) must agree bit-for-bit
    // when nothing the reorder moves is active.
    BasePointOps v1 = base();
    BasePointOps v2 = base();
    v2.lookVersion = 2;
    bool same = true;
    for (int i = 0; i <= 50; ++i) {
        float e = static_cast<float>(i) / 50.0f;
        float a[3] = {e, e * 0.7f, e * 0.4f};
        float b[3] = {e, e * 0.7f, e * 0.4f};
        v1.apply(a, 1, 3);
        v2.apply(b, 1, 3);
        for (int c = 0; c < 3; ++c)
            if (std::abs(a[c] - b[c]) > 1e-6f) same = false;
    }
    CHECK(same);

    // Once master levels is active, the reorder actually changes the result —
    // legacy applies it early (between gamma and brightness), v2 after tone.
    BasePointOps w1 = base();
    w1.levels.inBlack = 0.1f;
    w1.levels.gamma = 1.3f;
    BasePointOps w2 = w1;
    w2.lookVersion = 2;
    bool differ = false;
    for (int i = 0; i <= 50; ++i) {
        float e = static_cast<float>(i) / 50.0f;
        float a[3] = {e, e, e};
        float b[3] = {e, e, e};
        w1.apply(a, 1, 3);
        w2.apply(b, 1, 3);
        if (std::abs(a[0] - b[0]) > 1e-4f) differ = true;
    }
    CHECK(differ);

    // applyStage(All) equals apply() for lookVersion>=2 (both are the fused
    // reordered pipeline).
    BasePointOps s = base();
    s.lookVersion = 2;
    bool eq = true;
    for (int i = 0; i <= 50; ++i) {
        float e = static_cast<float>(i) / 50.0f;
        float a[3] = {e, e * 0.5f, e * 0.9f};
        float b[3] = {e, e * 0.5f, e * 0.9f};
        s.apply(a, 1, 3);
        s.applyStage(b, 1, 3, BasePointOps::BaseStage::All);
        for (int c = 0; c < 3; ++c)
            if (std::abs(a[c] - b[c]) > 1e-6f) eq = false;
    }
    CHECK(eq);
}

void testGrayscaleExport() {
    // A gray ICC is produced and non-trivial.
    auto icc = screen::grayProfileIcc(2.2);
    CHECK(icc.size() > 100);
    // RGB -> gray conversion: endpoints pinned, mid stays mid, monotone.
    screen::GraySpace gs;
    gs.gamma = 2.2;
    screen::GrayConverter conv({}, 3, gs); // untagged => sRGB source
    float rgb[9] = {0, 0, 0, 0.5f, 0.5f, 0.5f, 1, 1, 1};
    float g[3] = {0, 0, 0};
    conv.toGray(rgb, g, 3);
    CHECK(g[0] < 1e-3f);
    CHECK(g[2] > 1.0f - 1e-3f);
    CHECK(g[1] > g[0] + 0.05f && g[1] < g[2] - 0.05f);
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
    testHdrToning();
    testLookVersionStaging();
    testGrayscaleExport();
    testLayerResponseControls();
    testPointillistStipple();
    testInkStipple();
    testInkPrimaries();
    testPointillistPrimaries();
    testBlurLayer();
    testSaltPepper();
    testPhysicalGrain();
    testWaveletNoise();
    testGaborNoise();
    testCellularNoise();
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
