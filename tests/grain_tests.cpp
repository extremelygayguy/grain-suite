// Engine correctness tests. The headline test is tile invariance: rendering
// with different tile sizes must produce bit-identical output, which proves
// the out-of-core pipeline is seam-free by construction.
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <array>
#include <atomic>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#include <lcms2.h>

#include "core/base_adjust.h"
#include "core/blend.h"
#include "core/color.h"
#include "core/curve.h"
#include "core/pipeline.h"
#include "core/raster_store.h"
#include "core/render_budget.h"
#include "core/render_plan.h"
#include "core/rng.h"
#include "core/stack.h"
#include "core/working_pixels.h"
#include "grain/adjust_layers.h"
#include "grain/clarity.h"
#include "grain/halation.h"
#include "grain/high_pass.h"
#include "grain/voronoi_global.h"
#include "grain/voronoi_solver.h"
#include "grain/voronoi_state_store.h"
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

// True iff calling fn() throws a std::exception (or subclass).
template <typename Fn>
bool throwsException(Fn&& fn) {
    try {
        fn();
    } catch (const std::exception&) {
        return true;
    }
    return false;
}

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

void testRasterStore() {
    // Basic shape/metadata invariants and rejection of bad construction args.
    CHECK(throwsException([] {
        RasterStore(0, 10, 3, SampleFormat::UNorm16,
                    std::make_unique<FakeMemoryBackend>());
    }));
    CHECK(throwsException([] {
        RasterStore(10, 10, 2, SampleFormat::UNorm16,
                    std::make_unique<FakeMemoryBackend>());
    }));
    CHECK(sampleBytes(SampleFormat::UNorm16) == 2);
    CHECK(sampleBytes(SampleFormat::Float32) == 4);

    // Checked arithmetic: a shape whose byte size overflows uint64_t must
    // throw at construction, before any allocation is attempted.
    CHECK(throwsException([] {
        RasterStore(3000000000ll, 3000000000ll, 4, SampleFormat::Float32,
                    std::make_unique<FakeMemoryBackend>());
    }));

    // Round-trip correctness across page boundaries, negative padding, and
    // the bottom/right edges, using a small store (pageRows=3 so a 10x8
    // store spans pages [0-2][3-5][6-7]).
    {
        const int64_t W = 10, H = 8;
        RasterStore store(W, H, 1, SampleFormat::UNorm16,
                          std::make_unique<FakeMemoryBackend>(), /*pageRows=*/3,
                          /*cacheBudgetBytes=*/1 << 20);
        CHECK(store.predictedScratchBytes() ==
              static_cast<uint64_t>(W) * H * 1 * 2);
        // Row y, column x carries value (y*100 + x) so a mismatched
        // row/column read is caught, not just a mismatched magnitude.
        for (int64_t y = 0; y < H; ++y) {
            std::vector<uint16_t> row(static_cast<size_t>(W));
            for (int64_t x = 0; x < W; ++x)
                row[static_cast<size_t>(x)] = static_cast<uint16_t>(y * 100 + x);
            store.writeRows(1, row.data());
        }
        // readRect before the store is fully written must be rejected, not
        // silently return partial/garbage data — checked separately below
        // with a second, freshly-constructed, partially-written store.

        // A rect overhanging every edge by 2: negative x/y, and x+w/y+h
        // beyond width/height.
        Rect64 rect{-2, -2, W + 4, H + 4};
        std::vector<uint16_t> out(static_cast<size_t>(rect.width * rect.height));
        store.readRect(rect, EdgePolicy::Clamp, out.data());
        auto at = [&](int64_t dx, int64_t dy) {
            return out[static_cast<size_t>(dy * rect.width + dx)];
        };
        // Interior (offset by 2,2) must match the source exactly.
        CHECK(at(2, 2) == 0);                  // (x=0,y=0)
        CHECK(at(2 + 5, 2 + 4) == 4 * 100 + 5); // (x=5,y=4)
        // Negative padding clamps to the top-left corner's value.
        CHECK(at(0, 0) == 0);
        CHECK(at(1, 2) == 0); // x=-1 clamps to x=0, y=0 unclamped
        // Bottom/right padding clamps to the last row/column's value.
        uint16_t lastPixel = static_cast<uint16_t>((H - 1) * 100 + (W - 1));
        CHECK(at(rect.width - 1, rect.height - 1) == lastPixel);
        CHECK(at(2 + W, 2 + H - 1) == static_cast<uint16_t>((H - 1) * 100 + (W - 1)));
    }

    // readRect before all rows are written must throw, not return whatever
    // happens to be in an unwritten page.
    {
        RasterStore partial(4, 4, 1, SampleFormat::UNorm16,
                            std::make_unique<FakeMemoryBackend>());
        std::vector<uint16_t> row(4, 0);
        partial.writeRows(2, row.data()); // only half the declared height
        uint16_t out[16];
        CHECK(throwsException([&] {
            partial.readRect(Rect64{0, 0, 4, 4}, EdgePolicy::Clamp, out);
        }));
    }

    // writeRows past the declared height must throw rather than silently
    // growing the store or corrupting the next row.
    {
        RasterStore store(4, 2, 1, SampleFormat::UNorm16,
                          std::make_unique<FakeMemoryBackend>());
        std::vector<uint16_t> row(4, 0);
        store.writeRows(2, row.data());
        CHECK(throwsException([&] { store.writeRows(1, row.data()); }));
    }

    // Offsets above 4 GiB: exercised directly at the backend level (the
    // same unsigned 64-bit offset arithmetic RasterStore uses internally
    // for pageIndex*pageRows*rowBytes and writeCursor*rowBytes), at an
    // offset a 32-bit or `long` computation would silently truncate.
    // Deliberately does *not* stream a multi-gigabyte logical dataset
    // through RasterStore's row-sequential writeRows: with a write-once,
    // fill-the-declared-height contract, reaching a >4 GiB row offset would
    // mean actually writing several GB of row data first (through either
    // backend, and through the test's own source buffer) regardless of how
    // "bounded" the store's resident cache is — impractical for a unit
    // test and not what this property is about. Both backends below stay
    // sparse: FakeMemoryBackend materializes only the chunk(s) touched, and
    // TempFileBackend's resize() leaves a sparse hole rather than writing
    // real bytes for the whole logical extent.
    {
        const uint64_t bigOffset = 5'000'000'000ull; // > 4 GiB (4,294,967,296)
        FakeMemoryBackend fake;
        fake.resize(bigOffset + 1024);
        const uint8_t pattern[8] = {1, 2, 3, 4, 5, 6, 7, 8};
        fake.writeAt(bigOffset, pattern, sizeof(pattern));
        uint8_t out[8] = {};
        fake.readAt(bigOffset, out, sizeof(out));
        CHECK(std::memcmp(pattern, out, sizeof(pattern)) == 0);
        // Touching one 8-byte region must not materialize anywhere close
        // to bigOffset/kChunkBytes chunks.
        CHECK(fake.residentChunkCount() <= 2);
    }
    {
        const uint64_t bigOffset = 5'000'000'000ull;
        TempFileBackend real;
        real.resize(bigOffset + 1024);
        const uint8_t pattern[8] = {8, 7, 6, 5, 4, 3, 2, 1};
        real.writeAt(bigOffset, pattern, sizeof(pattern));
        uint8_t out[8] = {};
        real.readAt(bigOffset, out, sizeof(out));
        CHECK(std::memcmp(pattern, out, sizeof(pattern)) == 0);
    }

    // Bounded LRU cache: touching more distinct pages than the budget holds
    // must never leave more than (budget + one page) resident.
    {
        const int64_t W = 16, H = 100;
        const int pageRows = 4;
        RasterStore store(W, H, 1, SampleFormat::UNorm16,
                          std::make_unique<FakeMemoryBackend>(), pageRows,
                          /*cacheBudgetBytes=*/0);
        std::vector<uint16_t> row(static_cast<size_t>(W), 0);
        for (int64_t y = 0; y < H; ++y) store.writeRows(1, row.data());
        uint64_t onePageBytes =
            static_cast<uint64_t>(pageRows) * W * 1 * sizeof(uint16_t);
        for (int64_t y = 0; y < H; y += pageRows) {
            uint16_t out[W];
            store.readRect(Rect64{0, y, W, 1}, EdgePolicy::Clamp, out);
            CHECK(store.residentCacheBytes() <= store.cacheBudgetBytes() + onePageBytes);
        }
    }

    // Temp-file backend: unique ownership, not a shared fixed filename, and
    // RAII cleanup on destruction.
    {
        std::string pathA, pathB;
        {
            TempFileBackend a, b;
            pathA = a.path();
            pathB = b.path();
            CHECK(pathA != pathB);
            a.resize(4);
            uint8_t v = 0x42;
            a.writeAt(0, &v, 1);
            uint8_t got = 0;
            a.readAt(0, &got, 1);
            CHECK(got == v);
        }
        CHECK(!std::filesystem::exists(pathA));
        CHECK(!std::filesystem::exists(pathB));
    }
}

// A real, valid RGB ICC profile (generated, not embedded test data) so
// ColorManager takes its ICC-active code path rather than the untagged/
// invalid-profile fallback.
std::vector<uint8_t> makeTestSrgbIccProfile() {
    cmsHPROFILE p = cmsCreate_sRGBProfile();
    cmsUInt32Number size = 0;
    cmsSaveProfileToMem(p, nullptr, &size);
    std::vector<uint8_t> bytes(size);
    cmsSaveProfileToMem(p, bytes.data(), &size);
    cmsCloseProfile(p);
    return bytes;
}

void testWorkingPixelsCheckpoint() {
    // legacyWorkingCheckpoint must match the exact formula previously
    // duplicated at the crop-render quantization site and in
    // MemStoreWriter/MemStoreReader: clamp[0,1], *65535, +0.5, floor,
    // decode back by the float reciprocal.
    auto oldFormula = [](float v) {
        return std::floor(std::clamp(v, 0.0f, 1.0f) * 65535.0f + 0.5f) *
               (1.0f / 65535.0f);
    };
    const float samples[] = {0.0f,  1.0f,       0.5f,  1.0f / 65535.0f,
                             1.0f - 1.0f / 65535.0f, -0.2f, 1.4f, 0.3333333f};
    for (float v : samples) {
        std::vector<float> single{v};
        legacyWorkingCheckpoint(std::span<float>(single));
        CHECK(single[0] == oldFormula(v));
    }
    // Alpha gets exactly the same treatment as colour -- no special case
    // for the last channel, and no ICC transform of any kind.
    std::vector<float> rgba = {0.1f, 0.9f, 0.42f, 0.77f};
    std::vector<float> rgbaExpected = rgba;
    for (float& v : rgbaExpected) v = oldFormula(v);
    legacyWorkingCheckpoint(std::span<float>(rgba));
    CHECK(rgba == rgbaExpected);

    // The byte-backed path (quantizeWorkingSample/dequantizeWorkingSample,
    // now what MemStoreWriter/MemStoreReader call directly) must be built
    // from the exact same rule as the float round trip above.
    CHECK(quantizeWorkingSample(0.0f) == 0);
    CHECK(quantizeWorkingSample(1.0f) == 65535);
    CHECK(dequantizeWorkingSample(quantizeWorkingSample(0.5f)) == oldFormula(0.5f));
    CHECK(dequantizeWorkingSample(quantizeWorkingSample(-0.2f)) == oldFormula(-0.2f));
    CHECK(dequantizeWorkingSample(quantizeWorkingSample(1.4f)) == oldFormula(1.4f));
}

void testWorkingPixelsIccBoundary() {
    // The identity ColorManager (empty ICC profile) is exactly what every
    // intermediate pass boundary uses (applyGrain's first?cm:identity /
    // last?cm:identity). "Zero transforms at an intermediate checkpoint"
    // means these two helpers must be a true no-op for it.
    {
        ColorManager identity({}, 3);
        CHECK(!identity.usingIcc());
        std::vector<float> px = {0.2f, 0.5f, 0.8f};
        std::vector<float> before = px;
        toWorkingEncoded(identity, px.data(), 1, 3);
        CHECK(px == before);
        fromWorkingEncoded(identity, px.data(), 1, 3);
        CHECK(px == before);
    }
    // A genuinely ICC-active ColorManager: toWorkingEncoded and
    // fromWorkingEncoded must each actually run their one designated
    // transform (forward/inverse of the same cm), not silently no-op.
    // Round-tripping through both in sequence only recovers the original
    // value if both conversions really ran using the same transform pair.
    {
        ColorManager cm(makeTestSrgbIccProfile(), 3);
        CHECK(cm.usingIcc());
        std::vector<float> original = {0.2f, 0.5f, 0.8f};
        std::vector<float> px = original;
        toWorkingEncoded(cm, px.data(), 1, 3);
        fromWorkingEncoded(cm, px.data(), 1, 3);
        for (int i = 0; i < 3; ++i)
            CHECK(std::abs(px[i] - original[i]) < 0.01f);
    }
}

void testRenderPlan() {
    // Layer JSON helper: filmGrain/stochastic/spectral are zero-margin,
    // luma-aware models -- the exact case the legacy processBand fed the
    // running composite regardless of the input flag.
    auto layer = [](const char* type, const char* input, bool enabled = true,
                    float opacity = 1.0f) {
        return std::string("{\"type\": \"") + type +
               "\", \"parameters\": {\"seed\": 1}, \"input\": \"" + input +
               "\", \"enabled\": " + (enabled ? "true" : "false") +
               ", \"opacity\": " + std::to_string(opacity) + "}";
    };
    auto stackOf = [](const std::vector<std::string>& ls) {
        std::string js = "{\"grainLayers\": [";
        for (size_t i = 0; i < ls.size(); ++i) js += (i ? "," : "") + ls[i];
        return loadStackFromJson(js + "]}");
    };

    // A(original), B(composite), C(original): C must tap the post-base
    // source, not B's output.
    {
        GrainStack st = stackOf({layer("filmGrain", "original"),
                                 layer("stochastic", "composite"),
                                 layer("spectral", "original")});
        RenderPlan plan = makeRenderPlan(st);
        CHECK(plan.stages.size() == 2);
        CHECK(plan.stages[0].layers.size() == 1);
        CHECK(plan.stages[1].layers.size() == 2);
        CHECK(!plan.stages[0].legacyCheckpointBefore);
        CHECK(plan.stages[1].legacyCheckpointBefore);
        // Blend destination of every stage is its immediate predecessor.
        CHECK(plan.stages[0].runningCompositeId == kPostBaseSourceId);
        CHECK(plan.stages[1].runningCompositeId == plan.stages[0].outputId);
        for (const RenderStage& s : plan.stages) CHECK(s.sourceId == kPostBaseSourceId);
        CHECK(plan.stages[0].layers[0].modelContextId == kPostBaseSourceId);
        CHECK(plan.stages[1].layers[0].layerIndex == 1);
        CHECK(plan.stages[1].layers[0].modelContextId == plan.stages[0].outputId);
        CHECK(plan.stages[1].layers[1].layerIndex == 2);
        CHECK(plan.stages[1].layers[1].modelContextId == kPostBaseSourceId);
        CHECK(plan.stages[1].layers[1].modelContextId !=
              plan.stages[0].outputId); // not B's output
    }

    // A disabled or opacity-0 composite layer must add no checkpoint.
    // (The legacy splitter still splits on opacity 0 -- deliberate change.)
    {
        GrainStack off = stackOf({layer("filmGrain", "original"),
                                  layer("stochastic", "composite", false),
                                  layer("spectral", "original")});
        CHECK(makeRenderPlan(off).stages.size() == 1);
        GrainStack zero = stackOf({layer("filmGrain", "original"),
                                   layer("stochastic", "composite", true, 0.0f),
                                   layer("spectral", "original")});
        RenderPlan zp = makeRenderPlan(zero);
        CHECK(zp.stages.size() == 1);
        CHECK(zp.stages[0].layers.size() == 2);
        CHECK(splitIntoPasses(zero).size() == 2);
    }

    // A leading composite layer has nothing below it: no empty first stage.
    {
        GrainStack st = stackOf({layer("filmGrain", "composite"),
                                 layer("stochastic", "composite")});
        RenderPlan plan = makeRenderPlan(st);
        CHECK(plan.stages.size() == 2);
        CHECK(plan.stages[0].layers[0].modelContextId == kPostBaseSourceId);
        CHECK(plan.stages[1].layers[0].modelContextId == plan.stages[0].outputId);
    }

    // Adjustments operate on the running composite and never start a
    // stage, even with fromComposite set (retained but non-operative).
    {
        GrainStack st = stackOf({layer("filmGrain", "original"),
                                 "{\"type\": \"blackWhite\", \"parameters\": {}}",
                                 layer("spectral", "original")});
        st.layers[1].fromComposite = true;
        RenderPlan plan = makeRenderPlan(st);
        CHECK(plan.stages.size() == 1);
        CHECK(plan.stages[0].layers.size() == 3);
        CHECK(plan.stages[0].layers[1].modelContextId ==
              plan.stages[0].runningCompositeId);
    }

    // No active layers: empty plan (output is the source unchanged).
    CHECK(makeRenderPlan(stackOf({layer("filmGrain", "original", false)}))
              .stages.empty());

    // The plan is ids and indices only: no seed/RNG state, so it is
    // deterministic and independent of any tile partition.
    static_assert(std::is_trivially_copyable_v<PlannedLayer>);
    static_assert(sizeof(PlannedLayer) == 2 * sizeof(int));
    {
        GrainStack st = stackOf({layer("filmGrain", "original"),
                                 layer("stochastic", "composite")});
        RenderPlan a = makeRenderPlan(st), b = makeRenderPlan(st);
        CHECK(a.stages.size() == b.stages.size());
        for (size_t i = 0; i < a.stages.size(); ++i) {
            CHECK(a.stages[i].outputId == b.stages[i].outputId);
            CHECK(a.stages[i].layers.size() == b.stages[i].layers.size());
        }
    }
}

// Zero-margin, luma-aware mock: adds a constant grain and records the
// luma sample it was handed at each region's top-left pixel, so tests can
// see exactly which image (original vs composite) a layer received.
class ProbeModel final : public GrainModel {
public:
    explicit ProbeModel(float delta) : delta_(delta) {}
    void render(const RenderRegion& r, const float* lumaEnc, float* out) const override {
        {
            std::lock_guard<std::mutex> lock(mu_);
            seen_[{r.x0, r.y0}] = lumaEnc[0];
        }
        for (int i = 0; i < r.width * r.height * 3; ++i) out[i] = delta_;
    }
    std::map<std::pair<int64_t, int64_t>, float> seen() const {
        std::lock_guard<std::mutex> lock(mu_);
        return seen_;
    }

private:
    float delta_;
    mutable std::mutex mu_;
    mutable std::map<std::pair<int64_t, int64_t>, float> seen_;
};

GrainLayer probeLayer(std::shared_ptr<ProbeModel> m, bool fromComposite) {
    GrainLayer l;
    l.type = "probe";
    l.model = std::move(m);
    l.opacity = 1.0f;
    l.blendMode = BlendMode::Add;
    l.fromComposite = fromComposite;
    return l;
}

std::vector<float> runStack(const GrainStack& stack, int tile) {
    MemReader reader(200, 160, 3);
    MemWriter writer;
    writer.rowVals = 200 * 3;
    ColorManager cm({}, 3);
    PipelineOptions opt;
    opt.tileSize = tile;
    opt.threads = 2;
    applyGrain(reader, writer, stack, cm, opt);
    return writer.data;
}

void testRenderPlanExecution() {
    // A(original, +0.1), B(composite, +0.2), C(original, +0.05).
    auto build = [](std::shared_ptr<ProbeModel>& a, std::shared_ptr<ProbeModel>& b,
                    std::shared_ptr<ProbeModel>& c) {
        a = std::make_shared<ProbeModel>(0.1f);
        b = std::make_shared<ProbeModel>(0.2f);
        c = std::make_shared<ProbeModel>(0.05f);
        GrainStack st;
        st.layers.push_back(probeLayer(a, false));
        st.layers.push_back(probeLayer(b, true));
        st.layers.push_back(probeLayer(c, false));
        return st;
    };

    std::vector<float> out64, out127, out512;
    std::shared_ptr<ProbeModel> a, b, c;
    {
        GrainStack st = build(a, b, c);
        out64 = runStack(st, 64);
    }
    // Context identity: C (zero-margin, original) sees the post-base
    // source, not B's output; B sees the checkpointed composite after A.
    CHECK(!c->seen().empty());
    for (const auto& [pos, luma] : c->seen()) {
        float src = static_cast<float>(pos.first) / 199.0f;
        CHECK(std::abs(luma - src) < 1e-4f);
    }
    for (const auto& [pos, luma] : a->seen()) {
        float src = static_cast<float>(pos.first) / 199.0f;
        CHECK(std::abs(luma - src) < 1e-4f);
    }
    for (const auto& [pos, luma] : b->seen()) {
        float src = static_cast<float>(pos.first) / 199.0f;
        float expected = std::min(1.0f, src + 0.1f);
        CHECK(std::abs(luma - expected) < 2e-5f);
    }

    // Tile/band invariance of final samples.
    {
        GrainStack st = build(a, b, c);
        out127 = runStack(st, 127);
    }
    {
        GrainStack st = build(a, b, c);
        out512 = runStack(st, 512);
    }
    CHECK(out64 == out127);
    CHECK(out64 == out512);

    // Stage order and rounding location: the checkpoint sits between A and
    // B only. Final = clamp(q(clamp(s + 0.1)) + 0.2) + 0.05 (C blends onto
    // B's output), with q the UNORM16 round trip.
    {
        double maxQuantErr = 0, maxNoQuantErr = 0;
        for (int x = 0; x < 200; ++x) {
            float s = static_cast<float>(x) / 199.0f;
            float st0 = std::min(1.0f, s + 0.1f);
            std::vector<float> one{st0};
            legacyWorkingCheckpoint(std::span<float>(one));
            float withQ = std::min(1.0f, std::min(1.0f, one[0] + 0.2f) + 0.05f);
            float noQ = std::min(1.0f, std::min(1.0f, st0 + 0.2f) + 0.05f);
            float got = out64[static_cast<size_t>(x) * 3];
            maxQuantErr = std::max<double>(maxQuantErr, std::abs(got - withQ));
            maxNoQuantErr = std::max<double>(maxNoQuantErr, std::abs(got - noQ));
        }
        CHECK(maxQuantErr < 1e-6);
        CHECK(maxNoQuantErr > 1e-6);
    }

}

// Declares a context margin and records what it is actually handed.
class MarginProbe final : public GrainModel {
public:
    explicit MarginProbe(int margin) : margin_(margin) {}
    int lumaMarginFor(int64_t) const override { return margin_; }
    void render(const RenderRegion& r, const float*, float* out) const override {
        seenMargin_.store(r.lumaMargin);
        for (int i = 0; i < r.width * r.height * 3; ++i) out[i] = 0.0f;
    }
    int seenMargin() const { return seenMargin_.load(); }

private:
    int margin_;
    mutable std::atomic<int> seenMargin_{-1};
};

class CountingWriter final : public ImageWriter {
public:
    void writeRows(int, const float*) override { ++calls; }
    void finish() override {}
    int calls = 0;
};

GrainStack marginStack(std::shared_ptr<MarginProbe> m) {
    GrainStack st;
    GrainLayer l;
    l.type = "marginProbe";
    l.model = std::move(m);
    st.layers.push_back(std::move(l));
    return st;
}

void testHaloBudget() {
    // No generic clamp: a 612 px request is supplied as 612, not 512.
    {
        auto probe = std::make_shared<MarginProbe>(612);
        GrainStack st = marginStack(probe);
        CHECK(stackLumaMargin(st, 200) == 612);
        runStack(st, 64);
        CHECK(probe->seenMargin() == 612);
    }
    // Default Voronoi (adaptive, spacing 16, 8 iterations) asks for more
    // than 512 px and is no longer silently clipped to it.
    {
        GrainStack vs = loadStackFromJson(
            R"({"grainLayers": [{"type": "voronoiStipple", "parameters": {}}]})");
        CHECK(stackLumaMargin(vs, 200) > 512);
    }
    // A 4000 px request under a deliberately tiny budget is refused before
    // any destination row is written, with the requested bytes in the error.
    {
        GrainStack st = marginStack(std::make_shared<MarginProbe>(4000));
        MemReader reader(200, 160, 3);
        CountingWriter writer;
        ColorManager cm({}, 3);
        PipelineOptions opt;
        opt.memoryBudgetBytes = 64ull << 20;
        std::string msg;
        try {
            applyGrain(reader, writer, st, cm, opt);
        } catch (const std::exception& e) {
            msg = e.what();
        }
        CHECK(!msg.empty());
        CHECK(writer.calls == 0);
        const std::string key = "needs at least ";
        size_t at = msg.find(key);
        CHECK(at != std::string::npos);
        if (at != std::string::npos)
            CHECK(std::stoull(msg.substr(at + key.size())) > opt.memoryBudgetBytes);
        CHECK(msg.find("marginProbe") != std::string::npos);
    }
    // A negative declared margin is rejected, naming the layer.
    {
        GrainStack st = marginStack(std::make_shared<MarginProbe>(-3));
        std::string msg;
        try {
            preflightRenderPlan(makeRenderPlan(st), st, 200, 160, 3);
        } catch (const std::exception& e) {
            msg = e.what();
        }
        CHECK(msg.find("marginProbe") != std::string::npos);
    }
    // Arithmetic only (no allocation): 40000 x 40000 x 4 channels x 2 bytes.
    CHECK(budgetMul(budgetMul(budgetMul(40000ull, 40000ull), 4ull), 2ull) ==
          12800000000ull);
    CHECK(scratchStoreBytes(40000, 40000, 3) == 19200000000ull);
    CHECK(throwsException([] {
        budgetMul(std::numeric_limits<uint64_t>::max(), 2ull);
    }));
    // The long edge alone never causes a refusal: memory is band-bounded.
    {
        GrainStack st = marginStack(std::make_shared<MarginProbe>(0));
        RenderPlan plan = makeRenderPlan(st);
        CHECK(!throwsException([&] { preflightRenderPlan(plan, st, 40000, 300, 3); }));
        CHECK(!throwsException([&] { preflightRenderPlan(plan, st, 300, 40000, 3); }));
        RenderPreflight big = preflightRenderPlan(plan, st, 40000, 40000, 3);
        CHECK(big.scratchBytes == 19200000000ull); // source store only
        PipelineOptions capped;
        capped.scratchBudgetBytes = 1ull << 30;
        CHECK(throwsException([&] {
            preflightRenderPlan(plan, st, 40000, 40000, 3, capped);
        }));
    }
}

// Renders an 8x8 core region of `model` with `margin` px of context taken
// from one fixed global source function, so two different margins see
// identical pixels wherever they overlap. Returns the region's grain.
std::vector<float> renderWithMargin(const GrainModel& model, int64_t imageWidth,
                                    int margin) {
    const int w = 8, h = 8;
    const int64_t x0 = 1000, y0 = 1000;
    auto src = [](int64_t x, int64_t y, int c) {
        return 0.5f + 0.45f * std::sin(0.37f * static_cast<float>(x) +
                                       0.11f * static_cast<float>(y) +
                                       0.9f * static_cast<float>(c));
    };
    const int pw = w + 2 * margin, ph = h + 2 * margin;
    std::vector<float> luma(static_cast<size_t>(pw) * ph), color(luma.size() * 3);
    for (int y = 0; y < ph; ++y)
        for (int x = 0; x < pw; ++x) {
            const int64_t gx = x0 - margin + x, gy = y0 - margin + y;
            const size_t i = static_cast<size_t>(y) * pw + x;
            for (int c = 0; c < 3; ++c) color[i * 3 + c] = src(gx, gy, c);
            luma[i] = 0.2126f * color[i * 3] + 0.7152f * color[i * 3 + 1] +
                      0.0722f * color[i * 3 + 2];
        }
    RenderRegion r{x0, y0, w, h, imageWidth, 4000};
    r.lumaMargin = margin;
    r.lumaStride = pw;
    if (model.wantsColorContext()) r.colorCtx = color.data();
    std::vector<float> out(static_cast<size_t>(w) * h * 3, -7.0f);
    model.render(r, luma.data(), out.data());
    return out;
}

void testKernelSupportIndependence() {
    // Each neighbourhood model must produce identical core pixels whether it
    // is handed exactly its declared halo or 100 extra px of the same
    // source: surplus context may never widen the kernel. Radii are chosen
    // so the model's own cap (384 / 256 taps) is the binding limit, which is
    // where a neighbouring layer's larger shared margin used to leak in.
    struct Case {
        const char* name;
        std::shared_ptr<GrainModel> model;
        int64_t imageWidth;
    };
    HalationParams hp;
    hp.radiusPx = 300.0f; // 3 sigma = 450 > 384 cap
    ClarityParams cp;
    cp.amount = 1.0f;
    cp.radiusUm = 3000.0f; // 3000 px at width 36000 -> far over the cap
    HighPassParams hpp;
    hpp.radius = 250.0f; // 3 sigma = 375 > 256 cap
    std::vector<Case> cases = {
        {"halation", std::make_shared<Halation>(hp), 4000},
        {"clarity", std::make_shared<Clarity>(cp), 36000},
        {"highPass", std::make_shared<HighPassLayer>(hpp), 4000},
    };
    for (const Case& c : cases) {
        const int exact = c.model->lumaMarginFor(c.imageWidth);
        CHECK(exact > 0);
        std::vector<float> a = renderWithMargin(*c.model, c.imageWidth, exact);
        std::vector<float> b = renderWithMargin(*c.model, c.imageWidth, exact + 100);
        CHECK(a.size() == b.size());
        CHECK(std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0);
        bool nonZero = false;
        for (float v : a) nonZero = nonZero || v != 0.0f;
        CHECK(nonZero); // the fixture actually exercises the kernel
        // Supplying less than the kernel needs is rejected, not shrunk.
        CHECK(throwsException([&] { renderWithMargin(*c.model, c.imageWidth, 1); }));
    }
}

// ---- Voronoi cell-state solver extraction ---------------------------------

// Rasterizes a RegionSolution with the legacy render()'s coverage math
// (Fixed ink) so solver output can be compared with the untouched legacy
// renderer pixel for pixel. Brute force over sites: max coverage over all
// sites equals max over the legacy's candidate ring (others cover nothing).
std::vector<float> rasterizeSolution(const voronoi::RegionSolution& sol,
                                     const voronoi::SolverParams& sp,
                                     const VoronoiStippleParams& vp,
                                     const voronoi::RegionGeometry& g,
                                     const float* ctx) {
    std::vector<float> out(static_cast<size_t>(g.w) * g.h * 3);
    const int stride = g.stride;
    for (int y = 0; y < g.h; ++y)
        for (int x = 0; x < g.w; ++x) {
            const double gx = static_cast<double>(g.x0 + x) + 0.5;
            const double gy = static_cast<double>(g.y0 + y) + 0.5;
            float cov = 0.0f;
            for (size_t i = 0; i < sol.act.size(); ++i) {
                if (!sol.act[i] || sol.radius[i] <= 0.0f) continue;
                const double dx = sol.posX[i] - gx, dy = sol.posY[i] - gy;
                const double d2 = dx * dx + dy * dy;
                const double rr = sol.radius[i] + 0.5;
                if (d2 >= rr * rr) continue;
                const float c = static_cast<float>(
                    std::clamp(rr - std::sqrt(d2), 0.0, 1.0));
                if (c > cov) cov = c;
            }
            const float* img = ctx + ((static_cast<size_t>(y) + g.margin) * stride +
                                      (static_cast<size_t>(x) + g.margin)) * 3;
            const size_t o = (static_cast<size_t>(y) * g.w + x) * 3;
            for (int c = 0; c < 3; ++c) {
                const float paper = vp.overpaint ? img[c] : vp.paper[c];
                const float canvas = paper + (vp.ink[c] - paper) * cov;
                out[o + c] = canvas - img[c];
            }
        }
    (void)sp;
    return out;
}

// Tiny hand-built generation for mock-accessor cases.
class MockField final : public voronoi::SiteAccessor {
public:
    std::map<std::pair<int64_t, int64_t>, voronoi::CellState> cells; // (y, x)
    bool hasCell(voronoi::CellId c) const override {
        return cells.count({c.y, c.x}) > 0;
    }
    voronoi::SiteState site(voronoi::CellId c, int slot) const override {
        return cells.at({c.y, c.x}).slot[slot];
    }
    bool activeBounds(voronoi::CellId c, double* mnx, double* mny, double* mxx,
                      double* mxy) const override {
        const auto& cs = cells.at({c.y, c.x});
        bool any = false;
        for (const auto& st : cs.slot) {
            if (!st.active) continue;
            if (!any) {
                *mnx = *mxx = st.x;
                *mny = *mxy = st.y;
                any = true;
            } else {
                *mnx = std::min(*mnx, st.x);
                *mxx = std::max(*mxx, st.x);
                *mny = std::min(*mny, st.y);
                *mxy = std::max(*mxy, st.y);
            }
        }
        return any;
    }
};

class ConstDensity final : public voronoi::DensityAccessor {
public:
    double density(double, double) const override { return 0.7; }
    bool cellExtrema(voronoi::CellId, float* mn, float* mx) const override {
        *mn = 0.0f;
        *mx = 1.0f;
        return true;
    }
};

voronoi::SolverParams mockAdaptiveParams(int slots) {
    voronoi::SolverParams sp;
    sp.seed = 5;
    sp.spacing = 16.0;
    sp.slots = slots;
    sp.adaptive = true;
    sp.iterations = 1;
    sp.samples = 32;
    sp.minRadius = 0.5f;
    sp.maxRadius = 4.0f;
    return sp;
}

void testVoronoiSolverExtraction() {
    // Parity: the extracted solver (in-memory region adapter) must reproduce
    // the untouched legacy render() bit for bit, across placement modes and
    // iteration counts including the smallest case (0: jittered grid, the
    // final mass pass still uses stream 1) and multi-iteration cases.
    struct Case {
        const char* name;
        VoronoiPlacement placement;
        int iterations;
        bool invert;
        float gamma;
    };
    const Case cases[] = {
        {"relax it0", VoronoiPlacement::Relax, 0, false, 1.0f},
        {"relax it1", VoronoiPlacement::Relax, 1, false, 1.0f},
        {"relax it3", VoronoiPlacement::Relax, 3, false, 1.0f},
        {"relax it2 invert gamma", VoronoiPlacement::Relax, 2, true, 1.7f},
        {"adaptive it0", VoronoiPlacement::Adaptive, 0, false, 1.0f},
        {"adaptive it1", VoronoiPlacement::Adaptive, 1, false, 1.0f},
        {"adaptive it3", VoronoiPlacement::Adaptive, 3, false, 1.0f},
    };
    // Dark blob on the left, pure paper (luma exactly 1) on the right so the
    // blank-cell skip is exercised.
    auto lumaFn = [](int64_t x, int64_t y) -> float {
        if (x >= 232) return 1.0f;
        const float dx = static_cast<float>(x - 210), dy = static_cast<float>(y - 165);
        return 0.15f + 0.85f * (1.0f - std::exp(-(dx * dx + dy * dy) / 1800.0f));
    };
    for (const Case& cs : cases) {
        VoronoiStippleParams vp;
        vp.spacing = 8.0f;
        vp.samples = 16;
        vp.seed = 91;
        vp.placement = cs.placement;
        vp.iterations = cs.iterations;
        vp.invertTone = cs.invert;
        vp.gamma = cs.gamma;
        VoronoiStipple model(vp);
        const int64_t imageWidth = 512;
        const int m = model.lumaMarginFor(imageWidth);
        const int w = 40, h = 36;
        const int64_t x0 = 200, y0 = 150;
        const int pw = w + 2 * m, ph = h + 2 * m;
        std::vector<float> luma(static_cast<size_t>(pw) * ph), ctx(luma.size() * 3);
        for (int y = 0; y < ph; ++y)
            for (int x = 0; x < pw; ++x) {
                const float v = lumaFn(x0 - m + x, y0 - m + y);
                const size_t i = static_cast<size_t>(y) * pw + x;
                luma[i] = v;
                for (int c = 0; c < 3; ++c) ctx[i * 3 + c] = v;
            }
        RenderRegion r{x0, y0, w, h, imageWidth, 4000};
        r.lumaMargin = m;
        r.lumaStride = pw;
        r.colorCtx = ctx.data();
        std::vector<float> legacy(static_cast<size_t>(w) * h * 3);
        model.render(r, luma.data(), legacy.data());

        const voronoi::SolverParams sp = model.solverParams();
        CHECK(sp.iterations == cs.iterations);
        voronoi::RegionGeometry g{x0, y0, w, h, m, pw, luma.data()};
        const voronoi::RegionSolution sol = voronoi::solveRegionLocal(sp, g);
        const std::vector<float> viaSolver =
            rasterizeSolution(sol, sp, vp, g, ctx.data());
        const bool same = std::memcmp(legacy.data(), viaSolver.data(),
                                      legacy.size() * sizeof(float)) == 0;
        if (!same) std::printf("  voronoi parity mismatch: %s\n", cs.name);
        CHECK(same);
        bool inked = false;
        for (float v : legacy) inked = inked || v != 0.0f;
        CHECK(inked); // the fixture actually places dots

        // Deterministic repeatability: identical state and radii.
        const voronoi::RegionSolution again = voronoi::solveRegionLocal(sp, g);
        CHECK(again.act == sol.act);
        for (size_t i = 0; i < sol.act.size(); ++i) {
            if (!sol.act[i]) continue;
            CHECK(again.posX[i] == sol.posX[i]);
            CHECK(again.posY[i] == sol.posY[i]);
            CHECK(again.radius[i] == sol.radius[i]);
        }
        // Adaptive multi-iteration runs really exercise split and removal.
        if (cs.placement == VoronoiPlacement::Adaptive && cs.iterations == 3) {
            size_t active = 0;
            for (uint8_t a : sol.act) active += a;
            const size_t nCells = static_cast<size_t>(sol.cw) * sol.ch;
            CHECK(active != nCells); // splits and/or removals happened
            size_t emptyCells = 0, multiCells = 0;
            for (size_t c = 0; c < nCells; ++c) {
                int n = 0;
                for (int sl = 0; sl < sol.slots; ++sl) n += sol.act[c * sol.slots + sl];
                emptyCells += n == 0;
                multiCells += n > 1;
            }
            CHECK(emptyCells > 0);
            CHECK(multiCells > 0);
        }
    }

    // Pinned constants: hashed sample IDs and the final-mass stream.
    CHECK(voronoi::sampleStreamId(1, 0, 0) == 4096);
    CHECK(voronoi::sampleStreamId(2, 3, 5) == 11269);
    CHECK(voronoi::finalMassStream(0) == 1); // even with zero iterations
    CHECK(voronoi::finalMassStream(7) == 8);
    {
        voronoi::SolverParams sp;
        sp.jitter = 0.0f;
        sp.spacing = 16.0;
        voronoi::SiteState st = voronoi::initialSite({3, -2}, sp);
        CHECK(st.active && st.x == 3.5 * 16.0 && st.y == -1.5 * 16.0);
    }

    // Global site order is lexicographic (homeY, homeX, slot).
    CHECK(voronoi::cellLess({1, 0}, {0, 1}));
    CHECK(!voronoi::cellLess({0, 1}, {1, 0}));
    CHECK(voronoi::cellLess({0, 0}, {1, 0}));

    ConstDensity dens;
    // Tie order across cells: two sites at the same position are equidistant
    // from every sample, so the lower (homeY, homeX) key takes every hit and
    // the other is starved (removed in adaptive mode).
    {
        MockField f;
        f.cells[{1, 0}].slot[0] = {16.0, 16.0, true}; // cell x=0, y=1
        f.cells[{0, 1}].slot[0] = {16.0, 16.0, true}; // cell x=1, y=0
        const voronoi::SolverParams sp = mockAdaptiveParams(1);
        const voronoi::CellState a = voronoi::solveCell(1, {0, 1}, f, dens, sp);
        const voronoi::CellState b = voronoi::solveCell(1, {1, 0}, f, dens, sp);
        CHECK(!a.slot[0].active); // (y=1, x=0) loses to (y=0, x=1)
        CHECK(b.slot[0].active);
    }
    {
        MockField f;
        f.cells[{0, 0}].slot[0] = {16.0, 16.0, true}; // cell x=0, y=0
        f.cells[{0, 1}].slot[0] = {16.0, 16.0, true}; // cell x=1, y=0
        const voronoi::SolverParams sp = mockAdaptiveParams(1);
        CHECK(voronoi::solveCell(1, {0, 0}, f, dens, sp).slot[0].active);
        CHECK(!voronoi::solveCell(1, {1, 0}, f, dens, sp).slot[0].active);
    }
    // Tie order across slots of one cell: slot 0 wins, slot 1 is starved.
    {
        MockField f;
        f.cells[{0, 0}].slot[0] = {8.0, 8.0, true};
        f.cells[{0, 0}].slot[1] = {8.0, 8.0, true};
        const voronoi::SolverParams sp = mockAdaptiveParams(2);
        const voronoi::CellState c = voronoi::solveCell(1, {0, 0}, f, dens, sp);
        CHECK(c.slot[0].active);
        CHECK(!c.slot[1].active);
    }
    // Split free-slot order: the lowest slot free in BOTH generations.
    {
        // Parent in slot 0; slot 1 is active in the previous generation but
        // starved this pass (tie loser), so it is free in the next state
        // only. The child must skip it and take slot 2.
        MockField f;
        f.cells[{0, 0}].slot[0] = {8.0, 8.0, true};
        f.cells[{0, 0}].slot[1] = {8.0, 8.0, true};
        const voronoi::SolverParams sp = mockAdaptiveParams(4);
        const voronoi::CellState c = voronoi::solveCell(1, {0, 0}, f, dens, sp);
        CHECK(c.slot[0].active);
        CHECK(!c.slot[1].active);
        CHECK(c.slot[2].active);
        CHECK(!c.slot[3].active);
    }
    {
        // Two live parents (slots 0 and 2) both split: slot 0's child takes
        // the lowest free slot (1); slot 2's child then skips 1 (claimed in
        // the next state) and takes 3.
        MockField f;
        f.cells[{0, 0}].slot[0] = {6.0, 8.0, true};
        f.cells[{0, 0}].slot[2] = {10.0, 8.0, true};
        const voronoi::SolverParams sp = mockAdaptiveParams(4);
        const voronoi::CellState c = voronoi::solveCell(1, {0, 0}, f, dens, sp);
        for (int sl = 0; sl < 4; ++sl) CHECK(c.slot[sl].active);
    }
}

// Recording density: constant value, explicit extrema, logs every sample.
class RecordingDensity final : public voronoi::DensityAccessor {
public:
    double value = 0.5;
    bool blank = false; // extrema pinned at paper (luma 1)
    mutable std::vector<std::pair<double, double>> calls;
    double density(double gx, double gy) const override {
        calls.push_back({gx, gy});
        return value;
    }
    bool cellExtrema(voronoi::CellId, float* mn, float* mx) const override {
        *mn = blank ? 1.0f : 0.0f;
        *mx = blank ? 0.0f : 1.0f;
        return true;
    }
};

std::string activeMask(const voronoi::CellState& c) {
    std::string m;
    for (const auto& st : c.slot) m += st.active ? '1' : '0';
    return m;
}

// Test-hardening for the extracted solver: cases the extraction test does
// not already pin (hysteresis band, sample coordinates, blank shortcut,
// removal vs retention, split slot layouts).
void testVoronoiSolverHardening() {
    const double kTwoPi = 2.0 * 3.14159265358979323846;
    // Sample coordinates of a lone site at (8,8): the final-mass stream is
    // iterations + 1 (also for 0 iterations); the pass stream is the
    // 1-based iteration. Expected values are recomputed from the literal
    // hash expression (stream * 4 + slot) * 1024 + k.
    auto expectSample = [&](uint64_t seed, double spacing, uint64_t stream,
                            int slot, int k) {
        const uint64_t h =
            hashCoords(seed, 0, 0, (stream * 4 + uint64_t(slot)) * 1024 + uint64_t(k));
        const double rad = 1.6 * spacing * std::sqrt(u01(h));
        const double ang = kTwoPi * u01(splitmix64(h));
        return std::pair<double, double>{8.0 + rad * std::cos(ang),
                                         8.0 + rad * std::sin(ang)};
    };
    for (int iterations : {0, 3}) {
        for (int slot : {0, 2}) {
            voronoi::SolverParams sp = mockAdaptiveParams(4);
            sp.iterations = iterations;
            sp.samples = 8;
            MockField f;
            f.cells[{0, 0}].slot[slot] = {8.0, 8.0, true};
            RecordingDensity d;
            (void)voronoi::finalMassForCell({0, 0}, f, d, sp);
            CHECK(d.calls.size() == 8); // a lone site wins every sample
            for (int k = 0; k < 8 && k < int(d.calls.size()); ++k) {
                const auto e = expectSample(sp.seed, sp.spacing,
                                            uint64_t(iterations) + 1, slot, k);
                CHECK(d.calls[size_t(k)].first == e.first);
                CHECK(d.calls[size_t(k)].second == e.second);
            }
        }
    }
    {
        voronoi::SolverParams sp = mockAdaptiveParams(4);
        sp.samples = 8;
        MockField f;
        f.cells[{0, 0}].slot[0] = {8.0, 8.0, true};
        RecordingDensity d;
        (void)voronoi::solveCell(2, {0, 0}, f, d, sp); // stream 2, not 1 or 3
        CHECK(d.calls.size() == 8);
        for (int k = 0; k < 8 && k < int(d.calls.size()); ++k) {
            const auto e = expectSample(sp.seed, sp.spacing, 2, 0, k);
            CHECK(d.calls[size_t(k)].first == e.first);
            CHECK(d.calls[size_t(k)].second == e.second);
        }
    }

    // Blank shortcut: a site whose whole neighbourhood is pure paper takes
    // no samples at all (density is never called).
    {
        MockField f;
        f.cells[{0, 0}].slot[0] = {8.0, 8.0, true};
        RecordingDensity d;
        d.blank = true;
        voronoi::SolverParams relax = mockAdaptiveParams(1);
        relax.adaptive = false;
        const voronoi::CellState c = voronoi::solveCell(1, {0, 0}, f, d, relax);
        CHECK(d.calls.empty());
        CHECK(c.slot[0].active && c.slot[0].x == 8.0 && c.slot[0].y == 8.0);
        (void)voronoi::finalMassForCell({0, 0}, f, d, relax);
        CHECK(d.calls.empty());
        RecordingDensity ink; // same fixture with ink does sample
        (void)voronoi::solveCell(1, {0, 0}, f, ink, relax);
        CHECK(!ink.calls.empty());
    }

    // Starvation: zero density removes an adaptive site; relax keeps it.
    {
        MockField f;
        f.cells[{0, 0}].slot[0] = {8.0, 8.0, true};
        RecordingDensity none;
        none.value = 0.0;
        CHECK(activeMask(voronoi::solveCell(1, {0, 0}, f, none,
                                            mockAdaptiveParams(4))) == "0000");
        voronoi::SolverParams relax = mockAdaptiveParams(1);
        relax.adaptive = false;
        CHECK(activeMask(voronoi::solveCell(1, {0, 0}, f, none, relax)) == "1000");
    }

    // Hysteresis band widens with the iteration: mass/capacity = 1.4 splits
    // at iteration 1 (band 0.3) but not at iteration 5 (band 0.54). A lone
    // site takes every sample, so mass = v * discArea and (dot clamped at
    // maxRadius 4) capacity = pi * 16.
    {
        MockField f;
        f.cells[{0, 0}].slot[0] = {8.0, 8.0, true};
        RecordingDensity mid;
        mid.value = 1.4 / 40.96;
        const voronoi::SolverParams sp = mockAdaptiveParams(4);
        CHECK(activeMask(voronoi::solveCell(1, {0, 0}, f, mid, sp)) == "1100");
        CHECK(activeMask(voronoi::solveCell(5, {0, 0}, f, mid, sp)) == "1000");
    }

    // Split slot layouts.
    {
        RecordingDensity dense;
        dense.value = 1.0;
        const voronoi::SolverParams sp = mockAdaptiveParams(4);
        MockField lone; // lone-site split into the lowest free slot
        lone.cells[{0, 0}].slot[0] = {8.0, 8.0, true};
        CHECK(activeMask(voronoi::solveCell(1, {0, 0}, lone, dense, sp)) == "1100");
        MockField two; // only slot 2 active: child takes slot 0, not 1 or 3
        two.cells[{0, 0}].slot[2] = {8.0, 8.0, true};
        CHECK(activeMask(voronoi::solveCell(1, {0, 0}, two, dense, sp)) == "1010");
        MockField three; // slots 0-2 active: slot 0's child takes 3, the
                         // rest have no free slot and just move
        three.cells[{0, 0}].slot[0] = {4.0, 4.0, true};
        three.cells[{0, 0}].slot[1] = {12.0, 4.0, true};
        three.cells[{0, 0}].slot[2] = {8.0, 12.0, true};
        CHECK(activeMask(voronoi::solveCell(1, {0, 0}, three, dense, sp)) == "1111");
    }
}

// ---- Voronoi paged state store ---------------------------------------------

bool sameBits(double a, double b) {
    return std::memcmp(&a, &b, sizeof(double)) == 0;
}

// Deterministic pseudo-random cell state covering the awkward doubles:
// arbitrary bit patterns (NaN payloads, denormals, infinities) and -0.0.
voronoi::CellState refCellState(voronoi::CellId c, uint64_t gen) {
    voronoi::CellState cs;
    for (int sl = 0; sl < voronoi::kMaxSlots; ++sl) {
        const uint64_t h = hashCoords(0xC0FFEEull + gen, c.x, c.y, 10 + sl);
        cs.slot[sl].active = (h & 1) != 0;
        uint64_t bx = hashCoords(0xABCDull + gen, c.x, c.y, 100 + sl);
        uint64_t by = hashCoords(0xDCBAull + gen, c.x, c.y, 200 + sl);
        cs.slot[sl].x = std::bit_cast<double>(bx);
        cs.slot[sl].y = std::bit_cast<double>(by);
        if ((h >> 8) % 7 == 0) cs.slot[sl].x = -0.0;
        if ((h >> 8) % 11 == 0) cs.slot[sl].y = 4.9e-324; // denormal
        if ((h >> 8) % 13 == 0) cs.slot[sl].x = std::numeric_limits<double>::infinity();
    }
    return cs;
}

bool sameCell(const voronoi::CellState& a, const voronoi::CellState& b, int slots) {
    for (int sl = 0; sl < slots; ++sl)
        if (a.slot[sl].active != b.slot[sl].active ||
            !sameBits(a.slot[sl].x, b.slot[sl].x) ||
            !sameBits(a.slot[sl].y, b.slot[sl].y))
            return false;
    return true;
}

voronoi::StateStoreConfig fakeStoreConfig(int pageEdge, uint64_t cacheBytes) {
    voronoi::StateStoreConfig cfg;
    cfg.pageEdge = pageEdge;
    cfg.cacheBytesPerPlane = cacheBytes;
    cfg.backendFactory = [] { return std::make_unique<FakeMemoryBackend>(); };
    return cfg;
}

size_t countScratchFiles() {
    size_t n = 0;
    for (const auto& e : std::filesystem::directory_iterator(std::filesystem::temp_directory_path()))
        if (e.path().filename().string().rfind("grainstudio_raster_", 0) == 0) ++n;
    return n;
}

void testVoronoiStateStore() {
    using voronoi::CellId;
    using voronoi::CellState;
    using voronoi::kMaxSlots;

    // 1. Round trip over a domain with negative indices, several pages, and a
    //    cache of a single page (constant eviction), all slots, exact bits.
    {
        const voronoi::CellDomain dom{-37, -21, 40, 25};
        voronoi::VoronoiStateStore store(dom, kMaxSlots, fakeStoreConfig(8, 8 * 8 * 68));
        std::vector<CellId> cells;
        for (int64_t y = dom.cy0; y <= dom.cy1; ++y)
            for (int64_t x = dom.cx0; x <= dom.cx1; ++x) cells.push_back({x, y});
        for (const CellId& c : cells) store.writeNext(c, refCellState(c, 1));
        store.swapGenerations();
        bool allSame = true;
        for (const CellId& c : cells) {
            const CellState ref = refCellState(c, 1);
            CellState got;
            for (int sl = 0; sl < kMaxSlots; ++sl) got.slot[sl] = store.current().site(c, sl);
            allSame = allSame && sameCell(ref, got, kMaxSlots);
            // activeBounds equals the legacy fold over the active slots.
            double mnx = 0, mny = 0, mxx = 0, mxy = 0, gmnx = 0, gmny = 0, gmxx = 0, gmxy = 0;
            bool any = false;
            for (int sl = 0; sl < kMaxSlots; ++sl) {
                if (!ref.slot[sl].active) continue;
                if (!any) {
                    mnx = mxx = ref.slot[sl].x;
                    mny = mxy = ref.slot[sl].y;
                    any = true;
                } else {
                    mnx = std::min(mnx, ref.slot[sl].x);
                    mxx = std::max(mxx, ref.slot[sl].x);
                    mny = std::min(mny, ref.slot[sl].y);
                    mxy = std::max(mxy, ref.slot[sl].y);
                }
            }
            const bool gotAny = store.current().activeBounds(c, &gmnx, &gmny, &gmxx, &gmxy);
            allSame = allSame && gotAny == any;
            if (any && gotAny)
                allSame = allSame && sameBits(mnx, gmnx) && sameBits(mny, gmny) &&
                          sameBits(mxx, gmxx) && sameBits(mxy, gmxy);
        }
        CHECK(allSame);
        // Cache stayed bounded throughout (budget + one page per plane).
        const auto est = voronoi::estimateStateStoreBytes(dom, 8, 8 * 8 * 68);
        CHECK(store.residentBytes() <= est.residentBytes);
    }

    // 2. Active vs inactive vs nonexistent cells.
    {
        const voronoi::CellDomain dom{-3, -3, 4, 4};
        voronoi::VoronoiStateStore store(dom, 4, fakeStoreConfig(4, 1 << 20));
        for (int64_t y = dom.cy0; y <= dom.cy1; ++y)
            for (int64_t x = dom.cx0; x <= dom.cx1; ++x)
                store.writeNext({x, y}, CellState{}); // all inactive
        store.swapGenerations();
        const voronoi::SiteAccessor& v = store.current();
        CHECK(v.hasCell({-3, -3}) && v.hasCell({4, 4}));
        CHECK(!v.site({0, 0}, 2).active); // exists, inactive
        double a, b, c, d;
        CHECK(!v.activeBounds({0, 0}, &a, &b, &c, &d));
        CHECK(!v.hasCell({5, 0}) && !v.hasCell({-4, 0}));
        CHECK(!v.hasCell({0, 5}) && !v.hasCell({0, -4}));
        CHECK(throwsException([&] { v.site({5, 0}, 0); })); // nonexistent, not blank
        CHECK(throwsException([&] { v.site({0, 0}, 4); }));  // slot out of range
        float mn, mx;
        CHECK(!store.cellExtrema({9, 9}, &mn, &mx));
    }

    // 3. Generation isolation, explicit swap, stable view.
    {
        const voronoi::CellDomain dom{-5, -4, 6, 5};
        voronoi::VoronoiStateStore store(dom, 4, fakeStoreConfig(4, 2 * 16 * 68));
        voronoi::SolverParams sp;
        sp.slots = 4;
        sp.spacing = 8.0;
        store.fillInitial(sp);
        const voronoi::SiteAccessor& view = store.current(); // taken before any swap
        auto initialOk = [&](CellId c) {
            const voronoi::SiteState s0 = view.site(c, 0);
            const voronoi::SiteState e = voronoi::initialSite(c, sp);
            return s0.active && sameBits(s0.x, e.x) && sameBits(s0.y, e.y) &&
                   !view.site(c, 1).active && !view.site(c, 3).active;
        };
        bool isolated = true;
        size_t written = 0;
        for (int64_t y = dom.cy0; y <= dom.cy1; ++y)
            for (int64_t x = dom.cx0; x <= dom.cx1; ++x) {
                store.writeNext({x, y}, refCellState({x, y}, 2));
                ++written;
                // A next-generation write is invisible through the old view.
                isolated = isolated && initialOk({x, y});
                if (written == 5)
                    CHECK(throwsException([&] { store.swapGenerations(); })); // incomplete
            }
        CHECK(isolated);
        for (int64_t y = dom.cy0; y <= dom.cy1; ++y)
            for (int64_t x = dom.cx0; x <= dom.cx1; ++x)
                isolated = isolated && initialOk({x, y}); // still generation 1
        CHECK(isolated);
        store.swapGenerations();
        bool nowNew = true;
        for (int64_t y = dom.cy0; y <= dom.cy1; ++y)
            for (int64_t x = dom.cx0; x <= dom.cx1; ++x) {
                CellState got;
                for (int sl = 0; sl < 4; ++sl) got.slot[sl] = view.site({x, y}, sl);
                nowNew = nowNew && sameCell(got, refCellState({x, y}, 2), 4);
            }
        CHECK(nowNew); // the earlier reference now reads the new generation
        // The old generation is the write target now; writing it must not
        // disturb what current() reads.
        store.writeNext({0, 0}, refCellState({0, 0}, 99));
        CellState after;
        for (int sl = 0; sl < 4; ++sl) after.slot[sl] = view.site({0, 0}, sl);
        CHECK(sameCell(after, refCellState({0, 0}, 2), 4));
        // Swapping twice without new writes is refused (O(1), not a copy).
        CHECK(throwsException([&] { store.swapGenerations(); }));
    }

    // 4. Cache bound and content under thrash; offsets above 4 GiB at plane
    //    level on a sparse fake (only touched 64 KiB chunks exist).
    {
        const voronoi::CellDomain big{0, 0, 99999, 99999}; // 1e10 cells
        auto fake = std::make_unique<FakeMemoryBackend>();
        FakeMemoryBackend* fakePtr = fake.get();
        const uint64_t pageBytes = 16 * 16 * voronoi::kStateRecordBytes;
        voronoi::CellPlane plane(big, voronoi::kStateRecordBytes, 16, 2 * pageBytes,
                                 std::move(fake));
        CHECK(plane.backingBytes() > (4ull << 30));
        std::vector<CellId> probe = {{0, 0},         {15, 15},       {16, 0},
                                     {0, 16},        {99999, 99999}, {99984, 99999},
                                     {50000, 77777}, {31, 32}};
        bool ok = true;
        for (int round = 0; round < 3; ++round)
            for (const CellId& c : probe) {
                uint8_t rec[voronoi::kStateRecordBytes], back[voronoi::kStateRecordBytes];
                for (size_t i = 0; i < sizeof(rec); ++i)
                    rec[i] = static_cast<uint8_t>(c.x * 31 + c.y * 17 + i + round);
                plane.write(c, rec);
                plane.read(c, back);
                ok = ok && std::memcmp(rec, back, sizeof(rec)) == 0;
                CHECK(plane.residentBytes() <= plane.cacheBudgetBytes() + plane.pageBytes());
            }
        CHECK(ok);
        // Evicted pages persisted: re-read every probe after thrashing.
        for (const CellId& c : probe) {
            uint8_t expect[voronoi::kStateRecordBytes], back[voronoi::kStateRecordBytes];
            for (size_t i = 0; i < sizeof(expect); ++i)
                expect[i] = static_cast<uint8_t>(c.x * 31 + c.y * 17 + i + 2);
            plane.read(c, back);
            CHECK(std::memcmp(expect, back, sizeof(expect)) == 0);
        }
        plane.flush();
        CHECK(fakePtr->residentChunkCount() < 200); // sparse, not the grid
        CHECK(throwsException([&] {
            uint8_t r[voronoi::kStateRecordBytes];
            plane.read({100000, 0}, r);
        }));
    }

    // 5. Checked arithmetic: impossible shapes fail before any allocation.
    CHECK(throwsException([] {
        voronoi::CellDomain{std::numeric_limits<int64_t>::min(), 0,
                            std::numeric_limits<int64_t>::max(), 0}.width();
    }));
    CHECK(throwsException([] {
        voronoi::CellPlane(voronoi::CellDomain{0, 0, int64_t(1) << 40, int64_t(1) << 40},
                           voronoi::kStateRecordBytes, 16, 1 << 20,
                           std::make_unique<FakeMemoryBackend>());
    }));

    // 6. Radii and extrema planes; the DensityAccessor adapter.
    {
        const voronoi::CellDomain dom{-2, -2, 9, 9};
        voronoi::VoronoiStateStore store(dom, 4, fakeStoreConfig(4, 1 << 16));
        float mn = -1, mx = -1;
        CHECK(store.cellExtrema({3, 3}, &mn, &mx) && mn == 1.0f && mx == 0.0f);
        store.setCellExtrema({3, 3}, 0.125f, 0.875f);
        CHECK(store.cellExtrema({3, 3}, &mn, &mx) && mn == 0.125f && mx == 0.875f);
        CHECK(!store.cellExtrema({10, 3}, &mn, &mx));
        voronoi::CellRadii r;
        r.radius[0] = 1.5f;
        r.radius[3] = 0.25f;
        CHECK(store.radii({4, 4}).radius[0] == 0.0f); // unwritten
        store.writeRadii({4, 4}, r);
        CHECK(store.radii({4, 4}).radius[0] == 1.5f && store.radii({4, 4}).radius[3] == 0.25f);
        voronoi::PagedDensity dens(store, [](double x, double y) { return x + 2 * y; });
        CHECK(dens.density(1.0, 2.0) == 5.0);
        CHECK(dens.cellExtrema({3, 3}, &mn, &mx) && mn == 0.125f);
    }

    // 7. Resource estimate: both generations plus caches; resident bytes do
    //    not grow with the grid.
    {
        const voronoi::CellDomain small{0, 0, 15, 15};
        const voronoi::CellDomain huge{-20, -20, 10020, 10020}; // ~1e8 cells
        const auto a = voronoi::estimateStateStoreBytes(small, 16, 32ull << 20);
        const auto b = voronoi::estimateStateStoreBytes(huge, 16, 32ull << 20);
        CHECK(a.residentBytes == b.residentBytes);
        CHECK(b.scratchBytes > 2 * voronoi::CellPlane::backingBytesFor(
                                       huge, voronoi::kStateRecordBytes, 16));
        CHECK(b.scratchBytes ==
              2 * voronoi::CellPlane::backingBytesFor(huge, voronoi::kStateRecordBytes, 16) +
                  voronoi::CellPlane::backingBytesFor(huge, voronoi::kRadiusRecordBytes, 16) +
                  voronoi::CellPlane::backingBytesFor(huge, voronoi::kExtremaRecordBytes, 16));
    }

    // 8. Real temp-file backend: works, and every scratch file is removed.
    {
        const size_t before = countScratchFiles();
        {
            const voronoi::CellDomain dom{-4, -4, 5, 5};
            voronoi::StateStoreConfig cfg;
            cfg.pageEdge = 4;
            voronoi::VoronoiStateStore store(dom, 4, cfg);
            CHECK(countScratchFiles() == before + 4);
            for (int64_t y = dom.cy0; y <= dom.cy1; ++y)
                for (int64_t x = dom.cx0; x <= dom.cx1; ++x)
                    store.writeNext({x, y}, refCellState({x, y}, 3));
            store.swapGenerations();
            CellState got;
            for (int sl = 0; sl < 4; ++sl) got.slot[sl] = store.current().site({-4, 5}, sl);
            CHECK(sameCell(got, refCellState({-4, 5}, 3), 4));
        }
        CHECK(countScratchFiles() == before);
    }

    // 9. Paged state drives the extracted solver to the exact same result as
    //    the in-memory region adapter (test-local iteration schedule).
    {
        auto lumaFn = [](int64_t x, int64_t y) -> float {
            if (x >= 232) return 1.0f;
            const float dx = static_cast<float>(x - 210), dy = static_cast<float>(y - 165);
            return 0.15f + 0.85f * (1.0f - std::exp(-(dx * dx + dy * dy) / 1800.0f));
        };
        for (VoronoiPlacement placement :
             {VoronoiPlacement::Relax, VoronoiPlacement::Adaptive}) {
            VoronoiStippleParams vp;
            vp.spacing = 8.0f;
            vp.samples = 16;
            vp.seed = 91;
            vp.iterations = 2;
            vp.placement = placement;
            VoronoiStipple model(vp);
            const int m = model.lumaMarginFor(512);
            const int w = 40, h = 36;
            const int64_t x0 = 200, y0 = 150;
            const int pw = w + 2 * m, ph = h + 2 * m;
            std::vector<float> luma(static_cast<size_t>(pw) * ph);
            for (int y = 0; y < ph; ++y)
                for (int x = 0; x < pw; ++x)
                    luma[static_cast<size_t>(y) * pw + x] = lumaFn(x0 - m + x, y0 - m + y);
            const voronoi::SolverParams sp = model.solverParams();
            const voronoi::RegionGeometry g{x0, y0, w, h, m, pw, luma.data()};
            const voronoi::RegionSolution ref = voronoi::solveRegionLocal(sp, g);

            const voronoi::CellDomain dom{ref.cx0, ref.cy0, ref.cx0 + ref.cw - 1,
                                          ref.cy0 + ref.ch - 1};
            voronoi::VoronoiStateStore store(dom, sp.slots, fakeStoreConfig(4, 2 * 16 * 68));
            store.fillInitial(sp);
            // Source cell extrema, as the legacy window pass computes them.
            const double s = sp.spacing;
            const int64_t px0 = x0 - m, py0 = y0 - m;
            std::vector<float> cmin(static_cast<size_t>(ref.cw) * ref.ch, 1.0f),
                cmax(cmin.size(), 0.0f);
            for (int y = 0; y < ph; ++y) {
                int64_t cy = std::clamp<int64_t>(
                    static_cast<int64_t>(std::floor(static_cast<double>(py0 + y) / s)),
                    dom.cy0, dom.cy1);
                for (int x = 0; x < pw; ++x) {
                    int64_t cx = std::clamp<int64_t>(
                        static_cast<int64_t>(std::floor(static_cast<double>(px0 + x) / s)),
                        dom.cx0, dom.cx1);
                    const float v = std::clamp(luma[static_cast<size_t>(y) * pw + x], 0.0f, 1.0f);
                    const size_t i = static_cast<size_t>(cy - dom.cy0) * ref.cw + (cx - dom.cx0);
                    cmin[i] = std::min(cmin[i], v);
                    cmax[i] = std::max(cmax[i], v);
                }
            }
            store.forEachCellPageBlocked([&](CellId c) {
                const size_t i = static_cast<size_t>(c.y - dom.cy0) * ref.cw + (c.x - dom.cx0);
                store.setCellExtrema(c, cmin[i], cmax[i]);
            });
            auto densityFn = [&](double gx, double gy) -> double {
                const int64_t ix = std::clamp<int64_t>(
                    static_cast<int64_t>(std::floor(gx)) - px0, 0, pw - 1);
                const int64_t iy = std::clamp<int64_t>(
                    static_cast<int64_t>(std::floor(gy)) - py0, 0, ph - 1);
                const float v = luma[static_cast<size_t>(iy) * pw + ix];
                double d = 1.0 - srgbToLinear(std::clamp(v, 0.0f, 1.0f));
                return sp.gamma == 1.0f ? d : std::pow(d, double(sp.gamma));
            };
            voronoi::PagedDensity dens(store, densityFn);
            for (int it = 1; it <= sp.iterations; ++it) {
                store.forEachCellPageBlocked([&](CellId c) {
                    store.writeNext(c, voronoi::solveCell(it, c, store.current(), dens, sp));
                });
                store.swapGenerations();
            }
            store.forEachCellPageBlocked([&](CellId c) {
                store.writeRadii(c, voronoi::finalMassForCell(c, store.current(), dens, sp));
            });
            bool same = true;
            for (int cy = 0; cy < ref.ch; ++cy)
                for (int cx = 0; cx < ref.cw; ++cx)
                    for (int sl = 0; sl < sp.slots; ++sl) {
                        const size_t i =
                            (static_cast<size_t>(cy) * ref.cw + cx) * sp.slots + sl;
                        const CellId c{dom.cx0 + cx, dom.cy0 + cy};
                        const voronoi::SiteState st = store.current().site(c, sl);
                        same = same && (st.active == (ref.act[i] != 0));
                        if (st.active && ref.act[i]) {
                            same = same && sameBits(st.x, ref.posX[i]) &&
                                   sameBits(st.y, ref.posY[i]) &&
                                   store.radii(c).radius[sl] == ref.radius[i];
                        }
                    }
            if (!same) std::printf("  paged solver mismatch (placement %d)\n", int(placement));
            CHECK(same);
        }
    }
}

// ---- Voronoi global solve + tile rasterisation ------------------------------

namespace vg {

float lumaFn(int64_t x, int64_t y) {
    if (x >= 232) return 1.0f; // pure paper on the right
    const float dx = static_cast<float>(x - 210), dy = static_cast<float>(y - 165);
    return 0.15f + 0.85f * (1.0f - std::exp(-(dx * dx + dy * dy) / 1800.0f));
}
float colorFn(int64_t x, int64_t y, int c) {
    return 0.1f + 0.8f * (0.5f + 0.5f * std::sin(0.05f * static_cast<float>(x) +
                                                 0.9f * static_cast<float>(c) +
                                                 0.03f * static_cast<float>(y)));
}
constexpr int64_t kW = 480, kH = 360;

// Context image: a single luma channel so density luma is bit-identical to
// the legacy test's directly supplied plane.
std::unique_ptr<RasterStore> makeImage() {
    auto img = std::make_unique<RasterStore>(kW, kH, 1, SampleFormat::Float32,
                                             std::make_unique<FakeMemoryBackend>(), 16,
                                             1u << 20);
    std::vector<float> row(static_cast<size_t>(kW));
    for (int64_t y = 0; y < kH; ++y) {
        for (int64_t x = 0; x < kW; ++x) row[static_cast<size_t>(x)] = lumaFn(x, y);
        img->writeRows(1, row.data());
    }
    return img;
}

std::vector<float> colorWindow(int64_t x0, int64_t y0, int w, int h, int m) {
    const int pw = w + 2 * m, ph = h + 2 * m;
    std::vector<float> v(static_cast<size_t>(pw) * ph * 3);
    for (int y = 0; y < ph; ++y)
        for (int x = 0; x < pw; ++x)
            for (int c = 0; c < 3; ++c)
                v[(static_cast<size_t>(y) * pw + x) * 3 + c] = colorFn(x0 - m + x, y0 - m + y, c);
    return v;
}

// Renders (x0,y0,w,h) from a solved state; the colour window is built per call.
std::vector<float> rasterTile(const VoronoiStipple& model, const GlobalSolution& sol,
                              int64_t x0, int64_t y0, int w, int h) {
    const int m = model.rasterMarginFor(kW);
    std::vector<float> ctx = colorWindow(x0, y0, w, h, m);
    RenderRegion r{x0, y0, w, h, kW, kH};
    r.lumaMargin = m;
    r.lumaStride = w + 2 * m;
    r.colorCtx = ctx.data();
    std::vector<float> out(static_cast<size_t>(w) * h * 3);
    model.renderFromSolution(r, sol, out.data());
    return out;
}

// Legacy region-local render of the same region (the untouched reference).
std::vector<float> legacyRegion(const VoronoiStipple& model, int64_t x0, int64_t y0, int w,
                                int h) {
    const int m = model.lumaMarginFor(kW);
    const int pw = w + 2 * m, ph = h + 2 * m;
    std::vector<float> luma(static_cast<size_t>(pw) * ph);
    for (int y = 0; y < ph; ++y)
        for (int x = 0; x < pw; ++x)
            luma[static_cast<size_t>(y) * pw + x] = lumaFn(x0 - m + x, y0 - m + y);
    std::vector<float> ctx = colorWindow(x0, y0, w, h, m);
    RenderRegion r{x0, y0, w, h, kW, kH};
    r.lumaMargin = m;
    r.lumaStride = pw;
    r.colorCtx = ctx.data();
    std::vector<float> out(static_cast<size_t>(w) * h * 3);
    model.render(r, luma.data(), out.data());
    return out;
}

bool sameFloats(const std::vector<float>& a, const std::vector<float>& b) {
    return a.size() == b.size() &&
           std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
}

// Copies a tile's rows into the big region buffer.
void paste(std::vector<float>& big, int bw, const std::vector<float>& tile, int tw, int th,
           int ox, int oy) {
    for (int y = 0; y < th; ++y)
        std::memcpy(&big[(static_cast<size_t>(oy + y) * bw + ox) * 3],
                    &tile[static_cast<size_t>(y) * tw * 3], sizeof(float) * tw * 3);
}

// Luma clamped to a small window: what a per-tile independent solve would see.
class WindowedLuma final : public LumaSource {
public:
    WindowedLuma(const LumaSource& base, int64_t x0, int64_t y0, int64_t x1, int64_t y1)
        : base_(base), x0_(x0), y0_(y0), x1_(x1), y1_(y1) {}
    float luma(int64_t x, int64_t y) const override {
        return base_.luma(std::clamp(x, x0_, x1_), std::clamp(y, y0_, y1_));
    }

private:
    const LumaSource& base_;
    int64_t x0_, y0_, x1_, y1_;
};

} // namespace vg

void testVoronoiGlobalSolve() {
    // Padding bound arithmetic (n, s, R) -> H.
    CHECK(voronoi::paddingBound(16.0, 4.0, 8) == 1864);
    CHECK(voronoi::paddingBound(64.0, 64.0, 12) == 12971);

    // Requested iterations run in full (the legacy margin-cap reduction, 12
    // -> 9 at spacing 64, is gone from exact execution).
    {
        VoronoiStippleParams vp;
        vp.spacing = 64.0f;
        vp.iterations = 12;
        VoronoiStipple model(vp);
        CHECK(model.solverParams().iterations == 12);
        // Its state needs real scratch; a tiny budget must be refusable from
        // the estimate alone (no solve, no allocation).
        const GlobalSolveEstimate e = model.estimateGlobalSolve(40000, 40000, GlobalSolveOptions{});
        CHECK(e.scratchBytes > 0);
        CHECK(e.residentBytes < (1ull << 30)); // bounded regardless of image size
    }

    struct Case {
        const char* name;
        VoronoiPlacement placement;
        int iterations;
        bool invert;
        float gamma;
        VoronoiInk ink;
        bool overpaint;
    };
    const Case cases[] = {
        {"relax it0", VoronoiPlacement::Relax, 0, false, 1.0f, VoronoiInk::Fixed, false},
        {"relax it1", VoronoiPlacement::Relax, 1, false, 1.0f, VoronoiInk::Fixed, false},
        {"relax it3", VoronoiPlacement::Relax, 3, false, 1.0f, VoronoiInk::Fixed, false},
        {"relax it2 invert gamma", VoronoiPlacement::Relax, 2, true, 1.7f, VoronoiInk::Fixed, false},
        {"adaptive it0", VoronoiPlacement::Adaptive, 0, false, 1.0f, VoronoiInk::Fixed, false},
        {"adaptive it1", VoronoiPlacement::Adaptive, 1, false, 1.0f, VoronoiInk::Fixed, false},
        {"adaptive it3 image ink", VoronoiPlacement::Adaptive, 3, false, 1.0f, VoronoiInk::Image, false},
        {"adaptive it2 overpaint", VoronoiPlacement::Adaptive, 2, false, 1.0f, VoronoiInk::Fixed, true},
    };
    std::unique_ptr<RasterStore> image = vg::makeImage();
    const voronoi::RasterStoreLuma luma(*image);
    for (const Case& cs : cases) {
        VoronoiStippleParams vp;
        vp.spacing = 8.0f;
        vp.samples = 16;
        vp.seed = 91;
        vp.placement = cs.placement;
        vp.iterations = cs.iterations;
        vp.invertTone = cs.invert;
        vp.gamma = cs.gamma;
        vp.inkMode = cs.ink;
        vp.overpaint = cs.overpaint;
        VoronoiStipple model(vp);
        CHECK(model.solverParams().iterations == cs.iterations);

        // Small pages and a cache far below the state size (16 of ~300 pages)
        // force constant eviction and page-boundary crossings.
        GlobalSolveOptions tiny;
        tiny.pageEdge = 8;
        tiny.cacheBytesPerPlane = 16 * 8 * 8 * voronoi::kStateRecordBytes;
        std::shared_ptr<const GlobalSolution> sol = model.solveGlobal(luma, vg::kW, vg::kH, tiny);
        const auto& gv = dynamic_cast<const voronoi::GlobalVoronoi&>(*sol);
        CHECK(gv.iterationsRun() == cs.iterations); // never reduced

        // Parity with the untouched legacy renderer, bit for bit.
        const int64_t X0 = 200, Y0 = 150;
        const int W = 40, H = 36;
        const std::vector<float> legacy = vg::legacyRegion(model, X0, Y0, W, H);
        const std::vector<float> whole = vg::rasterTile(model, *sol, X0, Y0, W, H);
        const bool parity = vg::sameFloats(legacy, whole);
        if (!parity) std::printf("  voronoi global parity mismatch: %s\n", cs.name);
        CHECK(parity);
        bool inked = false;
        for (float v : legacy) inked = inked || v != 0.0f;
        CHECK(inked);

        // Tile invariance: different tile shapes (the region's tiles are
        // independent of its origin), and reverse visiting order.
        for (int tw : {16, 13}) {
            for (int th : {16, 11}) {
                for (bool reverse : {false, true}) {
                    std::vector<float> stitched(static_cast<size_t>(W) * H * 3, -1.0f);
                    std::vector<std::array<int, 2>> origins;
                    for (int oy = 0; oy < H; oy += th)
                        for (int ox = 0; ox < W; ox += tw) origins.push_back({ox, oy});
                    if (reverse) std::reverse(origins.begin(), origins.end());
                    for (const auto& o : origins) {
                        const int w = std::min(tw, W - o[0]), h = std::min(th, H - o[1]);
                        vg::paste(stitched, W, vg::rasterTile(model, *sol, X0 + o[0], Y0 + o[1], w, h),
                                  w, h, o[0], o[1]);
                    }
                    const bool same = vg::sameFloats(stitched, whole);
                    if (!same) std::printf("  tile mismatch %s tile %dx%d rev=%d\n", cs.name, tw, th, reverse);
                    CHECK(same);
                }
            }
        }

        // A fresh solve with default (large) caches gives the same state.
        if (&cs == &cases[0] || &cs == &cases[std::size(cases) - 1]) {
            std::shared_ptr<const GlobalSolution> sol2 =
                model.solveGlobal(luma, vg::kW, vg::kH, GlobalSolveOptions{});
            CHECK(vg::sameFloats(vg::rasterTile(model, *sol2, X0, Y0, W, H), whole));
        }
    }

    // Negative control: solving independently per tile (each tile only sees
    // its own neighbourhood, the legacy locality bug) must NOT reproduce the
    // global result -- proving the invariance checks above have teeth.
    {
        VoronoiStippleParams vp;
        vp.spacing = 8.0f;
        vp.samples = 16;
        vp.seed = 91;
        vp.placement = VoronoiPlacement::Adaptive;
        vp.iterations = 3;
        VoronoiStipple model(vp);
        auto global = model.solveGlobal(luma, vg::kW, vg::kH, GlobalSolveOptions{});
        const std::vector<float> ref = vg::rasterTile(model, *global, 200, 150, 40, 36);
        const vg::WindowedLuma clipped(luma, 200 - 6, 150 - 6, 200 + 40 + 6, 150 + 36 + 6);
        auto local = model.solveGlobal(clipped, vg::kW, vg::kH, GlobalSolveOptions{});
        CHECK(!vg::sameFloats(vg::rasterTile(model, *local, 200, 150, 40, 36), ref));
    }
}

// ---- Voronoi through the render-plan executor ----------------------------------

// Global-solve mock: records what image its solve was given and how often
// the executor solves versus rasterises. render() must never be called.
class GlobalProbe final : public GrainModel {
public:
    struct Solved final : GlobalSolution {};
    int lumaMarginFor(int64_t) const override { return 500; } // legacy, unused here
    int rasterMarginFor(int64_t) const override { return 3; }
    bool wantsColorContext() const override { return true; }
    bool hasGlobalSolve() const override { return true; }
    GlobalSolveEstimate estimateGlobalSolve(int64_t, int64_t,
                                            const GlobalSolveOptions&) const override {
        return {1024, 1024};
    }
    std::shared_ptr<const GlobalSolution> solveGlobal(const LumaSource& luma, int64_t, int64_t,
                                                      const GlobalSolveOptions&) const override {
        seenLuma.store(luma.luma(100, 80));
        solves.fetch_add(1);
        return std::make_shared<Solved>();
    }
    void renderFromSolution(const RenderRegion& r, const GlobalSolution&,
                            float* out) const override {
        rasters.fetch_add(1);
        for (int i = 0; i < r.width * r.height * 3; ++i) out[i] = 0.0f;
    }
    void render(const RenderRegion&, const float*, float*) const override {
        legacyCalls.fetch_add(1);
    }
    mutable std::atomic<float> seenLuma{-1.0f};
    mutable std::atomic<int> solves{0}, rasters{0}, legacyCalls{0};
};

// Two-dimensional test image (dark blob, pure paper on the right) so context
// really varies along both axes; the gradient MemReader varies along x only,
// which cannot expose a vertical locality bug.
float patternAt(int64_t x, int64_t y) {
    if (x >= 150) return 1.0f;
    const float dx = static_cast<float>(x - 60), dy = static_cast<float>(y - 70);
    return 0.15f + 0.85f * (1.0f - std::exp(-(dx * dx + dy * dy) / 1800.0f));
}

class PatternReader final : public ImageReader {
public:
    PatternReader(int64_t w, int64_t h) {
        info_.width = w;
        info_.height = h;
        info_.channels = 3;
        info_.bitDepth = 16;
    }
    const ImageInfo& info() const override { return info_; }
    void readRows(int count, float* dst) override {
        for (int r = 0; r < count; ++r, ++row_)
            for (int64_t x = 0; x < info_.width; ++x)
                for (int c = 0; c < 3; ++c)
                    dst[(static_cast<size_t>(r) * info_.width + x) * 3 + c] = patternAt(x, row_);
    }

private:
    ImageInfo info_;
    int64_t row_ = 0;
};

std::vector<float> runStackOpt(const GrainStack& stack, int tile, int threads,
                               const PipelineOptions* base = nullptr, bool pattern = false) {
    PatternReader patternReader(200, 160);
    MemReader gradientReader(200, 160, 3);
    ImageReader& reader = pattern ? static_cast<ImageReader&>(patternReader)
                                  : static_cast<ImageReader&>(gradientReader);
    MemWriter writer;
    writer.rowVals = 200 * 3;
    ColorManager cm({}, 3);
    PipelineOptions opt = base ? *base : PipelineOptions{};
    opt.tileSize = tile;
    opt.threads = threads;
    applyGrain(reader, writer, stack, cm, opt);
    return writer.data;
}

void testVoronoiPipelineExecution() {
    // Original vs composite context is preserved for global-solve layers, the
    // solve runs once per layer (not per band/tile), and the legacy
    // region-local render() is never used by the executor.
    {
        auto a = std::make_shared<ProbeModel>(0.1f);
        auto gComposite = std::make_shared<GlobalProbe>();
        auto gOriginal = std::make_shared<GlobalProbe>();
        GrainStack st;
        st.layers.push_back(probeLayer(a, false));
        GrainLayer lc;
        lc.type = "globalProbe";
        lc.model = gComposite;
        lc.fromComposite = true;
        st.layers.push_back(lc);
        GrainLayer lo;
        lo.type = "globalProbe";
        lo.model = gOriginal;
        lo.fromComposite = false;
        st.layers.push_back(lo);
        runStackOpt(st, 64, 2);
        CHECK(gComposite->solves.load() == 1);
        CHECK(gOriginal->solves.load() == 1);
        CHECK(gComposite->rasters.load() > 1); // several bands/tiles, one solve
        CHECK(gOriginal->rasters.load() > 1);
        CHECK(gComposite->legacyCalls.load() == 0 && gOriginal->legacyCalls.load() == 0);
        const float src = 100.0f / 199.0f;
        CHECK(std::abs(gOriginal->seenLuma.load() - src) < 1e-4f);
        CHECK(std::abs(gComposite->seenLuma.load() - std::min(1.0f, src + 0.1f)) < 2e-5f);
    }

    // Real Voronoi: identical output for different tile sizes and worker
    // counts, both placements.
    for (VoronoiPlacement placement : {VoronoiPlacement::Relax, VoronoiPlacement::Adaptive}) {
        VoronoiStippleParams vp;
        vp.spacing = 8.0f;
        vp.samples = 16;
        vp.iterations = 2;
        vp.seed = 5;
        vp.placement = placement;
        GrainStack st;
        GrainLayer l;
        l.type = "voronoiStipple";
        l.model = std::make_shared<VoronoiStipple>(vp);
        l.blendMode = BlendMode::Add;
        st.layers.push_back(l);
        const std::vector<float> ref = runStackOpt(st, 64, 1, nullptr, true);
        CHECK(runStackOpt(st, 127, 2, nullptr, true) == ref);
        CHECK(runStackOpt(st, 512, 2, nullptr, true) == ref);
        // A tiny state cache forces eviction without changing a single sample.
        PipelineOptions tiny;
        tiny.globalSolve.pageEdge = 8;
        tiny.globalSolve.cacheBytesPerPlane = 16 * 8 * 8 * voronoi::kStateRecordBytes;
        CHECK(runStackOpt(st, 127, 2, &tiny, true) == ref);
        PatternReader clean(200, 160);
        std::vector<float> orig(static_cast<size_t>(200) * 160 * 3);
        clean.readRows(160, orig.data());
        CHECK(ref != orig); // dots were actually drawn
    }

    // The exact export agrees with the region-local renderer over a whole
    // image, where the latter's window covers the full light cone.
    {
        VoronoiStippleParams vp;
        vp.spacing = 8.0f;
        vp.samples = 16;
        vp.iterations = 2;
        vp.seed = 5;
        vp.placement = VoronoiPlacement::Adaptive;
        GrainStack stack;
        GrainLayer l;
        l.type = "voronoiStipple";
        l.model = std::make_shared<VoronoiStipple>(vp);
        l.blendMode = BlendMode::Add;
        stack.layers.push_back(l);
        const std::vector<float> full = runStackOpt(stack, 64, 2, nullptr, true);
        const int64_t x0 = 0, y0 = 0;
        const int w = 200, h = 160;
        const int grow = stackTotalGrow(stack, 200);
        const int bw = w + 2 * grow, bh = h + 2 * grow;
        std::vector<float> big(static_cast<size_t>(bw) * bh * 3);
        for (int y = 0; y < bh; ++y)
            for (int x = 0; x < bw; ++x) {
                const int64_t gx = std::clamp<int64_t>(x0 - grow + x, 0, 199);
                const int64_t gy = std::clamp<int64_t>(y0 - grow + y, 0, 159);
                for (int c = 0; c < 3; ++c)
                    big[(static_cast<size_t>(y) * bw + x) * 3 + c] = patternAt(gx, gy);
            }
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

    // Requested 12 at spacing 64 needs H = 12971 px of padding: an over-budget
    // solve is refused up front, before any output row, instead of quietly
    // running fewer iterations.
    {
        VoronoiStippleParams vp;
        vp.spacing = 64.0f;
        vp.iterations = 12;
        GrainStack st;
        GrainLayer l;
        l.type = "voronoiStipple";
        l.model = std::make_shared<VoronoiStipple>(vp);
        st.layers.push_back(l);
        MemReader reader(200, 160, 3);
        CountingWriter writer;
        ColorManager cm({}, 3);
        PipelineOptions opt;
        opt.scratchBudgetBytes = 1ull << 20;
        std::string msg;
        try {
            applyGrain(reader, writer, st, cm, opt);
        } catch (const std::exception& e) {
            msg = e.what();
        }
        CHECK(msg.find("scratch") != std::string::npos);
        CHECK(writer.calls == 0);
    }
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
    // streaming export pipeline, including multi-pass stacks. Every model
    // layer is routed from the composite here: export now honours original
    // vs composite context per layer (render plan), while the crop path
    // still uses the legacy pass splitter, so the two only agree for
    // stacks whose context routing coincides. Original-tap stacks are
    // covered by testRenderPlanExecution; moving the crop path onto the
    // plan is a later task.
    GrainStack stack = loadStackFromJson(kPresetJson);
    for (GrainLayer& l : stack.layers)
        if (l.model) l.fromComposite = true;
    std::vector<float> full;
    {
        MemReader reader(200, 160, 3);
        MemWriter writer;
        writer.rowVals = 200 * 3;
        ColorManager cm({}, 3);
        PipelineOptions opt;
        opt.tileSize = 64;
        opt.threads = 2;
        applyGrain(reader, writer, stack, cm, opt);
        full = writer.data;
    }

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
    testRasterStore();
    testWorkingPixelsCheckpoint();
    testWorkingPixelsIccBoundary();
    testRenderPlan();
    testRenderPlanExecution();
    testHaloBudget();
    testKernelSupportIndependence();
    testVoronoiSolverExtraction();
    testVoronoiSolverHardening();
    testVoronoiStateStore();
    testVoronoiGlobalSolve();
    testVoronoiPipelineExecution();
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
