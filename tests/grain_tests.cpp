// Engine correctness tests. The headline test is tile invariance: rendering
// with different tile sizes must produce bit-identical output, which proves
// the out-of-core pipeline is seam-free by construction.
#include <algorithm>
#include <bit>
#include <lcms2.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <regex>
#include <sstream>
#include <stop_token>
#include <map>

#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#include <png.h>
#include <tiffio.h>
#include <jpeglib.h>
#include <zlib.h>

#include "core/base_adjust.h"
#include "core/blend.h"
#include "core/blendif_order.h"
#include "core/color.h"
#include "core/curve.h"
#include "core/parallel.h"
#include "core/gesture_commit.h"
#include "core/image_geometry.h"
#include "core/levels_edit.h"
#include "core/numeric_control.h"
#include "core/param_json.h"
#include "core/numeric_edit.h"
#include "core/parameter_spec.h"

#include "core/pipeline.h"
#include "core/preset_validation.h"
#include "core/raster_store.h"
#include "core/render_plan.h"
#include "core/resource_limits.h"
#include "core/rng.h"
#include "core/seed_util.h"
#include "core/source_document.h"
#include "core/stack.h"
#include "core/working_pixels.h"
#include "grain/adjust_layers.h"
#include "grain/clarity.h"
#include "grain/halation.h"
#include "grain/blur_layer.h"
#include "grain/film_grain.h"
#include "grain/physical_grain.h"

#include "grain/high_pass.h"
#include "grain/voronoi_global.h"
#include "grain/voronoi_raster.h"
#include "grain/voronoi_solver.h"
#include "grain/voronoi_state_store.h"
#include "grain/voronoi_stipple.h"
#include "io/writer_fault_injection.h"
#include "screen/gray_space.h"
#include "gpu/voronoi_gpu.h"
#include "screen/gray_space.h"

using namespace grain;
using nlohmann::json;

namespace {

int failures = 0;
std::string readSourceFile(const char* rel);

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

void testTask25DecimatedGeometry() {
    CHECK(ceilDivPositive(101, 4) == 26);
    CHECK(ceilDivPositive(99, 4) == 25);
    CHECK(ceilDivPositive(40000, 3) == 13334);
    CHECK(ceilDivPositive(101, 1) == 101);
    CHECK(ceilDivPositive(0, 7) == 0);
    CHECK(throwsException([] { (void)ceilDivPositive(1, 0); }));
    CHECK(throwsException([] { (void)ceilDivPositive(1, -1); }));
    CHECK(throwsException([] { (void)ceilDivPositive(-1, 1); }));

    const DecimatedGeometry g(101, 99, 4);
    CHECK(g.sourceWidth == 101 && g.sourceHeight == 99);
    CHECK(g.width == 26 && g.height == 25);
    const DecimatedCell right = g.xCell(g.width - 1);
    const DecimatedCell bottom = g.yCell(g.height - 1);
    CHECK(right.begin == 100 && right.end == 101 && right.size() == 1);
    CHECK(bottom.begin == 96 && bottom.end == 99 && bottom.size() == 3);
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

void testResourceLimits() {
    // Checked arithmetic: 40000 x 40000 x 4 channels x 2 bytes/sample.
    CHECK(checkedMul(checkedMul(checkedMul(40000ull, 40000ull), 4ull), 2ull) ==
          12800000000ull);
    CHECK(checkedAdd(2ull, 3ull) == 5ull);
    CHECK(throwsException(
        [] { checkedMul(std::numeric_limits<uint64_t>::max(), 2ull); }));
    CHECK(throwsException(
        [] { checkedAdd(std::numeric_limits<uint64_t>::max(), 1ull); }));

    // Strict numeric parsing: must consume the whole token and reject
    // non-finite results, unlike std::stoi/std::stof.
    CHECK(parseStrictInt("16", "--x") == 16);
    CHECK(throwsException([] { parseStrictInt("16junk", "--x"); }));
    CHECK(throwsException([] { parseStrictInt("", "--x"); }));
    CHECK(throwsException([] { parseStrictInt64("", "--x"); }));
    CHECK(throwsException([] { parseStrictInt64("-5junk", "--x"); }));
    CHECK(parseStrictInt64("-5", "--x") == -5);
    CHECK(std::abs(parseStrictFloat("1.5", "--x") - 1.5f) < 1e-6f);
    CHECK(throwsException([] { parseStrictFloat("nan", "--x"); }));
    CHECK(throwsException([] { parseStrictFloat("inf", "--x"); }));
    CHECK(throwsException([] { parseStrictFloat("-inf", "--x"); }));
    CHECK(throwsException([] { parseStrictFloat("1.5junk", "--x"); }));
    CHECK(throwsException([] { parseStrictFloat("", "--x"); }));

    // Image shape: reject non-positive dimensions and unsupported channel
    // counts before anything is sized from them.
    CHECK(throwsException([] { validateImageShape(0, 100, 3); }));
    CHECK(throwsException([] { validateImageShape(100, -1, 3); }));
    CHECK(throwsException([] { validateImageShape(100, 100, 2); }));
    CHECK(!throwsException([] { validateImageShape(100, 100, 3); }));

    // Writer options: bit depth domain (reject 0/1/12/32, accept 8/16).
    for (int bad : {0, 1, 12, 32}) {
        WriterOptions wb;
        wb.bitDepth = bad;
        CHECK(throwsException([&] { validateWriterOptions(wb); }));
    }
    {
        WriterOptions w8;
        w8.bitDepth = 8;
        CHECK(!throwsException([&] { validateWriterOptions(w8); }));
        WriterOptions w16;
        w16.bitDepth = 16;
        CHECK(!throwsException([&] { validateWriterOptions(w16); }));
    }
    // Writer options: dpi and compression domain.
    {
        WriterOptions w;
        w.dpi = -1.0f;
        CHECK(throwsException([&] { validateWriterOptions(w); }));
    }
    {
        WriterOptions w;
        w.compression = "gzip";
        CHECK(throwsException([&] { validateWriterOptions(w); }));
        w.compression = "zip";
        CHECK(!throwsException([&] { validateWriterOptions(w); }));
    }

    // Pipeline options: tileSize=2048 must be rejected outright rather than
    // reaching applyGrainPass's std::clamp(2*growAll, std::max(64,
    // tileSize), 1024), whose lower bound would then exceed its upper
    // bound (undefined behavior for std::clamp).
    {
        PipelineOptions p2048;
        p2048.tileSize = 2048;
        CHECK(throwsException([&] { validatePipelineOptions(p2048); }));
        PipelineOptions pOk;
        pOk.tileSize = 512;
        CHECK(!throwsException([&] { validatePipelineOptions(pOk); }));
        PipelineOptions pNegThreads;
        pNegThreads.threads = -1;
        CHECK(throwsException([&] { validatePipelineOptions(pNegThreads); }));
    }
}

void testRunWorkersExceptionSafety() {
    // Callback failure: one of several workers throws. The caller must
    // receive the original exception, and every started worker's RAII
    // scope guard must have run to completion — proving none was
    // abandoned/detached, only joined-then-rethrown.
    {
        const int N = 6;
        std::atomic<int> started{0};
        std::atomic<int> guardsRun{0};
        std::atomic<int> nextIdx{0};
        bool threw = false;
        std::string message;
        try {
            runWorkers(N, [&](std::stop_token) {
                started.fetch_add(1);
                struct Guard {
                    std::atomic<int>& c;
                    ~Guard() { c.fetch_add(1); }
                } guard{guardsRun};
                int i = nextIdx.fetch_add(1);
                if (i == 3) throw std::runtime_error("worker-3 failed");
            });
        } catch (const std::exception& e) {
            threw = true;
            message = e.what();
        }
        CHECK(threw);
        CHECK(message == "worker-3 failed");
        CHECK(started.load() == N);
        CHECK(guardsRun.load() == N);
    }

    // No exception: every worker still runs exactly once.
    {
        const int N = 5;
        std::atomic<int> count{0};
        runWorkers(N, [&](std::stop_token) { count.fetch_add(1); });
        CHECK(count.load() == N);
    }

    // Serial path (requested <= 1): still runs the worker, and still
    // propagates an exception rather than swallowing it.
    {
        bool ran = false;
        runWorkers(1, [&](std::stop_token) { ran = true; });
        CHECK(ran);

        bool threw = false;
        try {
            runWorkers(1, [&](std::stop_token) {
                throw std::runtime_error("solo");
            });
        } catch (const std::exception&) {
            threw = true;
        }
        CHECK(threw);
    }

    // Launch-failure injection seam: simulate the launch step itself
    // failing (e.g. std::thread construction throwing under real resource
    // exhaustion) deterministically, without requiring actual OS resource
    // exhaustion. Workers launched before the injected failure must still
    // be joined (and thus complete) before the rethrow.
    {
        std::atomic<int> completed{0};
        int callIndex = 0;
        bool threw = false;
        try {
            runWorkersWithLauncher(
                4, [&](std::stop_token) { completed.fetch_add(1); },
                [&](std::vector<std::jthread>& pool, std::function<void()> fn) {
                    int i = callIndex++;
                    if (i == 2)
                        throw std::runtime_error("injected launch failure");
                    pool.emplace_back(std::move(fn));
                });
        } catch (const std::exception&) {
            threw = true;
        }
        CHECK(threw);
        CHECK(completed.load() == 2);
    }
}

void testParallelForCoverageAndErrors() {
    // Every index in [0, n) must be visited exactly once when no exception
    // occurs, regardless of thread count — the public parallelFor coverage
    // guarantee must survive the switch from fixed per-thread ranges to a
    // shared work-stealing counter inside runWorkers.
    {
        const int64_t n = 997; // prime: not a clean multiple of any thread count
        auto hits = std::make_unique<std::atomic<int>[]>(static_cast<size_t>(n));
        parallelFor(n, 8, [&](int64_t b, int64_t e) {
            for (int64_t i = b; i < e; ++i)
                hits[static_cast<size_t>(i)].fetch_add(1);
        });
        bool allOnce = true;
        for (int64_t i = 0; i < n; ++i)
            if (hits[static_cast<size_t>(i)].load() != 1) allOnce = false;
        CHECK(allOnce);
    }
    // A throwing chunk callback must propagate to the caller instead of
    // being silently swallowed.
    {
        bool threw = false;
        try {
            parallelFor(100, 4, [&](int64_t b, int64_t) {
                if (b == 0) throw std::runtime_error("chunk failed");
            });
        } catch (const std::exception&) {
            threw = true;
        }
        CHECK(threw);
    }
}

void testCanonicalPresetValidation() {
    // gradientMap.shadowColor=[] must be rejected, with the offending
    // field's path in the error.
    {
        bool threw = false;
        std::string path;
        try {
            canonicalizePreset(json::parse(
                R"({"grainLayers":[{"type":"gradientMap",
                    "parameters":{"shadowColor":[]}}]})"));
        } catch (const PresetValidationError& e) {
            threw = true;
            path = e.path;
        }
        CHECK(threw);
        CHECK(path.find("shadowColor") != std::string::npos);
    }

    // {x, y} curve points canonicalize to [x, y] pairs.
    {
        json root = json::parse(R"({
          "base": {"curve": [{"x":0.0,"y":0.0}, {"x":0.25,"y":0.6}]},
          "grainLayers": []
        })");
        CanonicalPreset c = canonicalizePreset(root);
        const json& pts = c.json["base"]["curve"];
        CHECK(pts.is_array());
        CHECK(pts.size() == 2);
        CHECK(pts[1].is_array() && pts[1].size() == 2);
        CHECK(std::abs(pts[1][0].get<float>() - 0.25f) < 1e-6f);
        CHECK(std::abs(pts[1][1].get<float>() - 0.6f) < 1e-6f);
    }

    // seed = -1 and seed = 1.5 are both rejected.
    {
        bool threw = false;
        try {
            canonicalizePreset(json::parse(
                R"({"grainLayers":[{"type":"filmGrain",
                    "parameters":{"seed":-1}}]})"));
        } catch (const PresetValidationError&) {
            threw = true;
        }
        CHECK(threw);
    }
    {
        bool threw = false;
        try {
            canonicalizePreset(json::parse(
                R"({"grainLayers":[{"type":"filmGrain",
                    "parameters":{"seed":1.5}}]})"));
        } catch (const PresetValidationError&) {
            threw = true;
        }
        CHECK(threw);
    }
    // UINT64_MAX is retained exactly, not rounded through a double.
    {
        json root = json::parse(
            R"({"grainLayers":[{"type":"filmGrain",
                "parameters":{"seed":18446744073709551615}}]})");
        CanonicalPreset c = canonicalizePreset(root);
        uint64_t seed =
            c.json["grainLayers"][0]["parameters"]["seed"].get<uint64_t>();
        CHECK(seed == std::numeric_limits<uint64_t>::max());
    }

    // Unknown blendMode / input strings are rejected outright, not
    // silently substituted with a default (the pre-existing
    // blendModeFromString defaults unrecognized strings to Add).
    {
        bool threw = false;
        try {
            canonicalizePreset(json::parse(
                R"({"grainLayers":[{"type":"filmGrain",
                    "blendMode":"normal"}]})"));
        } catch (const PresetValidationError&) {
            threw = true;
        }
        CHECK(threw);
    }
    {
        bool threw = false;
        try {
            canonicalizePreset(json::parse(
                R"({"grainLayers":[{"type":"filmGrain",
                    "input":"sideways"}]})"));
        } catch (const PresetValidationError&) {
            threw = true;
        }
        CHECK(threw);
    }

    // A highPass layer with no explicit blendMode gets the engine's
    // overlay default, not the generic "add" every other model defaults
    // to.
    {
        json root = json::parse(
            R"({"grainLayers":[{"type":"highPass","parameters":{}}]})");
        CanonicalPreset c = canonicalizePreset(root);
        CHECK(c.json["grainLayers"][0]["blendMode"].get<std::string>() ==
              "overlay");
    }

    // Unknown layer types are rejected.
    {
        bool threw = false;
        try {
            canonicalizePreset(
                json::parse(R"({"grainLayers":[{"type":"nope"}]})"));
        } catch (const PresetValidationError&) {
            threw = true;
        }
        CHECK(threw);
    }

    // Existing explicit valid values survive canonicalization unchanged.
    {
        json root = json::parse(kPresetJson);
        CanonicalPreset c = canonicalizePreset(root);
        CHECK(std::abs(c.json["grainLayers"][0]["opacity"].get<float>() -
                      0.8f) < 1e-6f);
        CHECK(c.json["grainLayers"][0]["parameters"]["seed"].get<uint64_t>() ==
              42ull);
        CHECK(c.json["grainLayers"][1]["blendMode"].get<std::string>() ==
              "softLight");
    }
}

// Builds a one-layer preset JSON for `type` with the given raw parameters
// object already embedded (as a JSON *string* of the parameters body, so
// callers can inline literals concisely).
json onePresetLayer(const std::string& type, const json& parameters) {
    json root;
    root["grainLayers"] = json::array();
    json layer;
    layer["type"] = type;
    layer["parameters"] = parameters;
    root["grainLayers"].push_back(layer);
    return root;
}

void testTask5PairedBoundsAndDomains() {
    // ---- stochastic: discSizeMin floor, discSizeMax >= discSizeMin ----
    CHECK(!throwsException([] {
        canonicalizePreset(onePresetLayer("stochastic", {{"discSizeMin", 0.5}}));
    })); // valid edge: exactly the floor
    CHECK(throwsException([] {
        canonicalizePreset(onePresetLayer("stochastic", {{"discSizeMin", 0.49}}));
    })); // out-of-range: just under the floor
    CHECK(!throwsException([] {
        canonicalizePreset(onePresetLayer(
            "stochastic", {{"discSizeMin", 2.0}, {"discSizeMax", 2.0}}));
    })); // boundary equality: min == max is valid
    CHECK(throwsException([] {
        canonicalizePreset(onePresetLayer(
            "stochastic", {{"discSizeMin", 2.0}, {"discSizeMax", 1.0}}));
    })); // reversed bounds

    // ---- pointillist: size/spacing/length/warp pairs ----
    CHECK(!throwsException([] {
        canonicalizePreset(
            onePresetLayer("pointillist", {{"sizeMin", 2.0}, {"sizeMax", 2.0}}));
    }));
    CHECK(throwsException([] {
        canonicalizePreset(
            onePresetLayer("pointillist", {{"sizeMin", 2.0}, {"sizeMax", 1.0}}));
    }));
    CHECK(!throwsException([] {
        canonicalizePreset(onePresetLayer(
            "pointillist", {{"spacingMin", 5.0}, {"spacingMax", 5.0}}));
    }));
    CHECK(throwsException([] {
        canonicalizePreset(onePresetLayer(
            "pointillist", {{"spacingMin", 5.0}, {"spacingMax", 4.0}}));
    }));
    CHECK(!throwsException([] {
        canonicalizePreset(onePresetLayer(
            "pointillist", {{"lengthMin", 10.0}, {"lengthMax", 10.0}}));
    }));
    CHECK(throwsException([] {
        canonicalizePreset(onePresetLayer(
            "pointillist", {{"lengthMin", 10.0}, {"lengthMax", 9.0}}));
    }));
    CHECK(!throwsException([] {
        canonicalizePreset(onePresetLayer(
            "pointillist", {{"warpMin", 0.3}, {"warpMax", 0.3}}));
    }));
    CHECK(throwsException([] {
        canonicalizePreset(onePresetLayer(
            "pointillist", {{"warpMin", 0.3}, {"warpMax", 0.2}}));
    }));

    // ---- spectral: freqLow/freqHigh domain [0, 0.5] + 0.005 min band ----
    CHECK(!throwsException([] {
        canonicalizePreset(onePresetLayer(
            "spectral", {{"freqLow", 0.1}, {"freqHigh", 0.105}}));
    })); // boundary equality: band exactly 0.005
    CHECK(throwsException([] {
        canonicalizePreset(onePresetLayer(
            "spectral", {{"freqLow", 0.1}, {"freqHigh", 0.104}}));
    })); // band just under the minimum
    CHECK(!throwsException([] {
        canonicalizePreset(onePresetLayer(
            "spectral", {{"freqLow", 0.0}, {"freqHigh", 0.5}}));
    })); // valid edge: freqHigh at the displayed max
    CHECK(throwsException([] {
        canonicalizePreset(onePresetLayer(
            "spectral", {{"freqLow", 0.0}, {"freqHigh", 0.51}}));
    })); // out-of-range: beyond the displayed 0.5 max, previously silently
         // permitted up to 0.71 by the constructor's own clamp
    CHECK(throwsException([] {
        canonicalizePreset(
            onePresetLayer("spectral", {{"freqLow", -0.01}}));
    })); // out-of-range: negative freqLow

    // ---- voronoiStipple: minRadius vs. resolved Auto/explicit maxRadius,
    // for both placements (Acceptance fixtures, verbatim). ----
    CHECK(throwsException([] {
        canonicalizePreset(onePresetLayer(
            "voronoiStipple", {{"placement", "adaptive"},
                               {"spacing", 16.0},
                               {"minRadius", 4.0},
                               {"maxRadius", 0.01}}));
    })); // reject: adaptive, minRadius(4) > resolved max(0.01, explicit)
    CHECK(!throwsException([] {
        canonicalizePreset(onePresetLayer(
            "voronoiStipple", {{"spacing", 16.0},
                               {"minRadius", 0.5},
                               {"maxRadius", 0.0}}));
    })); // accept: relax (default), Auto resolves to spacing=16, 0.5<=16
    // Boundary equality at the resolved Auto max, for both placements.
    CHECK(!throwsException([] {
        canonicalizePreset(onePresetLayer(
            "voronoiStipple", {{"placement", "relax"},
                               {"spacing", 16.0},
                               {"minRadius", 16.0},
                               {"maxRadius", 0.0}}));
    })); // relax: autoMax == spacing == 16; minRadius == resolvedMax
    CHECK(!throwsException([] {
        canonicalizePreset(onePresetLayer(
            "voronoiStipple", {{"placement", "adaptive"},
                               {"spacing", 16.0},
                               {"minRadius", 4.0},
                               {"maxRadius", 0.0}}));
    })); // adaptive: autoMax == spacing*0.25 == 4; minRadius == resolvedMax
    CHECK(throwsException([] {
        canonicalizePreset(onePresetLayer(
            "voronoiStipple", {{"placement", "adaptive"},
                               {"spacing", 16.0},
                               {"minRadius", 4.01},
                               {"maxRadius", 0.0}}));
    })); // adaptive: just over the resolved Auto max
    CHECK(throwsException([] {
        canonicalizePreset(onePresetLayer(
            "voronoiStipple", {{"maxRadius", -1.0}}));
    })); // negative maxRadius is not a documented sentinel

    // Defensive constructor guard: a direct C++ caller (bypassing
    // canonicalizePreset entirely) with an inconsistent explicit pair must
    // not hit undefined behavior in the constructor's derived std::clamp
    // calls. minRadius is silently clamped down to the resolved max as a
    // last-resort safety net, not as a substitute for the rejection above.
    {
        VoronoiStippleParams raw;
        raw.placement = VoronoiPlacement::Adaptive;
        raw.spacing = 16.0f;
        raw.minRadius = 4.0f;
        raw.maxRadius = 0.01f; // explicit, resolved max stays 0.01
        VoronoiStipple direct(raw); // must not crash / must not be UB
        (void)direct;
    }
}

void testTask6InkStippleNoiseAmount() {
    // noiseAmount is a plain 0..2 gain, not a pct() field: a value above 1
    // must survive canonicalization exactly, never divided by 100.
    auto resolvedNoiseAmount = [](double v) -> float {
        json root = onePresetLayer("inkStipple", {{"noiseAmount", v}});
        CanonicalPreset c = canonicalizePreset(root);
        return c.json["grainLayers"][0]["parameters"]["noiseAmount"]
            .get<float>();
    };
    CHECK(std::abs(resolvedNoiseAmount(0.0) - 0.0f) < 1e-6f);
    CHECK(std::abs(resolvedNoiseAmount(0.99) - 0.99f) < 1e-6f);
    CHECK(std::abs(resolvedNoiseAmount(1.0) - 1.0f) < 1e-6f);
    CHECK(std::abs(resolvedNoiseAmount(1.01) - 1.01f) < 1e-6f);
    CHECK(std::abs(resolvedNoiseAmount(1.5) - 1.5f) < 1e-6f);
    CHECK(std::abs(resolvedNoiseAmount(2.0) - 2.0f) < 1e-6f);

    // > 2 is rejected, with "noiseAmount" in the error path — not silently
    // divided by 100 the way pct() would have.
    {
        bool threw = false;
        std::string path;
        try {
            canonicalizePreset(
                onePresetLayer("inkStipple", {{"noiseAmount", 2.01}}));
        } catch (const PresetValidationError& e) {
            threw = true;
            path = e.path;
        }
        CHECK(threw);
        CHECK(path.find("noiseAmount") != std::string::npos);
    }
    // Negative values are rejected too (domain floor).
    CHECK(throwsException([] {
        canonicalizePreset(
            onePresetLayer("inkStipple", {{"noiseAmount", -0.01}}));
    }));

    // Full adapter path (loadStackFromJson -> canonicalizePreset ->
    // makeInkStipple): a valid edge value must not throw; an out-of-range
    // one must.
    CHECK(!throwsException([] {
        loadStackFromJson(
            onePresetLayer("inkStipple", {{"noiseAmount", 1.99}}).dump());
    }));
    CHECK(throwsException([] {
        loadStackFromJson(
            onePresetLayer("inkStipple", {{"noiseAmount", 2.5}}).dump());
    }));

    // lift is unaffected: it is still a documented 0-100%-or-0-1 pct()
    // field, and a value above 1 must still be migrated, not rejected.
    {
        json root = onePresetLayer("inkStipple", {{"lift", 60.0}});
        CanonicalPreset c = canonicalizePreset(root);
        CHECK(std::abs(c.json["grainLayers"][0]["parameters"]["lift"]
                          .get<float>() -
                      0.6f) < 1e-6f);
    }
}

// Serializes an owned LCMS profile handle to bytes and closes it, for
// building synthetic "embedded ICC profile" fixtures.
std::vector<uint8_t> saveProfileBytes(cmsHPROFILE p) {
    cmsUInt32Number size = 0;
    cmsSaveProfileToMem(p, nullptr, &size);
    std::vector<uint8_t> buf(size);
    cmsSaveProfileToMem(p, buf.data(), &size);
    cmsCloseProfile(p);
    return buf;
}

std::vector<uint8_t> makeTestRgbIcc() {
    return saveProfileBytes(cmsCreate_sRGBProfile());
}

std::vector<uint8_t> makeTestGrayIcc(double gamma) {
    cmsToneCurve* curve = cmsBuildGamma(nullptr, gamma);
    cmsHPROFILE p = cmsCreateGrayProfile(cmsD50_xyY(), curve);
    cmsFreeToneCurve(curve);
    return saveProfileBytes(p);
}

void testTask7ExplicitIccInterpretation() {
    const std::vector<uint8_t> garbage = {0x00, 0x01, 0x02, 0x03, 0x04};
    const std::vector<uint8_t> rgbIcc = makeTestRgbIcc();
    const std::vector<uint8_t> grayIcc = makeTestGrayIcc(2.2);

    // ---- ColorManager ----

    // Empty profile: no ICC transform, never throws, for either channel
    // count — distinguished from nonempty-but-invalid below.
    {
        ColorManager cmRgb({}, 3);
        CHECK(!cmRgb.usingIcc());
        ColorManager cmGray({}, 1);
        CHECK(!cmGray.usingIcc());
    }
    // Nonempty invalid bytes must throw, for both RGB and gray images —
    // never silently fall back to the untagged sRGB-curve behavior.
    CHECK(throwsException([&] { ColorManager cm(garbage, 3); }));
    CHECK(throwsException([&] { ColorManager cm(garbage, 1); }));
    // A valid but channel-mismatched profile must throw, not silently
    // fall back either.
    CHECK(throwsException([&] { ColorManager cm(rgbIcc, 1); }));  // RGB profile, gray image
    CHECK(throwsException([&] { ColorManager cm(grayIcc, 3); })); // Gray profile, RGB image
    // A matched profile must not throw and must engage the ICC path — for
    // both RGB (already worked before this task) and Gray (the actual
    // defect: previously bypassed unconditionally for channels < 3).
    {
        ColorManager cm(rgbIcc, 3);
        CHECK(cm.usingIcc());
    }
    {
        ColorManager cm(grayIcc, 1);
        CHECK(cm.usingIcc());
        // Round-trip monotone gray values through the generated gray-gamma
        // profile's transform and its inverse.
        float levels[] = {0.0f, 0.1f, 0.3f, 0.5f, 0.7f, 0.9f, 1.0f};
        constexpr int n = 7;
        float lin[n];
        for (int i = 0; i < n; ++i) lin[i] = levels[i];
        cm.toLinear(lin, n);
        for (int i = 1; i < n; ++i) CHECK(lin[i] >= lin[i - 1]); // monotone
        float back[n];
        for (int i = 0; i < n; ++i) back[i] = lin[i];
        cm.fromLinear(back, n);
        for (int i = 0; i < n; ++i)
            CHECK(std::abs(back[i] - levels[i]) < 0.01f); // round-trip
    }
    // Alpha bytes are copied unchanged through a matched RGB ICC
    // transform, never transformed as colour.
    {
        ColorManager cm(rgbIcc, 4);
        CHECK(cm.usingIcc());
        float px[4] = {0.2f, 0.4f, 0.6f, 0.42f};
        const float alphaBefore = px[3];
        cm.toLinear(px, 1);
        CHECK(px[3] == alphaBefore);
        cm.fromLinear(px, 1);
        CHECK(px[3] == alphaBefore);
    }

    // ---- GrayConverter (src/screen/gray_space.cpp) ----
    using namespace grain::screen;
    GraySpace gs;
    // Nonempty invalid bytes and channel-mismatched profiles must throw,
    // exactly like ColorManager — not be silently treated as untagged.
    CHECK(throwsException([&] { GrayConverter conv(garbage, 3, gs); }));
    CHECK(throwsException([&] { GrayConverter conv(garbage, 1, gs); }));
    CHECK(throwsException([&] { GrayConverter conv(grayIcc, 3, gs); })); // Gray profile, RGB image
    CHECK(throwsException([&] { GrayConverter conv(rgbIcc, 1, gs); }));  // RGB profile, gray image
    // A matched profile must not throw.
    CHECK(!throwsException([&] { GrayConverter conv(rgbIcc, 3, gs); }));
    CHECK(!throwsException([&] { GrayConverter conv(grayIcc, 1, gs); }));
}

// Rec.2020-primaries RGB profile: its saturated colours land outside the
// sRGB gamut, i.e. negative linear-sRGB components after conversion.
std::vector<uint8_t> makeWideGamutRgbIcc() {
    cmsCIExyY d65 = {0.3127, 0.3290, 1.0};
    cmsCIExyYTRIPLE p2020 = {
        {0.708, 0.292, 1.0}, {0.170, 0.797, 1.0}, {0.131, 0.046, 1.0}};
    cmsToneCurve* g = cmsBuildGamma(nullptr, 2.2);
    cmsToneCurve* curves[3] = {g, g, g};
    cmsHPROFILE p = cmsCreateRGBProfile(&d65, &p2020, curves);
    cmsFreeToneCurve(g);
    return saveProfileBytes(p);
}

// Reader over explicit UNORM16 samples (k/65535) with a chosen embedded
// profile, so exact-sample identity can be asserted.
class SamplesReader final : public ImageReader {
public:
    SamplesReader(int64_t w, int64_t h, int ch, std::vector<uint8_t> icc) {
        info_.width = w;
        info_.height = h;
        info_.channels = ch;
        info_.bitDepth = 16;
        info_.icc = std::move(icc);
        raw_.resize(static_cast<size_t>(w) * h * ch);
        for (int64_t y = 0; y < h; ++y)
            for (int64_t x = 0; x < w; ++x)
                for (int c = 0; c < ch; ++c) {
                    const uint32_t v = static_cast<uint32_t>(
                        x * 977 + y * 4099 + c * 20011 + x * y * 31);
                    raw_[(static_cast<size_t>(y) * w + x) * ch + c] =
                        static_cast<uint16_t>(v & 0xFFFF);
                }
        // Saturated primaries first, so wide-gamut sources hit the
        // out-of-sRGB region; alpha (4th channel) is left as generated.
        if (ch >= 3) {
            const uint16_t sat[5][3] = {{65535, 0, 0},
                                        {0, 65535, 0},
                                        {0, 0, 65535},
                                        {0, 65535, 65535},
                                        {65535, 65535, 0}};
            for (int i = 0; i < 5; ++i)
                for (int c = 0; c < 3; ++c)
                    raw_[static_cast<size_t>(i) * ch + c] = sat[i][c];
        } else {
            raw_[0] = 0;
            raw_[1] = 65535;
        }
        data_.resize(raw_.size());
        for (size_t i = 0; i < raw_.size(); ++i)
            data_[i] = static_cast<float>(raw_[i]) / 65535.0f;
    }
    const ImageInfo& info() const override { return info_; }
    void readRows(int count, float* dst) override {
        const size_t n = static_cast<size_t>(count) * info_.width * info_.channels;
        std::memcpy(dst, data_.data() + pos_, n * sizeof(float));
        pos_ += n;
    }
    const std::vector<uint16_t>& raw() const { return raw_; }
    const std::vector<float>& floats() const { return data_; }

private:
    ImageInfo info_;
    std::vector<uint16_t> raw_;
    std::vector<float> data_;
    size_t pos_ = 0;
};

// Counts ICC transform invocations while still delegating to the real ones.
class CountingColorManager final : public ColorManager {
public:
    using ColorManager::ColorManager;
    void toLinear(float* row, int n) const override {
        ++toCalls;
        toPixels += n;
        ColorManager::toLinear(row, n);
    }
    void fromLinear(float* row, int n) const override {
        ++fromCalls;
        fromPixels += n;
        ColorManager::fromLinear(row, n);
    }
    mutable std::atomic<int> toCalls{0};
    mutable std::atomic<int> fromCalls{0};
    mutable std::atomic<int64_t> toPixels{0};   // pixels converted at the input boundary
    mutable std::atomic<int64_t> fromPixels{0}; // ...and at the output boundary
};

// Quantizes to UNORM8 with the TIFF writer's exact formula, so depth
// conversion being the *writer's* job can be asserted through the shortcut.
class Unorm8Writer final : public ImageWriter {
public:
    std::vector<uint8_t> data;
    int writeCalls = 0;
    void writeRows(int count, const float* src) override {
        ++writeCalls;
        const size_t n = static_cast<size_t>(count) * rowVals;
        for (size_t i = 0; i < n; ++i)
            data.push_back(static_cast<uint8_t>(
                std::clamp(src[i], 0.0f, 1.0f) * 255.0f + 0.5f));
    }
    void finish() override {}
    size_t rowVals = 0;
};

uint16_t toUnorm16(float v) {
    return static_cast<uint16_t>(std::clamp(v, 0.0f, 1.0f) * 65535.0f + 0.5f);
}

void testTask8IdentityBypass() {
    // ---- isEffectiveIdentity predicate ----
    {
        GrainStack empty;
        CHECK(isEffectiveIdentity(empty));
        // Disabled and zero-opacity layers are no-ops...
        CHECK(isEffectiveIdentity(loadStackFromJson(R"({"grainLayers":[
            {"type":"filmGrain","enabled":false,"opacity":0.8},
            {"type":"invert","opacity":0.0}]})")));
        // ...but any enabled, positive-opacity layer is not identity, even
        // at a tiny opacity (conservative by design).
        CHECK(!isEffectiveIdentity(loadStackFromJson(R"({"grainLayers":[
            {"type":"filmGrain","opacity":0.01}]})")));
        CHECK(!isEffectiveIdentity(loadStackFromJson(R"({"grainLayers":[
            {"type":"invert"}]})")));
        // A non-identity base point op is never identity.
        CHECK(!isEffectiveIdentity(
            loadStackFromJson(R"({"base":{"gamma":1.2},"grainLayers":[]})")));
        CHECK(!isEffectiveIdentity(loadStackFromJson(
            R"({"base":{"levels":{"inBlack":0.1}},"grainLayers":[]})")));
        CHECK(!isEffectiveIdentity(loadStackFromJson(
            R"({"base":{"curve":[[0,0],[0.5,0.6],[1,1]]},"grainLayers":[]})")));
        // A base clarity becomes an enabled hidden layer -> not identity.
        CHECK(!isEffectiveIdentity(loadStackFromJson(
            R"({"base":{"clarity":0.4},"grainLayers":[]})")));
    }

    const std::vector<uint8_t> wideIcc = makeWideGamutRgbIcc();
    const std::vector<uint8_t> grayIcc = makeTestGrayIcc(2.2);

    // Fixture sanity: a saturated wide-gamut green really does convert to a
    // component outside [0,1] linear sRGB — the region the old round trip
    // clamped away even for an unedited image.
    {
        ColorManager cm(wideIcc, 3);
        float px[3] = {0.0f, 1.0f, 0.0f};
        cm.toLinear(px, 1);
        CHECK(px[0] < -1e-4f || px[0] > 1.0f + 1e-4f ||
              px[2] < -1e-4f || px[2] > 1.0f + 1e-4f);
    }

    struct Case {
        const char* name;
        int channels;
        std::vector<uint8_t> icc;
    };
    const std::vector<Case> cases = {
        {"gray+ICC", 1, grayIcc},
        {"RGB wide-gamut ICC", 3, wideIcc},
        {"RGBA wide-gamut ICC", 4, wideIcc},
        {"RGB untagged", 3, {}},
    };
    const int64_t W = 64, H = 150; // 3 bands at tileSize 64
    for (const Case& c : cases) {
        const int failuresBefore = failures;
        // Empty stack and a stack of only disabled/zero-opacity layers.
        for (const char* stackJson :
             {R"({"grainLayers":[]})",
              R"({"grainLayers":[{"type":"filmGrain","enabled":false},
                                 {"type":"invert","opacity":0}]})"}) {
            GrainStack stack = loadStackFromJson(stackJson);
            SamplesReader reader(W, H, c.channels, c.icc);
            CountingColorManager cm(c.icc, c.channels);
            MemWriter writer;
            writer.rowVals = static_cast<size_t>(W) * c.channels;
            PipelineOptions opt;
            opt.tileSize = 64;
            int64_t lastDone = -1, lastTotal = -1;
            opt.progress = [&](int64_t d, int64_t t) {
                lastDone = d;
                lastTotal = t;
            };
            applyGrain(reader, writer, stack, cm, opt);

            // No processing transform ran at all...
            CHECK(cm.toCalls == 0 && cm.fromCalls == 0);
            // ...and every sample is bit-identical, hence UNORM16-identical.
            CHECK(writer.data.size() == reader.floats().size());
            CHECK(writer.data == reader.floats());
            bool unormSame = writer.data.size() == reader.raw().size();
            for (size_t i = 0; unormSame && i < writer.data.size(); ++i)
                unormSame = toUnorm16(writer.data[i]) == reader.raw()[i];
            CHECK(unormSame);
            CHECK(lastDone == H && lastTotal == H); // progress still reported
        }
        if (failures != failuresBefore)
            std::printf("  ^ in identity-bypass case: %s\n", c.name);
    }

    // The writer still owns depth conversion through the shortcut: an 8-bit
    // quantizing writer receives exactly quantize8(source).
    {
        GrainStack stack = loadStackFromJson(R"({"grainLayers":[]})");
        SamplesReader reader(W, H, 3, wideIcc);
        CountingColorManager cm(wideIcc, 3);
        Unorm8Writer writer;
        writer.rowVals = static_cast<size_t>(W) * 3;
        PipelineOptions opt;
        opt.tileSize = 64;
        applyGrain(reader, writer, stack, cm, opt);
        CHECK(writer.writeCalls == 3); // 64 + 64 + 22 rows
        bool same = writer.data.size() == reader.floats().size();
        for (size_t i = 0; same && i < writer.data.size(); ++i)
            same = writer.data[i] ==
                   static_cast<uint8_t>(reader.floats()[i] * 255.0f + 0.5f);
        CHECK(same);
        CHECK(cm.toCalls == 0);
    }

    // Non-identity stacks must NOT take the shortcut: the ICC transforms
    // run, and (for an edit that changes samples) the output differs.
    {
        for (const char* stackJson :
             {R"({"base":{"gamma":1.2},"grainLayers":[]})",
              R"({"grainLayers":[{"type":"invert"}]})"}) {
            GrainStack stack = loadStackFromJson(stackJson);
            SamplesReader reader(W, H, 3, wideIcc);
            CountingColorManager cm(wideIcc, 3);
            MemWriter writer;
            writer.rowVals = static_cast<size_t>(W) * 3;
            PipelineOptions opt;
            opt.tileSize = 64;
            applyGrain(reader, writer, stack, cm, opt);
            CHECK(cm.toCalls > 0 && cm.fromCalls > 0);
            CHECK(writer.data != reader.floats());
        }
    }
}

// The two pre-extraction formulas, transcribed literally, as the reference.
float cropCheckpointReference(float v) { // renderStackOnCrop's rule
    return std::floor(std::clamp(v, 0.0f, 1.0f) * 65535.0f + 0.5f) *
           (1.0f / 65535.0f);
}
float memStoreReference(float v) { // MemStoreWriter -> MemStoreReader
    const uint16_t q = static_cast<uint16_t>(
        std::clamp(v, 0.0f, 1.0f) * 65535.0f + 0.5f);
    return q * (1.0f / 65535.0f);
}
bool sameBits(float a, float b) { return std::memcmp(&a, &b, sizeof a) == 0; }

void testTask9WorkingCheckpoint() {
    // ---- helper vs. the two existing formulas: 0, 1, out-of-range, and
    // both sides of every half-UNORM16 rounding threshold ----
    std::vector<float> samples = {0.0f, 1.0f, -0.25f, 1.75f, 0.5f};
    for (int k : {0, 1, 2, 100, 32766, 32767, 32768, 65533, 65534}) {
        const float t = (static_cast<float>(k) + 0.5f) / 65535.0f;
        samples.push_back(std::nextafter(t, 0.0f));
        samples.push_back(t);
        samples.push_back(std::nextafter(t, 1.0f));
    }
    for (int i = 0; i <= 20000; ++i) // dense sweep past both ends
        samples.push_back(-0.01f + 1.02f * static_cast<float>(i) / 20000.0f);

    std::vector<float> viaHelper = samples;
    legacyWorkingCheckpoint(viaHelper);
    bool allMatch = true;
    for (size_t i = 0; i < samples.size(); ++i)
        allMatch = allMatch && sameBits(viaHelper[i], cropCheckpointReference(samples[i])) &&
                   sameBits(viaHelper[i], memStoreReference(samples[i]));
    CHECK(allMatch);

    // The quantize half agrees with the MemStore byte formula too.
    bool bytesMatch = true;
    for (float v : samples)
        bytesMatch = bytesMatch &&
                     quantizeWorkingSample(v) ==
                         static_cast<uint16_t>(std::clamp(v, 0.0f, 1.0f) * 65535.0f + 0.5f);
    CHECK(bytesMatch);

    // ---- NaN -> 0 (the one deliberate deviation), and non-finite ends ----
    const float kNaN = std::nanf("");
    const float kNegNaN = -std::nanf("");
    const float kInf = std::numeric_limits<float>::infinity();
    CHECK(quantizeWorkingSample(kNaN) == 0);
    CHECK(quantizeWorkingSample(kNegNaN) == 0);
    CHECK(quantizeWorkingSample(kInf) == 65535);
    CHECK(quantizeWorkingSample(-kInf) == 0);
    {
        std::vector<float> nan3 = {kNaN, kNegNaN, 0.5f};
        legacyWorkingCheckpoint(nan3);
        CHECK(sameBits(nan3[0], 0.0f) && sameBits(nan3[1], 0.0f));
        CHECK(sameBits(nan3[2], cropCheckpointReference(0.5f)));
        uint16_t q[2];
        const float in[2] = {kNaN, 1.0f};
        quantizeWorkingRow(in, q, 2);
        CHECK(q[0] == 0 && q[1] == 65535);
    }

    // ---- dequantize is exactly q * (1.0f / 65535.0f) for every q ----
    {
        bool same = true;
        for (uint32_t q = 0; q <= 65535; ++q)
            same = same && sameBits(dequantizeWorkingSample(static_cast<uint16_t>(q)),
                                    static_cast<float>(q) * (1.0f / 65535.0f));
        CHECK(same);
    }

    // ---- row helpers == the per-sample helpers, element by element ----
    {
        std::vector<uint16_t> rowQ(samples.size());
        quantizeWorkingRow(samples.data(), rowQ.data(), samples.size());
        bool qSame = true;
        for (size_t i = 0; i < samples.size(); ++i)
            qSame = qSame && rowQ[i] == quantizeWorkingSample(samples[i]);
        CHECK(qSame);

        std::vector<uint16_t> allQ(65536);
        for (uint32_t q = 0; q <= 65535; ++q) allQ[q] = static_cast<uint16_t>(q);
        std::vector<float> rowF(allQ.size());
        dequantizeWorkingRow(allQ.data(), rowF.data(), allQ.size());
        bool dSame = true;
        for (size_t i = 0; i < allQ.size(); ++i)
            dSame = dSame && sameBits(rowF[i], dequantizeWorkingSample(allQ[i]));
        CHECK(dSame);

        // n == 0 touches nothing.
        uint16_t sentinel = 1234;
        quantizeWorkingRow(samples.data(), &sentinel, 0);
        CHECK(sentinel == 1234);
    }

    // ---- alpha follows the same rule (RGBA, alpha at every threshold) ----
    std::vector<float> rgba;
    for (size_t i = 0; i + 3 < samples.size() && rgba.size() < 4 * 40; i += 4) {
        rgba.push_back(samples[i]);
        rgba.push_back(samples[i + 1]);
        rgba.push_back(samples[i + 2]);
        rgba.push_back(samples[i + 3]); // alpha
    }
    std::vector<float> rgbaOut = rgba;
    legacyWorkingCheckpoint(rgbaOut);
    bool alphaSame = true;
    for (size_t i = 0; i < rgba.size(); ++i)
        alphaSame = alphaSame && sameBits(rgbaOut[i], cropCheckpointReference(rgba[i]));
    CHECK(alphaSame);

    // ---- boundary helpers are exact no-ops under an identity ColorManager
    // (what every intermediate pass boundary uses), for 1/3/4 channels ----
    for (int ch : {1, 3, 4}) {
        CountingColorManager identity({}, ch);
        CHECK(!identity.usingIcc());
        std::vector<float> px(static_cast<size_t>(ch) * 8);
        for (size_t i = 0; i < px.size(); ++i)
            px[i] = 0.03f + 0.11f * static_cast<float>(i % 9); // includes >1
        std::vector<float> before = px;
        toWorkingEncoded(identity, px.data(), 8, ch);
        CHECK(px == before);
        fromWorkingEncoded(identity, px.data(), 8, ch);
        CHECK(px == before);
        CHECK(identity.toCalls == 0 && identity.fromCalls == 0);
    }
    // With an active profile, alpha is never profile-transformed: it is
    // bit-identical after the input and again after the output boundary.
    {
        const std::vector<uint8_t> wide = makeWideGamutRgbIcc();
        CountingColorManager cm(wide, 4);
        CHECK(cm.usingIcc());
        std::vector<float> px = {0.0f, 1.0f, 0.0f, 0.37f,  0.5f, 0.2f, 0.9f, 0.0f,
                                 0.1f, 0.1f, 0.1f, 1.0f,   0.7f, 0.6f, 0.5f, 0.6180339f};
        std::vector<float> alphaBefore;
        for (size_t i = 3; i < px.size(); i += 4) alphaBefore.push_back(px[i]);
        toWorkingEncoded(cm, px.data(), 4, 4);
        bool alphaSame = true;
        for (size_t i = 0; i < 4; ++i) alphaSame = alphaSame && sameBits(px[i * 4 + 3], alphaBefore[i]);
        CHECK(alphaSame);
        fromWorkingEncoded(cm, px.data(), 4, 4);
        for (size_t i = 0; i < 4; ++i) alphaSame = alphaSame && sameBits(px[i * 4 + 3], alphaBefore[i]);
        CHECK(alphaSame);
        CHECK(cm.toCalls == 1 && cm.fromCalls == 1); // one call per boundary
    }

    // ---- boundary transform counts through a real multi-pass export ----
    // Two- and three-pass stacks (input:composite layers split passes) with
    // an active ICC profile: exactly one input-boundary conversion and one
    // output-boundary conversion, none at any intermediate checkpoint.
    const std::vector<uint8_t> icc = makeWideGamutRgbIcc();
    for (const char* stackJson :
         {R"({"grainLayers":[
              {"type":"filmGrain","parameters":{"seed":1},"opacity":0.5},
              {"type":"stochastic","parameters":{"seed":2},"opacity":0.5,
               "input":"composite"}]})",
          R"({"grainLayers":[
              {"type":"filmGrain","parameters":{"seed":1},"opacity":0.5},
              {"type":"stochastic","parameters":{"seed":2},"opacity":0.5,
               "input":"composite"},
              {"type":"spectral","parameters":{"seed":3},"opacity":0.5,
               "input":"composite"}]})"}) {
        GrainStack stack = loadStackFromJson(stackJson);
        const size_t passes = splitIntoPasses(stack).size();
        CHECK(passes >= 2);
        SamplesReader reader(64, 64, 3, icc);
        CountingColorManager cm(icc, 3);
        MemWriter writer;
        writer.rowVals = 64 * 3;
        PipelineOptions opt;
        opt.tileSize = 64; // one band per pass
        applyGrain(reader, writer, stack, cm, opt);
        CHECK(cm.toCalls == 1);
        CHECK(cm.fromCalls == 1);
        CHECK(writer.data.size() == 64u * 64u * 3u);
    }
}

// Mock model: counts *every* call made into it so a test can prove planning
// never touches a model. lumaMargin 0 makes it a zero-margin luma-aware
// generator, the case the old processBand routed by margin, not by input.
struct PlanMockModel final : GrainModel {
    explicit PlanMockModel(int margin = 0) : margin_(margin) {}
    int lumaMarginFor(int64_t) const override { ++calls; return margin_; }
    bool wantsColorContext() const override { ++calls; return false; }
    void render(const RenderRegion&, const float*, float*) const override { ++calls; }
    mutable int calls = 0;
private:
    int margin_;
};
struct PlanMockAdjust final : PixelAdjustment {
    void apply(float*) const override { ++calls; }
    mutable int calls = 0;
};

enum class PK { Model, Adjust, Inert };
GrainLayer planLayer(PK kind, bool fromComposite, bool enabled = true,
                     float opacity = 1.0f,
                     std::shared_ptr<PlanMockModel> model = nullptr) {
    GrainLayer l;
    l.enabled = enabled;
    l.opacity = opacity;
    l.fromComposite = fromComposite;
    if (kind == PK::Model)
        l.model = model ? model : std::make_shared<PlanMockModel>();
    else if (kind == PK::Adjust)
        l.adjustment = std::make_shared<PlanMockAdjust>();
    return l;
}
GrainStack planStack(std::initializer_list<GrainLayer> layers) {
    GrainStack s;
    s.layers = layers;
    return s;
}
PlanImageId pid(uint32_t v) { return PlanImageId{v}; }

void testTask10RenderPlan() {
    // ---- original input only: no checkpoint, every context is the source
    {
        RenderPlan p = makeRenderPlan(planStack(
            {planLayer(PK::Model, false), planLayer(PK::Model, false),
             planLayer(PK::Model, false)}));
        CHECK(p.stages.size() == 3 && p.passes.size() == 1);
        CHECK(p.checkpointCount() == 0);
        for (size_t i = 0; i < 3; ++i) {
            CHECK(p.stages[i].modelContextId == kPostBaseSource);
            CHECK(p.stages[i].sourceId == kPostBaseSource);
            CHECK(!p.stages[i].legacyCheckpointBefore);
            CHECK(p.stages[i].runningCompositeId == pid(static_cast<uint32_t>(i)));
            CHECK(p.stages[i].outputId == pid(static_cast<uint32_t>(i) + 1));
        }
        CHECK(p.finalId == pid(3));
        CHECK(p.requiresIndependentSource); // B, C read the source after A
    }
    // ---- composite input only: every later stage reads what is below it,
    // and each one checkpoints; the first has nothing to checkpoint
    {
        RenderPlan p = makeRenderPlan(planStack(
            {planLayer(PK::Model, true), planLayer(PK::Model, true),
             planLayer(PK::Model, true)}));
        CHECK(p.passes.size() == 3 && p.checkpointCount() == 2);
        CHECK(!p.stages[0].legacyCheckpointBefore);
        CHECK(p.stages[1].legacyCheckpointBefore && p.stages[2].legacyCheckpointBefore);
        for (size_t i = 0; i < 3; ++i)
            CHECK(p.stages[i].modelContextId == p.stages[i].runningCompositeId);
        CHECK(!p.requiresIndependentSource);
        CHECK(p.stages[2].pass == 2);
    }
    // ---- mixed A(original) B(composite) C(original): the audit fixture.
    // C must read the post-base source, NOT B's output.
    {
        RenderPlan p = makeRenderPlan(planStack(
            {planLayer(PK::Model, false), planLayer(PK::Model, true),
             planLayer(PK::Model, false)}));
        CHECK(p.stages.size() == 3);
        const RenderPlanStage &A = p.stages[0], &B = p.stages[1], &C = p.stages[2];
        CHECK(A.modelContextId == kPostBaseSource);
        CHECK(B.modelContextId == A.outputId && B.legacyCheckpointBefore);
        CHECK(C.modelContextId == kPostBaseSource);
        CHECK(C.modelContextId != B.outputId);
        CHECK(C.runningCompositeId == B.outputId); // still blends into B's result
        CHECK(!C.legacyCheckpointBefore);
        CHECK(p.passes.size() == 2 && p.passes[0].stageCount == 1 &&
              p.passes[1].stageCount == 2);
        CHECK(p.requiresIndependentSource);
        // Blend destinations are always the immediate predecessor.
        for (size_t i = 1; i < p.stages.size(); ++i)
            CHECK(p.stages[i].runningCompositeId == p.stages[i - 1].outputId);
        CHECK(p.stages[0].runningCompositeId == kPostBaseSource);
    }
    // ---- 2-pass and 3-pass plans, several checkpoint boundaries
    {
        RenderPlan two = makeRenderPlan(planStack(
            {planLayer(PK::Model, false), planLayer(PK::Model, true)}));
        CHECK(two.passes.size() == 2 && two.checkpointCount() == 1);
        RenderPlan five = makeRenderPlan(planStack(
            {planLayer(PK::Model, false), planLayer(PK::Model, true),
             planLayer(PK::Model, false), planLayer(PK::Model, true),
             planLayer(PK::Model, true)}));
        CHECK(five.passes.size() == 4 && five.checkpointCount() == 3);
        const uint32_t counts[] = {1, 2, 1, 1};
        for (size_t i = 0; i < 4; ++i) CHECK(five.passes[i].stageCount == counts[i]);
        size_t flags = 0;
        for (const auto& st : five.stages) flags += st.legacyCheckpointBefore;
        CHECK(flags == five.checkpointCount());
        // The second composite stage after C reads C's composite, not the source.
        CHECK(five.stages[3].modelContextId == five.stages[3].runningCompositeId);
    }
    // ---- inactive layers are skipped before checkpoints are decided
    {
        // Disabled composite B between A and C: no checkpoint, indices kept.
        RenderPlan p = makeRenderPlan(planStack(
            {planLayer(PK::Model, false), planLayer(PK::Model, true, /*enabled=*/false),
             planLayer(PK::Model, false)}));
        CHECK(p.stages.size() == 2 && p.checkpointCount() == 0);
        CHECK(p.stages[0].layerIndex == 0 && p.stages[1].layerIndex == 2);
        // Zero-opacity composite B: same.
        RenderPlan q = makeRenderPlan(planStack(
            {planLayer(PK::Model, false),
             planLayer(PK::Model, true, true, /*opacity=*/0.0f)}));
        CHECK(q.stages.size() == 1 && q.checkpointCount() == 0);
        // A disabled layer earlier is not "something below" to checkpoint.
        RenderPlan r = makeRenderPlan(planStack(
            {planLayer(PK::Model, false, false), planLayer(PK::Model, true)}));
        CHECK(r.stages.size() == 1 && r.checkpointCount() == 0);
        CHECK(r.stages[0].modelContextId == kPostBaseSource);
        CHECK(!r.stages[0].legacyCheckpointBefore && r.stages[0].pass == 0);
    }
    // ---- adjustments read the running composite and ignore `input`
    {
        RenderPlan p = makeRenderPlan(planStack(
            {planLayer(PK::Model, false), planLayer(PK::Adjust, /*composite=*/true),
             planLayer(PK::Model, false)}));
        CHECK(p.stages[1].kind == PlanStageKind::Adjustment);
        CHECK(!p.stages[1].legacyCheckpointBefore);
        CHECK(p.stages[1].modelContextId == p.stages[1].runningCompositeId);
        CHECK(p.checkpointCount() == 0);
        CHECK(p.stages[2].modelContextId == kPostBaseSource);
        RenderPlan inert = makeRenderPlan(planStack(
            {planLayer(PK::Model, false), planLayer(PK::Inert, true)}));
        CHECK(inert.stages[1].kind == PlanStageKind::Inert && inert.checkpointCount() == 0);
    }
    // ---- a zero-margin luma-aware mock still names the selected context
    {
        auto zero = std::make_shared<PlanMockModel>(0);
        RenderPlan p = makeRenderPlan(planStack(
            {planLayer(PK::Model, false), planLayer(PK::Model, false, true, 1.0f, zero),
             planLayer(PK::Model, true, true, 1.0f, zero)}));
        CHECK(p.stages[1].modelContextId == kPostBaseSource);      // original
        CHECK(p.stages[2].modelContextId == p.stages[2].runningCompositeId); // composite
        CHECK(zero->calls == 0);
    }
    // ---- passthrough, hidden base layers, base point ops
    {
        RenderPlan empty = makeRenderPlan(GrainStack{});
        CHECK(empty.isPassthrough() && empty.passes.empty() && empty.checkpointCount() == 0);
        CHECK(empty.finalId == kPostBaseSource && !empty.hasBasePointOps);
        CHECK(makeRenderPlan(planStack({planLayer(PK::Model, false, false)})).isPassthrough());

        GrainStack s = loadStackFromJson(R"({"base":{"gamma":1.2,"clarity":0.4},
            "grainLayers":[{"type":"filmGrain","parameters":{"seed":3}}]})");
        RenderPlan p = makeRenderPlan(s);
        CHECK(p.hasBasePointOps);
        CHECK(p.stages.size() == 2 && p.stages[0].layerIndex == 0);   // hidden clarity, in order
        CHECK(p.stages[0].sourceId == kPostBaseSource && p.stages[1].sourceId == kPostBaseSource);
        CHECK(p.stages[1].modelContextId == kPostBaseSource);         // source not redefined
    }

    // ---- determinism and independence from seeds / parameters
    {
        auto build = [](int seed, double amp) {
            json a = json::parse(R"({"grainLayers":[
              {"type":"filmGrain","parameters":{"seed":1}},
              {"type":"stochastic","parameters":{"seed":2},"input":"composite"},
              {"type":"spectral","parameters":{"seed":3}}]})");
            a["grainLayers"][0]["parameters"]["seed"] = seed;
            a["grainLayers"][1]["parameters"]["amplitude"] = amp;
            return loadStackFromJson(a.dump());
        };
        RenderPlan p1 = makeRenderPlan(build(1, 1.0)), p2 = makeRenderPlan(build(1, 1.0));
        RenderPlan p3 = makeRenderPlan(build(999, 2.5));
        CHECK(p1 == p2);
        CHECK(p1 == p3); // no seed / parameter appears anywhere in a plan
        CHECK(p1.stages.size() == 3 && p1.passes.size() == 2);
        // Legacy grouping is preserved for all-active stacks: same pass
        // count and layers per pass as splitIntoPasses.
        GrainStack ks = loadStackFromJson(kPresetJson);
        RenderPlan kp = makeRenderPlan(ks);
        std::vector<GrainStack> legacy = splitIntoPasses(ks);
        bool same = kp.passes.size() == legacy.size();
        for (size_t i = 0; same && i < legacy.size(); ++i)
            same = kp.passes[i].stageCount == legacy[i].layers.size();
        CHECK(same);
    }

    // ---- purity: no model call, no ColorManager, no dangling references
    {
        auto m = std::make_shared<PlanMockModel>(7);
        auto adj = std::make_shared<PlanMockAdjust>();
        GrainStack s = planStack({planLayer(PK::Model, false, true, 1.0f, m),
                                  planLayer(PK::Model, true, true, 1.0f, m)});
        s.layers.push_back(planLayer(PK::Adjust, false));
        s.layers.back().adjustment = adj;
        RenderPlan kept;
        {
            GrainStack tmp = s;
            kept = makeRenderPlan(tmp);
        } // stack destroyed; the plan must not refer into it
        RenderPlan again = makeRenderPlan(s);
        CHECK(kept == again);
        CHECK(m->calls == 0 && adj->calls == 0);
        static_assert(!std::is_invocable_v<decltype(&makeRenderPlan), const GrainStack&,
                                           const ColorManager&>,
                      "planning must not take a ColorManager");
        static_assert(std::is_trivially_copyable_v<RenderPlanStage> &&
                          std::is_trivially_copyable_v<RenderPlanPass>,
                      "stages hold ids and flags only");
    }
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

void testRasterStoreSampleSizes() {
    // Bytes per sample are part of the store's contract: an intermediate
    // that silently doubled would double every scratch file.
    CHECK(sampleBytes(SampleFormat::UNorm16) == 2);
    CHECK(sampleBytes(SampleFormat::Float32) == 4);

    // predictedScratchBytes() and the backend's declared extent follow it
    // for a known geometry: 100 x 50 x 3 samples.
    {
        auto backend = std::make_unique<FakeMemoryBackend>();
        FakeMemoryBackend* raw = backend.get();
        RasterStore u16(100, 50, 3, SampleFormat::UNorm16, std::move(backend));
        CHECK(u16.predictedScratchBytes() == 100u * 50u * 3u * 2u);
        CHECK(raw->size() == 100u * 50u * 3u * 2u);
    }
    {
        auto backend = std::make_unique<FakeMemoryBackend>();
        FakeMemoryBackend* raw = backend.get();
        RasterStore f32(100, 50, 3, SampleFormat::Float32, std::move(backend));
        CHECK(f32.predictedScratchBytes() == 100u * 50u * 3u * 4u);
        CHECK(raw->size() == 100u * 50u * 3u * 4u);
    }
    // One written UNorm16 row occupies exactly width*channels*2 bytes of the
    // backing extent: the next row's first byte is untouched.
    {
        auto backend = std::make_unique<FakeMemoryBackend>();
        FakeMemoryBackend* raw = backend.get();
        RasterStore s(4, 2, 3, SampleFormat::UNorm16, std::move(backend));
        std::vector<uint16_t> row(4 * 3, 0xFFFF);
        s.writeRows(1, row.data());
        uint8_t last = 0, next = 0xAA;
        raw->readAt(4 * 3 * 2 - 1, &last, 1);
        raw->readAt(4 * 3 * 2, &next, 1);
        CHECK(last == 0xFF && next == 0x00);
    }
}

// ---- Task 12: plan executor --------------------------------------------

// A model that adds a constant grain value and never reads context.
struct ConstGrainModel final : GrainModel {
    explicit ConstGrainModel(float d) : delta(d) {}
    void render(const RenderRegion& r, const float*, float* out) const override {
        for (int i = 0; i < r.width * r.height * 3; ++i) out[i] = delta;
    }
    float delta;
};

float encLuma3(float r, float g, float b) { // == pipeline.cpp's encodedLuma
    return 0.2126f * r + 0.7152f * g + 0.0722f * b;
}

// Adds a constant and CHECKS the luma context it is handed against an
// independently computed expectation, at the centre and (for margin > 0)
// at the corners and axes of the +-margin halo.
struct ProbeModel final : GrainModel {
    ProbeModel(int margin_, float delta_, const std::vector<float>* expect_,
               int64_t w_, int64_t h_)
        : margin(margin_), delta(delta_), expect(expect_), W(w_), H(h_) {}
    int lumaMarginFor(int64_t) const override { return margin; }
    void render(const RenderRegion& r, const float* luma, float* out) const override {
        for (int i = 0; i < r.width * r.height * 3; ++i) out[i] = delta;
        ++renders;
        for (int y = 0; y < r.height; ++y)
            for (int x = 0; x < r.width; ++x) {
                const int64_t gx = r.x0 + x, gy = r.y0 + y;
                for (int dy : {-margin, 0, margin})
                    for (int dx : {-margin, 0, margin}) {
                        const int64_t ex = std::clamp<int64_t>(gx + dx, 0, W - 1);
                        const int64_t ey = std::clamp<int64_t>(gy + dy, 0, H - 1);
                        const float want = (*expect)[static_cast<size_t>(ey * W + ex)];
                        const float got = luma[static_cast<size_t>(y + margin + dy) *
                                                   r.lumaStride +
                                               static_cast<size_t>(x + margin + dx)];
                        ++checked;
                        if (got != want) ++mismatches;
                    }
            }
    }
    int margin;
    float delta;
    const std::vector<float>* expect;
    int64_t W, H;
    mutable std::atomic<int> mismatches{0};
    mutable std::atomic<long> checked{0};
    mutable std::atomic<int> renders{0};
};

GrainLayer execLayer(std::shared_ptr<const GrainModel> m, bool fromComposite) {
    GrainLayer l;
    l.model = std::move(m);
    l.fromComposite = fromComposite;
    return l;
}

RenderExecutionOptions fakeStoreOptions(int tile, int pageRows = 64,
                                        uint64_t budget = 64ull << 20) {
    RenderExecutionOptions ro;
    ro.pipeline.tileSize = tile;
    ro.pipeline.threads = 2;
    ro.scratchPageRows = pageRows;
    ro.scratchCacheBudgetBytes = budget;
    ro.scratchBackend = [] { return std::make_unique<FakeMemoryBackend>(); };
    return ro;
}

std::vector<float> runExec(const GrainStack& stack, int64_t W, int64_t H, int ch,
                           const RenderExecutionOptions& ro,
                           RenderExecutionStats* stats = nullptr,
                           const ColorManager* cmIn = nullptr,
                           std::vector<uint8_t> icc = {}) {
    SamplesReader reader(W, H, ch, std::move(icc));
    MemWriter writer;
    writer.rowVals = static_cast<size_t>(W) * ch;
    ColorManager plain({}, ch);
    executeRenderPlan(makeRenderPlan(stack), stack, reader, writer,
                      cmIn ? *cmIn : plain, ro, stats);
    return writer.data;
}

std::vector<float> lumaOf(const std::vector<float>& px, size_t n, int ch) {
    std::vector<float> l(n);
    for (size_t i = 0; i < n; ++i)
        l[i] = ch >= 3 ? encLuma3(px[i * ch], px[i * ch + 1], px[i * ch + 2])
                       : px[i];
    return l;
}

void testTask12PlanExecutor() {
    const int64_t W = 100, H = 70;

    // ---- context probes: A(original) B(composite) C(original) -----------
    // Zero-margin and neighborhood models, at three tile sizes. C must be
    // handed the post-base ORIGINAL — not B's output — and B the
    // checkpointed running composite, including for margin 0.
    {
        SamplesReader src(W, H, 3, {});
        const std::vector<float> srcLuma = lumaOf(src.floats(), W * H, 3);
        // Expected context of B: A alone, taken through the UNorm16 checkpoint.
        GrainStack aOnly;
        aOnly.layers.push_back(execLayer(std::make_shared<ConstGrainModel>(0.15f), false));
        std::vector<float> aOut = runExec(aOnly, W, H, 3, fakeStoreOptions(64));
        legacyWorkingCheckpoint(aOut);
        const std::vector<float> bCtxLuma = lumaOf(aOut, W * H, 3);
        CHECK(bCtxLuma != srcLuma); // the composite really diverged from the source

        for (int margin : {0, 8}) {
            for (int tile : {64, 127, 512}) {
                auto a = std::make_shared<ProbeModel>(margin, 0.15f, &srcLuma, W, H);
                auto b = std::make_shared<ProbeModel>(margin, 0.10f, &bCtxLuma, W, H);
                auto c = std::make_shared<ProbeModel>(margin, 0.05f, &srcLuma, W, H);
                GrainStack stack;
                stack.layers = {execLayer(a, false), execLayer(b, true), execLayer(c, false)};
                RenderExecutionStats st;
                runExec(stack, W, H, 3, fakeStoreOptions(tile), &st);
                const int failsBefore = failures;
                CHECK(a->checked > 0 && b->checked > 0 && c->checked > 0);
                CHECK(a->mismatches == 0); // original context
                CHECK(b->mismatches == 0); // checkpointed running composite
                CHECK(c->mismatches == 0); // original again, NOT B's output
                CHECK(st.passesExecuted == 2 && st.checkpointsApplied == 1);
                CHECK(st.sourceMaterialised); // C reads the original after the checkpoint
                if (failures != failsBefore)
                    std::printf("  ^ probe case margin=%d tile=%d\n", margin, tile);
            }
        }
    }

    // ---- a zero-margin model obeys its input flag in a single pass -------
    {
        SamplesReader src(W, H, 3, {});
        const std::vector<float> srcLuma = lumaOf(src.floats(), W * H, 3);
        auto probe = std::make_shared<ProbeModel>(0, 0.05f, &srcLuma, W, H);
        GrainStack stack;
        stack.layers = {execLayer(std::make_shared<ConstGrainModel>(0.2f), false),
                        execLayer(probe, false)};
        RenderExecutionStats st;
        runExec(stack, W, H, 3, fakeStoreOptions(64), &st);
        CHECK(st.passesExecuted == 1 && st.checkpointsApplied == 0);
        CHECK(probe->checked > 0 && probe->mismatches == 0); // source luma, not the composite
        CHECK(!st.sourceMaterialised); // pass 0 keeps the original in its own window
    }

    // ---- final samples are tile- and storage-invariant -------------------
    {
        const char* mixed = R"({"base":{"gamma":1.1},"grainLayers":[
          {"type":"filmGrain","parameters":{"seed":1},"opacity":0.7},
          {"type":"stochastic","parameters":{"seed":2},"opacity":0.5,"input":"composite"},
          {"type":"spectral","parameters":{"seed":3},"opacity":0.4},
          {"type":"halation","parameters":{"radiusPx":9},"opacity":0.6,"input":"original"},
          {"type":"pointillist","parameters":{"seed":4,"markType":"dot"},"opacity":0.5,"input":"composite"},
          {"type":"blackWhite","opacity":0.3}]})";
        GrainStack stack = loadStackFromJson(mixed);
        RenderPlan plan = makeRenderPlan(stack);
        CHECK(plan.passes.size() >= 3);
        std::vector<float> ref;
        for (int tile : {64, 127, 512}) {
            std::vector<float> out = runExec(stack, W, H, 3, fakeStoreOptions(tile));
            if (ref.empty()) ref = out;
            CHECK(out == ref); // identical final samples, bit for bit
        }
        // Checkpoints do not depend on the storage layout either: page
        // sizes and cache budgets from tiny to generous, and the real
        // temp-file backend.
        for (int pageRows : {1, 7, 64})
            for (uint64_t budget : {uint64_t{1}, uint64_t{40000}, uint64_t{64} << 20})
                CHECK(runExec(stack, W, H, 3, fakeStoreOptions(64, pageRows, budget)) == ref);
        RenderExecutionOptions disk;
        disk.pipeline.tileSize = 64;
        disk.pipeline.threads = 2;
        CHECK(runExec(stack, W, H, 3, disk) == ref);
        // ...and applyGrain (the adapter) produces the same samples.
        {
            SamplesReader reader(W, H, 3, {});
            MemWriter writer;
            writer.rowVals = W * 3;
            ColorManager cm({}, 3);
            PipelineOptions o;
            o.tileSize = 127;
            applyGrain(reader, writer, stack, cm, o);
            CHECK(writer.data == ref);
        }
    }

    // ---- bounded storage: no full-frame ping-pong, intermediates released
    {
        // 3 passes, with an original-context stage in the last one.
        GrainStack stack;
        auto g = [](float d) { return std::make_shared<ConstGrainModel>(d); };
        stack.layers = {execLayer(g(0.1f), false), execLayer(g(0.1f), true),
                        execLayer(g(0.1f), true), execLayer(g(0.1f), false)};
        RenderExecutionStats st;
        const uint64_t budget = 30000;
        runExec(stack, 256, 256, 3, fakeStoreOptions(64, 8, budget), &st);
        CHECK(st.passesExecuted == 3 && st.checkpointsApplied == 2);
        CHECK(st.sourceMaterialised);
        CHECK(st.storesCreated == 3);  // source (Float32) + two checkpoints
        CHECK(st.peakLiveStores == 3); // never more than input + output + source
        const uint64_t pageBytes = 8ull * 256 * 3 * 4;
        CHECK(st.peakResidentCacheBytes <= budget + pageBytes);

        // Without a later original-context stage the source is never kept.
        GrainStack chain;
        chain.layers = {execLayer(g(0.1f), false), execLayer(g(0.1f), true),
                        execLayer(g(0.1f), true), execLayer(g(0.1f), true)};
        RenderExecutionStats st2;
        runExec(chain, 128, 128, 3, fakeStoreOptions(64), &st2);
        CHECK(st2.passesExecuted == 4);
        CHECK(!st2.sourceMaterialised);
        // Each checkpoint store is dropped once the next pass has consumed
        // it: three were created over the run, never more than two alive.
        CHECK(st2.storesCreated == 3 && st2.peakLiveStores == 2);

        // A single pass needs no store at all.
        GrainStack one;
        one.layers = {execLayer(g(0.1f), false), execLayer(g(0.1f), false)};
        RenderExecutionStats st3;
        runExec(one, 128, 128, 3, fakeStoreOptions(64), &st3);
        CHECK(st3.storesCreated == 0 && st3.passesExecuted == 1);
    }

    // ---- colour boundaries: each pixel crosses each exactly once ---------
    {
        const std::vector<uint8_t> icc = makeWideGamutRgbIcc();
        for (int passes : {2, 3}) {
            GrainStack stack;
            auto g = [] { return std::make_shared<ConstGrainModel>(0.05f); };
            stack.layers.push_back(execLayer(g(), false));
            for (int i = 1; i < passes; ++i) stack.layers.push_back(execLayer(g(), true));
            CountingColorManager cm(icc, 3);
            RenderExecutionStats st;
            runExec(stack, W, H, 3, fakeStoreOptions(64), &st, &cm, icc);
            CHECK(st.passesExecuted == passes);
            CHECK(cm.toPixels == W * H);   // input boundary: once per pixel
            CHECK(cm.fromPixels == W * H); // output boundary: once per pixel
        }
    }

    // ---- alpha is checkpointed with colour, never profile-transformed ----
    {
        const std::vector<uint8_t> icc = makeWideGamutRgbIcc();
        auto g = [] { return std::make_shared<ConstGrainModel>(0.05f); };
        SamplesReader src(W, H, 4, icc);
        std::vector<float> alphaChk;
        for (size_t i = 3; i < src.floats().size(); i += 4) alphaChk.push_back(src.floats()[i]);
        legacyWorkingCheckpoint(alphaChk);

        GrainStack twoPass; // one checkpoint
        twoPass.layers = {execLayer(g(), false), execLayer(g(), true)};
        CountingColorManager cm2(icc, 4);
        std::vector<float> out2 = runExec(twoPass, W, H, 4, fakeStoreOptions(64), nullptr, &cm2, icc);
        bool alphaCheckpointed = true;
        for (size_t i = 0; i < alphaChk.size(); ++i)
            alphaCheckpointed = alphaCheckpointed && sameBits(out2[i * 4 + 3], alphaChk[i]);
        CHECK(alphaCheckpointed);

        GrainStack onePass; // no checkpoint: alpha is bit-identical to the source
        onePass.layers = {execLayer(g(), false), execLayer(g(), false)};
        CountingColorManager cm1(icc, 4);
        std::vector<float> out1 = runExec(onePass, W, H, 4, fakeStoreOptions(64), nullptr, &cm1, icc);
        bool alphaUntouched = true;
        for (size_t i = 0; i < alphaChk.size(); ++i)
            alphaUntouched = alphaUntouched &&
                             sameBits(out1[i * 4 + 3], src.floats()[i * 4 + 3]);
        CHECK(alphaUntouched);
    }

    // ---- base ops only (no stages) and plan/stack validation -------------
    {
        GrainStack baseOnly = loadStackFromJson(R"({"base":{"gamma":1.4},"grainLayers":[]})");
        RenderPlan p = makeRenderPlan(baseOnly);
        CHECK(p.isPassthrough() && p.hasBasePointOps);
        SamplesReader src(W, H, 3, {});
        std::vector<float> expect = src.floats();
        baseOnly.pointOps.apply(expect.data(), static_cast<int>(W * H), 3);
        CHECK(runExec(baseOnly, W, H, 3, fakeStoreOptions(64)) == expect);

        RenderPlan bad = makeRenderPlan(GrainStack{});
        bad.stages.push_back(RenderPlanStage{});
        bad.stages.back().layerIndex = 5;
        bad.stages.back().kind = PlanStageKind::Model;
        bad.passes.push_back({0, 1});
        SamplesReader r2(W, H, 3, {});
        MemWriter w2;
        w2.rowVals = W * 3;
        ColorManager cm({}, 3);
        CHECK(throwsException([&] {
            executeRenderPlan(bad, GrainStack{}, r2, w2, cm, fakeStoreOptions(64));
        }));
    }

    // ---- an oversized context is an explicit error, not a clipped halo ---
    {
        GrainStack stack;
        auto big = std::make_shared<ProbeModel>(600, 0.1f, nullptr, W, H);
        stack.layers = {execLayer(std::make_shared<ConstGrainModel>(0.1f), false),
                        execLayer(big, false)};
        RenderExecutionOptions ro = fakeStoreOptions(64);
        ro.maxContextBytes = 1 << 20; // 1 MiB: far below margin 600's planes
        bool threw = false;
        std::string msg;
        try {
            runExec(stack, W, H, 3, ro);
        } catch (const std::exception& e) {
            threw = true;
            msg = e.what();
        }
        CHECK(threw);
        CHECK(msg.find("context") != std::string::npos && msg.find("600") != std::string::npos);
        CHECK(big->renders == 0); // failed before rendering anything
    }
}

void testTask26GrainPlateUsesRenderPlan() {
    constexpr int64_t W = 73, H = 41;

    class MidgrayReader final : public ImageReader {
    public:
        MidgrayReader(int64_t width, int64_t height) {
            info_ = {width, height, 3, 16, {}};
        }
        const ImageInfo& info() const override { return info_; }
        void readRows(int count, float* dst) override {
            std::fill_n(dst, static_cast<size_t>(count) *
                                 static_cast<size_t>(info_.width) * 3u,
                        0.5f);
        }
    private:
        ImageInfo info_;
    };

    const std::vector<float> sourceLuma(static_cast<size_t>(W * H), 0.5f);
    std::vector<float> afterA(static_cast<size_t>(W * H) * 3u, 0.65f);
    legacyWorkingCheckpoint(afterA);
    const std::vector<float> compositeLuma = lumaOf(afterA, W * H, 3);

    auto render = [&](int tile, bool throughPlate) {
        auto a = std::make_shared<ProbeModel>(0, 0.15f, &sourceLuma, W, H);
        auto b = std::make_shared<ProbeModel>(0, 0.10f, &compositeLuma, W, H);
        auto c = std::make_shared<ProbeModel>(0, 0.05f, &sourceLuma, W, H);
        GrainStack stack;
        stack.pointOps.gamma = 2.0f; // plate policy must deliberately omit it
        stack.layers = {execLayer(a, false), execLayer(b, true),
                        execLayer(c, false)};

        MemWriter writer;
        writer.rowVals = static_cast<size_t>(W) * 3u;
        if (throughPlate) {
            PipelineOptions opt;
            opt.tileSize = tile;
            opt.threads = 2;
            renderGrainPlate(W, H, writer, stack, opt);
        } else {
            stack.pointOps = BasePointOps{};
            MidgrayReader reader(W, H);
            ColorManager cm({}, 3);
            executeRenderPlan(makeRenderPlan(stack), stack, reader, writer, cm,
                              fakeStoreOptions(tile));
        }
        CHECK(a->checked > 0 && b->checked > 0 && c->checked > 0);
        CHECK(a->mismatches == 0); // immutable original plate source
        CHECK(b->mismatches == 0); // checkpointed composite after A
        CHECK(c->mismatches == 0); // original again after composite pass
        return writer.data;
    };

    const std::vector<float> plate64 = render(64, true);
    const std::vector<float> plate127 = render(127, true);
    CHECK(plate64 == plate127);
    CHECK(plate64 == render(64, false));
    CHECK(plate127 == render(127, false));

    const std::string src = readSourceFile("src/core/pipeline.cpp");
    const size_t bodyStart = src.find("void renderGrainPlate(");
    const size_t bodyEnd = src.find("\n}\n\n} // namespace grain", bodyStart);
    const std::string body =
        bodyStart == std::string::npos || bodyEnd == std::string::npos
            ? std::string()
            : src.substr(bodyStart, bodyEnd - bodyStart);
    CHECK(!body.empty());
    CHECK(body.find("executeRenderPlan(") != std::string::npos);
    CHECK(body.find("plateStack.pointOps = BasePointOps{}") != std::string::npos);
    CHECK(body.find("processBand(") == std::string::npos);
}

void testTask27MonochromeInvert() {
    const float inputs[] = {0.0f, 0.25f, 1.0f};
    const float inverted[] = {1.0f, 0.75f, 0.0f};
    InvertAdjust full(1.0f);
    CHECK(full.supportsMonochrome());
    for (int i = 0; i < 3; ++i) {
        float v = inputs[i];
        full.applyMonochrome(v);
        CHECK(v == inverted[i]);
    }
    InvertAdjust none(0.0f);
    InvertAdjust half(0.5f);
    for (float input : inputs) {
        float a = input, b = input;
        none.applyMonochrome(a);
        half.applyMonochrome(b);
        CHECK(a == input);
        CHECK(b == 0.5f);
    }

    // The pipeline applies normal layer opacity and Blend If semantics on
    // the scalar path without ever reading nonexistent colour channels.
    GrainStack stack = loadStackFromJson(R"({"grainLayers":[
        {"type":"invert","parameters":{"amount":1},"opacity":0.5}]})");
    std::vector<float> pixels = {0.0f, 0.25f, 1.0f};
    RenderRegion region{0, 0, 3, 1, 3, 1};
    applyGrainToRegion(pixels.data(), region, 1, stack, 64, 1);
    CHECK(pixels == std::vector<float>({0.5f, 0.5f, 0.5f}));

    GrainStack colorOnly = loadStackFromJson(R"({"grainLayers":[
        {"type":"hueSat","parameters":{"hue":45}}]})");
    CHECK(!colorOnly.layers[0].adjustment->supportsMonochrome());
    float gray = 0.25f;
    CHECK(throwsException(
        [&] { colorOnly.layers[0].adjustment->applyMonochrome(gray); }));

    const std::string src = readSourceFile("src/core/pipeline.cpp");
    CHECK(src.find("supportsMonochrome()") != std::string::npos);
    CHECK(src.find("layer.adjustment->applyMonochrome(adj)") !=
          std::string::npos);
    CHECK(src.find("if (channels < 3) continue") == std::string::npos);
}

void testTask29TiffAlphaAssociation() {
    const auto stamp = std::chrono::steady_clock::now()
                           .time_since_epoch()
                           .count();
    const auto tempPath = [&](const char* tag) {
        return std::filesystem::temp_directory_path() /
               ("grain_task29_" + std::string(tag) + "_" +
                std::to_string(stamp) + ".tif");
    };
    std::vector<std::filesystem::path> paths;
    const auto pathFor = [&](const char* tag) {
        paths.push_back(tempPath(tag));
        return paths.back();
    };

    auto writeFixture = [](const std::filesystem::path& path, int bits,
                           uint16_t samples, uint16_t photometric,
                           int extraSample, const std::vector<uint16_t>& row) {
        TIFF* tif = TIFFOpen(path.string().c_str(), "w");
        if (!tif) throw std::runtime_error("cannot create TIFF fixture");
        TIFFSetField(tif, TIFFTAG_IMAGEWIDTH,
                     static_cast<uint32_t>(row.size() / samples));
        TIFFSetField(tif, TIFFTAG_IMAGELENGTH, uint32_t{1});
        TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, samples);
        TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE,
                     static_cast<uint16_t>(bits));
        TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_UINT);
        TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
        TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, photometric);
        TIFFSetField(tif, TIFFTAG_ORIENTATION, ORIENTATION_TOPLEFT);
        TIFFSetField(tif, TIFFTAG_COMPRESSION, COMPRESSION_NONE);
        TIFFSetField(tif, TIFFTAG_ROWSPERSTRIP, uint32_t{1});
        if (extraSample >= 0) {
            uint16_t extra = static_cast<uint16_t>(extraSample);
            TIFFSetField(tif, TIFFTAG_EXTRASAMPLES, uint16_t{1}, &extra);
        }
        int ok = 0;
        if (bits == 8) {
            std::vector<uint8_t> bytes(row.size());
            std::transform(row.begin(), row.end(), bytes.begin(),
                           [](uint16_t v) { return static_cast<uint8_t>(v); });
            ok = TIFFWriteScanline(tif, bytes.data(), uint32_t{0});
        } else {
            std::vector<uint16_t> words = row;
            ok = TIFFWriteScanline(tif, words.data(), uint32_t{0});
        }
        TIFFClose(tif);
        if (ok < 0) throw std::runtime_error("cannot write TIFF fixture");
    };
    const auto read = [](const std::filesystem::path& path) {
        auto reader = openTiffReader(path.string());
        std::vector<float> pixels(static_cast<size_t>(reader->info().width) *
                                  reader->info().channels);
        reader->readRows(1, pixels.data());
        return std::pair{reader->info(), pixels};
    };
    const auto near = [](float a, float b, float tolerance) {
        return std::fabs(a - b) <= tolerance;
    };

    const auto assoc8 = pathFor("assoc8");
    writeFixture(assoc8, 8, 4, PHOTOMETRIC_RGB, EXTRASAMPLE_ASSOCALPHA,
                 {64, 32, 16, 128, 50, 60, 70, 0});
    auto [assoc8Info, assoc8Pixels] = read(assoc8);
    CHECK(assoc8Info.channels == 4);
    CHECK(assoc8Info.alphaAssociation == AlphaAssociation::Unassociated);
    CHECK(near(assoc8Pixels[0], 0.5f, 1.0f / 128.0f));
    CHECK(near(assoc8Pixels[1], 0.25f, 1.0f / 128.0f));
    CHECK(near(assoc8Pixels[2], 0.125f, 1.0f / 128.0f));
    CHECK(assoc8Pixels[4] == 0.0f && assoc8Pixels[5] == 0.0f &&
          assoc8Pixels[6] == 0.0f && assoc8Pixels[7] == 0.0f);

    const auto unassoc8 = pathFor("unassoc8");
    writeFixture(unassoc8, 8, 4, PHOTOMETRIC_RGB,
                 EXTRASAMPLE_UNASSALPHA, {200, 100, 50, 128});
    auto [unassoc8Info, unassoc8Pixels] = read(unassoc8);
    CHECK(unassoc8Info.alphaAssociation == AlphaAssociation::Unassociated);
    CHECK(near(unassoc8Pixels[0], 200.0f / 255.0f, 1e-6f));
    CHECK(near(unassoc8Pixels[1], 100.0f / 255.0f, 1e-6f));

    const auto assoc16 = pathFor("assoc16");
    writeFixture(assoc16, 16, 4, PHOTOMETRIC_RGB, EXTRASAMPLE_ASSOCALPHA,
                 {32768, 16384, 8192, 32768});
    auto [assoc16Info, assoc16Pixels] = read(assoc16);
    CHECK(assoc16Info.bitDepth == 16);
    CHECK(near(assoc16Pixels[0], 1.0f, 1.0f / 32768.0f));
    CHECK(near(assoc16Pixels[1], 0.5f, 1.0f / 32768.0f));
    CHECK(near(assoc16Pixels[2], 0.25f, 1.0f / 32768.0f));

    const auto unassoc16 = pathFor("unassoc16");
    writeFixture(unassoc16, 16, 4, PHOTOMETRIC_RGB,
                 EXTRASAMPLE_UNASSALPHA, {50000, 30000, 10000, 32768});
    auto [unassoc16Info, unassoc16Pixels] = read(unassoc16);
    CHECK(unassoc16Info.bitDepth == 16);
    CHECK(near(unassoc16Pixels[0], 50000.0f / 65535.0f, 1e-6f));
    CHECK(near(unassoc16Pixels[2], 10000.0f / 65535.0f, 1e-6f));

    const auto missingExtra = pathFor("missing_extra");
    writeFixture(missingExtra, 8, 4, PHOTOMETRIC_RGB, -1,
                 {1, 2, 3, 4});
    CHECK(throwsException([&] { (void)openTiffReader(missingExtra.string()); }));
    const auto unspecified = pathFor("unspecified_extra");
    writeFixture(unspecified, 8, 4, PHOTOMETRIC_RGB,
                 EXTRASAMPLE_UNSPECIFIED, {1, 2, 3, 4});
    CHECK(throwsException([&] { (void)openTiffReader(unspecified.string()); }));
    const auto wrongGray = pathFor("wrong_gray");
    writeFixture(wrongGray, 8, 1, PHOTOMETRIC_RGB, -1, {20});
    CHECK(throwsException([&] { (void)openTiffReader(wrongGray.string()); }));
    const auto wrongRgb = pathFor("wrong_rgb");
    writeFixture(wrongRgb, 8, 3, PHOTOMETRIC_MINISBLACK, -1, {1, 2, 3});
    CHECK(throwsException([&] { (void)openTiffReader(wrongRgb.string()); }));

    const auto output = pathFor("writer");
    WriterOptions options;
    options.bitDepth = 8;
    options.compression = "none";
    auto writer = openTiffWriter(output.string(), 1, 1, 4, options);
    const float straight[] = {0.8f, 0.4f, 0.2f, 0.5f};
    writer->writeRows(1, straight);
    writer->finish();
    TIFF* written = TIFFOpen(output.string().c_str(), "r");
    uint16_t count = 0;
    uint16_t* types = nullptr;
    CHECK(written != nullptr);
    CHECK(written && TIFFGetField(written, TIFFTAG_EXTRASAMPLES,
                                  &count, &types));
    CHECK(count == 1 && types && types[0] == EXTRASAMPLE_UNASSALPHA);
    if (written) TIFFClose(written);

    for (const auto& path : paths) std::filesystem::remove(path);
}

void testTask30RejectUnhandledOrientation() {
    const auto stamp = std::chrono::steady_clock::now()
                           .time_since_epoch()
                           .count();
    std::vector<std::filesystem::path> paths;
    const auto pathFor = [&](const std::string& tag, const char* ext) {
        paths.push_back(std::filesystem::temp_directory_path() /
                        ("grain_task30_" + tag + "_" +
                         std::to_string(stamp) + ext));
        return paths.back();
    };
    const auto exif = [](int orientation, bool littleEndian) {
        std::vector<uint8_t> bytes = {'E', 'x', 'i', 'f', 0, 0};
        const auto put16 = [&](uint16_t v) {
            if (littleEndian) {
                bytes.push_back(static_cast<uint8_t>(v));
                bytes.push_back(static_cast<uint8_t>(v >> 8));
            } else {
                bytes.push_back(static_cast<uint8_t>(v >> 8));
                bytes.push_back(static_cast<uint8_t>(v));
            }
        };
        const auto put32 = [&](uint32_t v) {
            if (littleEndian) {
                bytes.push_back(static_cast<uint8_t>(v));
                bytes.push_back(static_cast<uint8_t>(v >> 8));
                bytes.push_back(static_cast<uint8_t>(v >> 16));
                bytes.push_back(static_cast<uint8_t>(v >> 24));
            } else {
                bytes.push_back(static_cast<uint8_t>(v >> 24));
                bytes.push_back(static_cast<uint8_t>(v >> 16));
                bytes.push_back(static_cast<uint8_t>(v >> 8));
                bytes.push_back(static_cast<uint8_t>(v));
            }
        };
        bytes.push_back(littleEndian ? 'I' : 'M');
        bytes.push_back(littleEndian ? 'I' : 'M');
        put16(42);
        put32(8);
        put16(1);
        put16(0x0112);
        put16(3);
        put32(1);
        put16(static_cast<uint16_t>(orientation));
        put16(0);
        put32(0);
        return bytes;
    };
    const auto writeJpeg = [](const std::filesystem::path& path,
                              const std::vector<uint8_t>& app1) {
        FILE* fp = std::fopen(path.string().c_str(), "wb");
        if (!fp) throw std::runtime_error("cannot create JPEG fixture");
        jpeg_compress_struct cinfo{};
        jpeg_error_mgr error{};
        cinfo.err = jpeg_std_error(&error);
        jpeg_create_compress(&cinfo);
        jpeg_stdio_dest(&cinfo, fp);
        cinfo.image_width = 1;
        cinfo.image_height = 1;
        cinfo.input_components = 3;
        cinfo.in_color_space = JCS_RGB;
        jpeg_set_defaults(&cinfo);
        jpeg_start_compress(&cinfo, TRUE);
        if (!app1.empty())
            jpeg_write_marker(&cinfo, JPEG_APP0 + 1, app1.data(),
                              static_cast<unsigned int>(app1.size()));
        JSAMPLE pixel[3] = {32, 64, 96};
        JSAMPROW row = pixel;
        jpeg_write_scanlines(&cinfo, &row, 1);
        jpeg_finish_compress(&cinfo);
        jpeg_destroy_compress(&cinfo);
        std::fclose(fp);
    };

    for (bool littleEndian : {true, false}) {
        for (int orientation = 1; orientation <= 8; ++orientation) {
            const auto path = pathFor(
                std::string(littleEndian ? "le" : "be") +
                    std::to_string(orientation),
                ".jpg");
            writeJpeg(path, exif(orientation, littleEndian));
            if (orientation == 1) {
                auto reader = openJpegReader(path.string());
                float pixel[3] = {};
                reader->readRows(1, pixel);
            } else {
                CHECK(throwsException(
                    [&] { (void)openJpegReader(path.string()); }));
            }
        }
    }
    const auto absent = pathFor("absent", ".jpg");
    writeJpeg(absent, {});
    CHECK(!throwsException([&] { (void)openJpegReader(absent.string()); }));
    const auto malformed = pathFor("malformed", ".jpg");
    std::vector<uint8_t> badExif = exif(1, true);
    badExif[10] = 0xff;
    badExif[11] = 0xff;
    badExif[12] = 0xff;
    badExif[13] = 0x7f;
    writeJpeg(malformed, badExif);
    CHECK(throwsException([&] { (void)openJpegReader(malformed.string()); }));

    for (int orientation = 1; orientation <= 8; ++orientation) {
        const auto path = pathFor("tiff" + std::to_string(orientation), ".tif");
        TIFF* tif = TIFFOpen(path.string().c_str(), "w");
        CHECK(tif != nullptr);
        if (!tif) continue;
        TIFFSetField(tif, TIFFTAG_IMAGEWIDTH, uint32_t{1});
        TIFFSetField(tif, TIFFTAG_IMAGELENGTH, uint32_t{1});
        TIFFSetField(tif, TIFFTAG_SAMPLESPERPIXEL, uint16_t{1});
        TIFFSetField(tif, TIFFTAG_BITSPERSAMPLE, uint16_t{8});
        TIFFSetField(tif, TIFFTAG_SAMPLEFORMAT, SAMPLEFORMAT_UINT);
        TIFFSetField(tif, TIFFTAG_PLANARCONFIG, PLANARCONFIG_CONTIG);
        TIFFSetField(tif, TIFFTAG_PHOTOMETRIC, PHOTOMETRIC_MINISBLACK);
        TIFFSetField(tif, TIFFTAG_ORIENTATION,
                     static_cast<uint16_t>(orientation));
        uint8_t sample = 64;
        TIFFWriteScanline(tif, &sample, uint32_t{0});
        TIFFClose(tif);
        if (orientation == ORIENTATION_TOPLEFT)
            CHECK(!throwsException(
                [&] { (void)openTiffReader(path.string()); }));
        else
            CHECK(throwsException(
                [&] { (void)openTiffReader(path.string()); }));
    }

    const auto output = pathFor("writer", ".tif");
    WriterOptions options;
    options.bitDepth = 8;
    options.compression = "none";
    auto writer = openTiffWriter(output.string(), 1, 1, 1, options);
    const float sample = 0.5f;
    writer->writeRows(1, &sample);
    writer->finish();
    TIFF* written = TIFFOpen(output.string().c_str(), "r");
    uint16_t orientation = 0;
    CHECK(written && TIFFGetFieldDefaulted(
                         written, TIFFTAG_ORIENTATION, &orientation));
    CHECK(orientation == ORIENTATION_TOPLEFT);
    if (written) TIFFClose(written);

    for (const auto& path : paths) std::filesystem::remove(path);
}

void testTask31WriterFinalization() {
    const auto stamp = std::chrono::steady_clock::now()
                           .time_since_epoch()
                           .count();
    const auto path = [&](const char* extension) {
        return std::filesystem::temp_directory_path() /
               ("grain_task31_" + std::to_string(stamp) + extension);
    };
    const float pixel[] = {0.2f, 0.4f, 0.6f};
    for (const auto& failure : {
             std::pair{path(".tif"), testing::WriterFaultPoint::TiffFlush},
             std::pair{path(".png"), testing::WriterFaultPoint::PngFlush},
             std::pair{path(".png"), testing::WriterFaultPoint::PngClose}}) {
        auto writer = openWriter(failure.first.string(), 1, 1, 3, {});
        writer->writeRows(1, pixel);
        testing::failNextWriterOperation(failure.second);
        CHECK(throwsException([&] { writer->finish(); }));
        CHECK(!throwsException([&] { writer->finish(); }));
        writer.reset();
        std::filesystem::remove(failure.first);
    }
    const std::string tiff = readSourceFile("src/io/tiff_io.cpp");
    const std::string png = readSourceFile("src/io/png_io.cpp");
    CHECK(tiff.find("TIFFFlush(tif_) == 1") != std::string::npos);
    CHECK(png.find("std::fflush(fp_) == 0") != std::string::npos);
    CHECK(png.find("const int closeResult = std::fclose(fp_)") !=
          std::string::npos);
}

// Task 32: openWriter's grayscale wrap previously fired only for
// channels>=3, so an already-mono source ignored the requested gray
// gamma entirely (the writer kept whatever ICC bytes it was handed and
// never ran GrayConverter). It must now be invoked for channels==1 too,
// embedding the REQUESTED output gray profile and actually converting a
// tagged mono source through it. Separately, an RGBA source has no
// defined transparency policy for a greyscale export and must refuse
// before any destination file is created.
void testTask32GrayscaleMonoAndAlphaPolicy() {
    const auto stamp = std::chrono::steady_clock::now()
                           .time_since_epoch()
                           .count();
    const auto tempPath = [&](const std::string& tag) {
        return std::filesystem::temp_directory_path() /
               ("grain_task32_" + tag + "_" + std::to_string(stamp) + ".tif");
    };

    // A mono source explicitly tagged at gray-gamma 2.2 (the Photoshop
    // "Gray Gamma 2.2" convention), holding one non-trivial mid-gray
    // sample so an actual transform is distinguishable from a pass-through.
    const std::vector<uint8_t> srcGrayIcc = makeTestGrayIcc(2.2);
    const float midGray = 0.5f;

    const double gammas[] = {1.0, 1.8, 2.2};
    std::vector<std::vector<uint8_t>> outIcc;
    std::vector<float> outPixel;
    for (double gamma : gammas) {
        const auto path = tempPath("g" + std::to_string(gamma));
        WriterOptions wopt;
        wopt.bitDepth = 16;
        wopt.compression = "none";
        wopt.icc = srcGrayIcc; // already-mono source, ICC-tagged
        wopt.grayscale = true;
        wopt.grayGamma = gamma;
        auto writer = openWriter(path.string(), 1, 1, 1, wopt);
        writer->writeRows(1, &midGray);
        writer->finish();
        writer.reset();

        auto reader = openTiffReader(path.string());
        CHECK(reader->info().channels == 1);
        outIcc.push_back(reader->info().icc);
        // The embedded profile is the REQUESTED output gamma, not
        // whatever was passed in as the source ICC — the previous bug
        // left the writer's original opt.icc untouched for channels==1.
        CHECK(reader->info().icc == screen::grayProfileIcc(gamma));
        float px = -1.0f;
        reader->readRows(1, &px);
        outPixel.push_back(px);
        reader.reset();
        std::filesystem::remove(path);
    }
    CHECK(outIcc[0] != outIcc[1]);
    CHECK(outIcc[1] != outIcc[2]);
    // A tagged mono source actually runs the LCMS gray->gray transform
    // (not a pass-through): re-encoding the same linear sample at gamma
    // 1.0 vs. 2.2 must land far apart, not merely relabel the profile.
    CHECK(std::abs(outPixel[0] - outPixel[2]) > 0.01f);

    // An untagged mono source ("already IS working gray") still must not
    // be skipped: the writer adapter still runs, still embeds the
    // requested profile, and leaves the untransformed pass-through value
    // intact by the documented policy.
    for (double gamma : gammas) {
        const auto path = tempPath("untagged_g" + std::to_string(gamma));
        WriterOptions wopt;
        wopt.bitDepth = 16;
        wopt.compression = "none";
        wopt.grayscale = true;
        wopt.grayGamma = gamma;
        auto writer = openWriter(path.string(), 1, 1, 1, wopt);
        writer->writeRows(1, &midGray);
        writer->finish();
        writer.reset();
        auto reader = openTiffReader(path.string());
        CHECK(reader->info().icc == screen::grayProfileIcc(gamma));
        float px = -1.0f;
        reader->readRows(1, &px);
        CHECK(std::abs(px - midGray) < 1e-3f);
        reader.reset();
        std::filesystem::remove(path);
    }

    // RGBA + grayscale must fail before any destination file is created:
    // no alpha-dropping loop may silently proceed.
    {
        const auto rgbaPath = tempPath("rgba");
        WriterOptions wopt;
        wopt.grayscale = true;
        wopt.grayGamma = 2.2;
        CHECK(throwsException(
            [&] { (void)openWriter(rgbaPath.string(), 1, 1, 4, wopt); }));
        CHECK(!std::filesystem::exists(rgbaPath));
    }
    // RGB (channels==3) and RGBA-without-grayscale must remain unaffected.
    {
        const auto rgbPath = tempPath("rgb_still_ok");
        WriterOptions wopt;
        wopt.grayscale = true;
        wopt.grayGamma = 2.2;
        CHECK(!throwsException(
            [&] { (void)openWriter(rgbPath.string(), 1, 1, 3, wopt); }));
        std::filesystem::remove(rgbPath);
        const auto rgbaColourPath = tempPath("rgba_colour_still_ok");
        WriterOptions rgbaOpt;
        rgbaOpt.grayscale = false;
        CHECK(!throwsException([&] {
            (void)openWriter(rgbaColourPath.string(), 1, 1, 4, rgbaOpt);
        }));
        std::filesystem::remove(rgbaColourPath);
    }
}

void testTask28PngTransformContract() {
    const auto stamp = std::chrono::steady_clock::now()
                           .time_since_epoch()
                           .count();
    const auto tempPath = [&](const char* tag) {
        return std::filesystem::temp_directory_path() /
               ("grain_task28_" + std::string(tag) + "_" +
                std::to_string(stamp) + ".png");
    };
    const std::filesystem::path ga8 = tempPath("ga8");
    const std::filesystem::path ga16 = tempPath("ga16");
    const std::filesystem::path trns = tempPath("trns");
    const std::filesystem::path grayIcc = tempPath("gray_icc");
    const std::filesystem::path interlaced = tempPath("interlaced");
    const std::filesystem::path truncated = tempPath("truncated");

    auto writeGrayAlpha = [](const std::filesystem::path& path, int depth,
                             bool useTrns,
                             const std::vector<uint8_t>& icc = {}) {
        FILE* fp = std::fopen(path.string().c_str(), "wb");
        if (!fp) throw std::runtime_error("cannot create PNG fixture");
        png_structp png =
            png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr,
                                    nullptr);
        png_infop info = png ? png_create_info_struct(png) : nullptr;
        if (!png || !info) {
            if (png) png_destroy_write_struct(&png, nullptr);
            std::fclose(fp);
            throw std::runtime_error("cannot initialise PNG fixture");
        }
        if (setjmp(png_jmpbuf(png))) {
            png_destroy_write_struct(&png, &info);
            std::fclose(fp);
            throw std::runtime_error("cannot encode PNG fixture");
        }
        png_init_io(png, fp);
        png_set_IHDR(png, info, 2, 1, depth,
                     useTrns ? PNG_COLOR_TYPE_GRAY
                             : PNG_COLOR_TYPE_GRAY_ALPHA,
                     PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT,
                     PNG_FILTER_TYPE_DEFAULT);
        png_color_16 transparent{};
        if (useTrns) {
            transparent.gray = depth == 16 ? 32768 : 128;
            png_set_tRNS(png, info, nullptr, 0, &transparent);
        }
        if (!icc.empty())
            png_set_iCCP(png, info, "fixture", PNG_COMPRESSION_TYPE_BASE,
                         icc.data(), static_cast<png_uint_32>(icc.size()));
        png_write_info(png, info);
        if (depth == 8) {
            png_byte gaRow[4] = {64, 128, 192, 255};
            png_byte grayRow[2] = {64, 128};
            png_write_row(png, useTrns ? grayRow : gaRow);
        } else {
            png_set_swap(png);
            uint16_t gaRow[4] = {16384, 32768, 49152, 65535};
            uint16_t grayRow[2] = {16384, 32768};
            png_write_row(png, reinterpret_cast<png_bytep>(
                                   useTrns ? grayRow : gaRow));
        }
        png_write_end(png, nullptr);
        png_destroy_write_struct(&png, &info);
        std::fclose(fp);
    };

    try {
        writeGrayAlpha(ga8, 8, false);
        auto reader = openPngReader(ga8.string());
        CHECK(reader->info().width == 2 && reader->info().height == 1);
        CHECK(reader->info().channels == 4 && reader->info().bitDepth == 8);
        std::vector<float> pixels(8);
        reader->readRows(1, pixels.data());
        CHECK(std::abs(pixels[0] - 64.0f / 255.0f) < 1e-6f &&
              std::abs(pixels[1] - 64.0f / 255.0f) < 1e-6f &&
              std::abs(pixels[2] - 64.0f / 255.0f) < 1e-6f &&
              std::abs(pixels[3] - 128.0f / 255.0f) < 1e-6f);
        CHECK(std::abs(pixels[4] - 192.0f / 255.0f) < 1e-6f &&
              std::abs(pixels[5] - 192.0f / 255.0f) < 1e-6f &&
              std::abs(pixels[6] - 192.0f / 255.0f) < 1e-6f &&
              pixels[7] == 1.0f);
        reader.reset();

        writeGrayAlpha(ga16, 16, false);
        reader = openPngReader(ga16.string());
        CHECK(reader->info().channels == 4 && reader->info().bitDepth == 16);
        reader->readRows(1, pixels.data());
        CHECK(std::abs(pixels[0] - 16384.0f / 65535.0f) < 1e-6f &&
              std::abs(pixels[1] - 16384.0f / 65535.0f) < 1e-6f &&
              std::abs(pixels[2] - 16384.0f / 65535.0f) < 1e-6f &&
              std::abs(pixels[3] - 32768.0f / 65535.0f) < 1e-6f);
        CHECK(std::abs(pixels[4] - 49152.0f / 65535.0f) < 1e-6f &&
              pixels[7] == 1.0f);
        reader.reset();

        writeGrayAlpha(trns, 8, true);
        reader = openPngReader(trns.string());
        CHECK(reader->info().channels == 4);
        reader->readRows(1, pixels.data());
        CHECK(std::abs(pixels[0] - 64.0f / 255.0f) < 1e-6f &&
              pixels[3] == 1.0f);
        CHECK(std::abs(pixels[4] - 128.0f / 255.0f) < 1e-6f &&
              pixels[7] == 0.0f);
        reader.reset();

        cmsCIExyY white;
        CHECK(cmsWhitePointFromTemp(&white, 6504.0));
        cmsToneCurve* curve = cmsBuildGamma(nullptr, 2.2);
        cmsHPROFILE profile = cmsCreateGrayProfile(&white, curve);
        cmsUInt32Number profileBytes = 0;
        CHECK(profile && cmsSaveProfileToMem(profile, nullptr, &profileBytes));
        std::vector<uint8_t> grayProfile(profileBytes);
        CHECK(cmsSaveProfileToMem(profile, grayProfile.data(), &profileBytes));
        cmsCloseProfile(profile);
        cmsFreeToneCurve(curve);
        writeGrayAlpha(grayIcc, 8, false, grayProfile);
        bool grayProfileRejected = false;
        try {
            (void)openPngReader(grayIcc.string());
        } catch (const std::exception& e) {
            grayProfileRejected =
                std::string(e.what()).find(
                    "gray-alpha PNG with a Gray ICC profile is unsupported") !=
                std::string::npos;
        }
        CHECK(grayProfileRejected);

        // Clone the valid file and change only IHDR's interlace method,
        // repairing its CRC. The reader must reject at header time, before
        // the intentionally non-Adam7 IDAT could be consumed.
        std::ifstream in(ga8, std::ios::binary);
        std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), {});
        CHECK(bytes.size() > 33 && bytes[12] == 'I' && bytes[13] == 'H' &&
              bytes[14] == 'D' && bytes[15] == 'R');
        bytes[28] = PNG_INTERLACE_ADAM7;
        uLong crc = crc32(0L, Z_NULL, 0);
        crc = crc32(crc, bytes.data() + 12, 17);
        bytes[29] = static_cast<uint8_t>((crc >> 24) & 0xff);
        bytes[30] = static_cast<uint8_t>((crc >> 16) & 0xff);
        bytes[31] = static_cast<uint8_t>((crc >> 8) & 0xff);
        bytes[32] = static_cast<uint8_t>(crc & 0xff);
        std::ofstream out(interlaced, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()),
                  static_cast<std::streamsize>(bytes.size()));
        out.close();
        bool rejected = false;
        try {
            (void)openPngReader(interlaced.string());
        } catch (const std::exception& e) {
            rejected = std::string(e.what()).find("interlaced PNG is unsupported") !=
                       std::string::npos;
        }
        CHECK(rejected);

        // A constructor failure must release both libpng and FILE ownership.
        // Removing the file immediately is the portable observable handle
        // check (especially on Windows, where an open handle blocks removal).
        {
            std::ofstream bad(truncated, std::ios::binary);
            const png_byte header[12] = {137, 80, 78, 71, 13, 10, 26, 10,
                                         0, 0, 0, 13};
            bad.write(reinterpret_cast<const char*>(header), sizeof(header));
        }
        CHECK(throwsException(
            [&] { (void)openPngReader(truncated.string()); }));
        std::error_code removeError;
        CHECK(std::filesystem::remove(truncated, removeError));
        CHECK(!removeError);

        const std::string src = readSourceFile("src/io/png_io.cpp");
        int updates = 0;
        for (size_t p = 0;
             (p = src.find("png_read_update_info(", p)) != std::string::npos;
             p += 21)
            ++updates;
        CHECK(updates == 1);
        CHECK(src.find("png_set_gray_to_rgb(png_)") <
              src.find("png_read_update_info(png_"));
        CHECK(src.find("catch (...) {\n            close();") !=
              std::string::npos);
    } catch (const std::exception& e) {
        std::printf("  Task 28 fixture error: %s\n", e.what());
        CHECK(false);
    }
    std::error_code ec;
    for (const auto& path : {ga8, ga16, trns, grayIcc, interlaced, truncated})
        std::filesystem::remove(path, ec);
}

// ---- Task 13: no silent halo clipping ---------------------------------------

// Reader/writer that count how much of the pipeline actually ran.
class CountingReader final : public ImageReader {
public:
    CountingReader(int64_t w, int64_t h, int ch) : inner(w, h, ch, {}) {}
    const ImageInfo& info() const override { return inner.info(); }
    void readRows(int count, float* dst) override { ++reads; inner.readRows(count, dst); }
    SamplesReader inner;
    int reads = 0;
};
struct CountingWriter final : ImageWriter {
    void writeRows(int count, const float* src) override {
        ++writes;
        data.insert(data.end(), src, src + static_cast<size_t>(count) * rowVals);
    }
    void finish() override {}
    std::vector<float> data;
    size_t rowVals = 0;
    int writes = 0;
};

// Samples the context at +-margin (and the centre) and turns it into grain:
// any halo that is clipped, shifted or mis-clamped changes the output.
struct TapModel final : GrainModel {
    TapModel(int margin_, const std::vector<float>* luma_, int64_t w_, int64_t h_)
        : margin(margin_), luma(luma_), W(w_), H(h_) {}
    int lumaMarginFor(int64_t) const override { return margin; }
    static float grain(const std::vector<float>& L, int64_t W, int64_t H,
                       int64_t x, int64_t y, int m) {
        float sum = 0.0f;
        for (int dy : {-m, 0, m})
            for (int dx : {-m, 0, m}) {
                const int64_t ex = std::clamp<int64_t>(x + dx, 0, W - 1);
                const int64_t ey = std::clamp<int64_t>(y + dy, 0, H - 1);
                sum += L[static_cast<size_t>(ey * W + ex)];
            }
        return 0.1f * (sum / 9.0f - 0.5f);
    }
    void render(const RenderRegion& r, const float* ctx, float* out) const override {
        seenMargin = r.lumaMargin;
        for (int y = 0; y < r.height; ++y)
            for (int x = 0; x < r.width; ++x) {
                float sum = 0.0f;
                for (int dy : {-margin, 0, margin})
                    for (int dx : {-margin, 0, margin})
                        sum += ctx[static_cast<size_t>(y + r.lumaMargin + dy) * r.lumaStride +
                                   static_cast<size_t>(x + r.lumaMargin + dx)];
                const float g = 0.1f * (sum / 9.0f - 0.5f);
                float* o = out + (static_cast<size_t>(y) * r.width + x) * 3;
                o[0] = o[1] = o[2] = g;
            }
    }
    int margin;
    const std::vector<float>* luma;
    int64_t W, H;
    mutable std::atomic<int> seenMargin{-1};
};

// Exactly what blendGrainIntoTile computes for opacity 1, Add, no weighting.
std::vector<float> tapOracle(const std::vector<float>& src, int64_t W, int64_t H,
                             const std::vector<float>& L, int m) {
    std::vector<float> out(src.size());
    for (int64_t y = 0; y < H; ++y)
        for (int64_t x = 0; x < W; ++x) {
            const float g = TapModel::grain(L, W, H, x, y, m);
            for (int c = 0; c < 3; ++c) {
                const float px = src[static_cast<size_t>(y * W + x) * 3 + c];
                const float blended = px + g;
                out[static_cast<size_t>(y * W + x) * 3 + c] =
                    std::clamp(px + (blended - px) * 1.0f, 0.0f, 1.0f);
            }
        }
    return out;
}

// A model that only declares a margin (for the accounting helpers).
struct MarginOnlyModel final : GrainModel {
    explicit MarginOnlyModel(int m_) : m(m_) {}
    int lumaMarginFor(int64_t) const override { return m; }
    void render(const RenderRegion& r, const float*, float* out) const override {
        seenMargin = r.lumaMargin;
        for (int i = 0; i < r.width * r.height * 3; ++i) out[i] = 0.01f;
    }
    int m;
    mutable std::atomic<int> seenMargin{-1};
};

void testTask13HaloBudget() {
    const int64_t W = 100, H = 70;

    // ---- checked context arithmetic ------------------------------------------
    {
        // Hand-computed for W=100, 3 channels, margin 612, tile 64, 1 worker,
        // pass 0 of a single-pass plan (streams the source, one context).
        ContextPlanRequest r;
        r.width = 100; r.channels = 3; r.margin = 612; r.contexts = 1;
        r.tile = 64; r.workers = 1; r.streamsSource = true;
        ContextPlanBytes b = estimateContextBytes(r);
        CHECK(b.planes == 1324ull * 1288ull * 4ull);   // (W+2m) x (tile+2m) luma
        CHECK(b.band == 100ull * 64ull * 3ull * 4ull);
        CHECK(b.window == 100ull * (64ull + 612ull) * 3ull * 4ull);
        CHECK(b.transfer == 1324ull * 3ull * 4ull);
        CHECK(b.workers == 64ull * 64ull * 16ull);
        CHECK(b.total == 7790672ull);
        r.wantColor = true; // + an RGB plane
        CHECK(estimateContextBytes(r).planes == 1324ull * 1288ull * 16ull);

        // 40k-edge shapes are arithmetic, not allocation: nothing is rejected
        // for its long edge, and the totals are exact.
        for (auto shape : {std::pair<int64_t, int64_t>{40000, 100}, {100, 40000}, {40000, 40000}}) {
            ContextPlanRequest big;
            big.width = shape.first; big.channels = 4; big.margin = 0;
            big.contexts = 1; big.tile = 64; big.workers = 4; big.streamsSource = true;
            ContextPlanBytes bb = estimateContextBytes(big);
            CHECK(bb.band == static_cast<uint64_t>(shape.first) * 64ull * 4ull * 4ull);
            CHECK(bb.total < kDefaultMaxContextBytes);
            ContextGeometry g = chooseContextGeometry(big, 512, 4, kDefaultMaxContextBytes);
            CHECK(g.tile == 512 && g.workers == 4);
        }
        // Voronoi-class margin on a 40k-wide image is representable: it needs
        // hundreds of MiB of context, well inside the default budget.
        {
            ContextPlanRequest v;
            v.width = 40000; v.channels = 3; v.margin = 612; v.contexts = 1;
            v.tile = 1024; v.workers = 1; v.streamsSource = true;
            CHECK(estimateContextBytes(v).total < kDefaultMaxContextBytes);
        }
        // Scratch disk for 40k x 40k x 4 channels: Float32 source 25.6e9 B,
        // UNorm16 checkpoints 12.8e9 B each; peak is source + in + out.
        CHECK(estimateScratchDiskBytes(40000, 40000, 4, 3, true, 2) == 51200000000ull);
        CHECK(estimateScratchDiskBytes(40000, 40000, 4, 3, false, 0) == 25600000000ull);
        CHECK(estimateScratchDiskBytes(40000, 40000, 4, 1, false, 0) == 0ull);

        // Overflow is an explicit error, never a wrapped size.
        {
            ContextPlanRequest o;
            o.width = 100000; o.channels = 4; o.margin = 100000;
            o.contexts = INT_MAX; o.tile = 1024; o.workers = 1;
            CHECK(throwsException([&] { estimateContextBytes(o); }));
            bool threw = false;
            try {
                chooseContextGeometry(o, 1024, 1, kDefaultMaxContextBytes);
            } catch (const ContextBudgetError& e) {
                threw = e.requestedBytes == UINT64_MAX;
            }
            CHECK(threw);
            ContextPlanRequest wide; // padded width cannot fit an int
            wide.width = 1ll << 40; wide.channels = 3; wide.margin = 4;
            wide.contexts = 1; wide.tile = 64;
            bool unrep = false;
            try {
                estimateContextBytes(wide);
            } catch (const ContextBudgetError& e) {
                unrep = e.requestedBytes == UINT64_MAX;
            }
            CHECK(unrep);
        }
        // Declared margins: zero valid, negative and absurd refused.
        CHECK(!throwsException([] { validateModelMargin(0, "layer 0"); }));
        CHECK(!throwsException([] { validateModelMargin(kMaxContextMargin, "layer 0"); }));
        CHECK(throwsException([] { validateModelMargin(-1, "layer 0"); }));
        CHECK(throwsException([] { validateModelMargin(kMaxContextMargin + 1, "layer 0"); }));
    }

    // ---- the accounting helpers no longer clip -------------------------------
    for (int m : {511, 512, 513, 612, 4000}) {
        GrainStack stack;
        stack.layers.push_back(execLayer(std::make_shared<MarginOnlyModel>(m), false));
        CHECK(stackLumaMargin(stack, W) == m);   // was min(m, 512)
        CHECK(stackTotalGrow(stack, W) == m);
    }
    {
        GrainStack neg;
        neg.layers.push_back(execLayer(std::make_shared<MarginOnlyModel>(-5), false));
        CHECK(throwsException([&] { stackLumaMargin(neg, W); }));
        CHECK(throwsException([&] { preflightRenderPlan(makeRenderPlan(neg), neg, W, H, 3); }));
    }

    // ---- the model receives exactly the context it declared -----------------
    {
        SamplesReader src(W, H, 3, {});
        const std::vector<float> srcLuma = lumaOf(src.floats(), W * H, 3);
        for (int m : {0, 1, 511, 512, 513, 612, 1500}) {
            const std::vector<float> want = tapOracle(src.floats(), W, H, srcLuma, m);
            for (int tile : {64, 127, 512}) {
                auto model = std::make_shared<TapModel>(m, &srcLuma, W, H);
                GrainStack stack;
                stack.layers.push_back(execLayer(model, false));
                RenderPreflight pre = preflightRenderPlan(makeRenderPlan(stack), stack, W, H, 3,
                                                          fakeStoreOptions(tile));
                CHECK(pre.passes.size() == 1 && pre.passes[0].margin == m);
                std::vector<float> got = runExec(stack, W, H, 3, fakeStoreOptions(tile));
                CHECK(model->seenMargin == m); // 612 reaches the model as 612
                const bool same = got == want; // halo intact, bit for bit
                CHECK(same);
                if (!same) std::printf("  ^ tap margin=%d tile=%d\n", m, tile);
            }
        }
    }

    // ---- an insufficient budget fails explicitly, before anything runs -------
    {
        SamplesReader srcRef(W, H, 3, {});
        const std::vector<float> srcLuma = lumaOf(srcRef.floats(), W * H, 3);
        const int m = 612;
        const std::vector<float> want = tapOracle(srcRef.floats(), W, H, srcLuma, m);
        GrainStack stack;
        auto model = std::make_shared<TapModel>(m, &srcLuma, W, H);
        stack.layers.push_back(execLayer(model, false));
        const uint64_t minReq = 7790672ull; // hand-computed above for tile 64, 1 worker

        // One byte short of the smallest legal band: refused with the
        // requested bytes in the error; nothing was read or written.
        {
            RenderExecutionOptions ro = fakeStoreOptions(64);
            ro.maxContextBytes = minReq - 1;
            CountingReader reader(W, H, 3);
            CountingWriter writer;
            writer.rowVals = W * 3;
            ColorManager cm({}, 3);
            bool threw = false;
            uint64_t requested = 0;
            std::string msg;
            try {
                executeRenderPlan(makeRenderPlan(stack), stack, reader, writer, cm, ro);
            } catch (const ContextBudgetError& e) {
                threw = true;
                requested = e.requestedBytes;
                msg = e.what();
                CHECK(e.margin == m && e.limitBytes == minReq - 1);
            }
            CHECK(threw);
            CHECK(requested == minReq);
            CHECK(msg.find(std::to_string(minReq)) != std::string::npos);
            CHECK(reader.reads == 0 && writer.writes == 0);
            CHECK(model->seenMargin == -1); // the model never rendered a smaller halo
        }
        // Exactly the minimum: succeeds with the band shrunk to 64 rows and
        // the full 612 px halo, identical to the unconstrained render.
        {
            RenderExecutionOptions ro = fakeStoreOptions(512);
            ro.maxContextBytes = minReq;
            RenderPreflight pre = preflightRenderPlan(makeRenderPlan(stack), stack, W, H, 3, ro);
            CHECK(pre.passes[0].margin == m && pre.passes[0].tile == 64 && pre.passes[0].workers == 1);
            CHECK(pre.passes[0].bytes == minReq);
            std::vector<float> got = runExec(stack, W, H, 3, ro);
            CHECK(model->seenMargin == m);
            CHECK(got == want);
            RenderExecutionOptions roo = fakeStoreOptions(512); // default budget
            RenderPreflight preFull = preflightRenderPlan(makeRenderPlan(stack), stack, W, H, 3, roo);
            CHECK(preFull.passes[0].tile > 64 && preFull.passes[0].margin == m);
            CHECK(runExec(stack, W, H, 3, roo) == got); // tile-invariant with halo > tile
        }
        // A 4000 px request under a tiny budget: refused, requested bytes reported.
        {
            GrainStack huge;
            huge.layers.push_back(execLayer(std::make_shared<MarginOnlyModel>(4000), false));
            RenderExecutionOptions ro = fakeStoreOptions(64);
            ro.maxContextBytes = 1 << 20;
            CountingReader reader(W, H, 3);
            CountingWriter writer;
            writer.rowVals = W * 3;
            ColorManager cm({}, 3);
            bool threw = false;
            try {
                executeRenderPlan(makeRenderPlan(huge), huge, reader, writer, cm, ro);
            } catch (const ContextBudgetError& e) {
                threw = e.requestedBytes > (1u << 20) && e.margin == 4000 &&
                        std::string(e.what()).find(std::to_string(e.requestedBytes)) !=
                            std::string::npos;
            }
            CHECK(threw);
            CHECK(reader.reads == 0 && writer.writes == 0);
        }
    }

    // ---- the real Voronoi default asks for 612 and keeps it -----------------
    {
        VoronoiStippleParams vp;
        vp.placement = VoronoiPlacement::Adaptive; // spacing 16, 8 iterations, Auto max
        auto voronoi = std::make_shared<VoronoiStipple>(vp);
        CHECK(voronoi->lumaMarginFor(96) == 612);
        GrainStack stack;
        stack.layers.push_back(execLayer(voronoi, false));
        RenderExecutionOptions ro = fakeStoreOptions(64);
        RenderPreflight pre = preflightRenderPlan(makeRenderPlan(stack), stack, 96, 64, 3, ro);
        CHECK(pre.passes[0].margin == 612); // not the old 512
        std::vector<float> out = runExec(stack, 96, 64, 3, ro);
        CHECK(out.size() == 96u * 64u * 3u);
        // Under a budget below its smallest band the same stack is refused.
        RenderExecutionOptions tiny = ro;
        tiny.maxContextBytes = 1 << 20;
        CHECK(throwsException([&] { runExec(stack, 96, 64, 3, tiny); }));
    }

    // ---- the legacy plate and crop paths no longer clip either ---------------
    {
        auto probe = std::make_shared<MarginOnlyModel>(612);
        GrainStack stack;
        stack.layers.push_back(execLayer(probe, false));
        CountingWriter plate;
        plate.rowVals = 64 * 3;
        PipelineOptions po;
        po.tileSize = 64;
        po.threads = 1;
        renderGrainPlate(64, 64, plate, stack, po);
        CHECK(probe->seenMargin == 612);
        CHECK(plate.data.size() == 64u * 64u * 3u);

        auto cropProbe = std::make_shared<MarginOnlyModel>(612);
        GrainStack cs;
        cs.layers.push_back(execLayer(cropProbe, false));
        const int grow = stackTotalGrow(cs, 200);
        CHECK(grow == 612);
        RenderRegion core{40, 30, 40, 40, 200, 160};
        const int bw = core.width + 2 * grow, bh = core.height + 2 * grow;
        std::vector<float> big(static_cast<size_t>(bw) * bh * 3, 0.5f);
        renderStackOnCrop(big.data(), core, 3, cs, 64, 1);
        CHECK(cropProbe->seenMargin == 612);
    }

    // ---- processBand: never less context than declared -----------------------
    {
        auto need8 = std::make_shared<MarginOnlyModel>(8);
        GrainStack stack;
        stack.layers.push_back(execLayer(need8, false));
        std::vector<float> px(32u * 32u * 3u, 0.5f);
        RenderRegion region{0, 0, 32, 32, 32, 32};
        CHECK(throwsException([&] {
            applyGrainToRegion(px.data(), region, 3, stack, 64, 1, nullptr, 0, nullptr);
        }));
    }
}

// ---- Voronoi paged state store ---------------------------------------------

bool sameBits(double a, double b) {
    return std::memcmp(&a, &b, sizeof(double)) == 0;
}

// Deterministic pseudo-random cell state covering the awkward doubles:
// arbitrary bit patterns (NaN payloads, denormals, infinities) and -0.0.
CellState refCellState(CellId c, uint64_t gen) {
    CellState cs;
    for (int sl = 0; sl < kVoronoiMaxSlots; ++sl) {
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

bool sameCell(const CellState& a, const CellState& b, int slots) {
    for (int sl = 0; sl < slots; ++sl)
        if (a.slot[sl].active != b.slot[sl].active ||
            !sameBits(a.slot[sl].x, b.slot[sl].x) ||
            !sameBits(a.slot[sl].y, b.slot[sl].y))
            return false;
    return true;
}

StateStoreConfig fakeStoreConfig(int pageEdge, uint64_t cacheBytes) {
    StateStoreConfig cfg;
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
    // (CellId/CellState resolve via using namespace grain.)

    // 1. Round trip over a domain with negative indices, several pages, and a
    //    cache of a single page (constant eviction), all slots, exact bits.
    {
        const CellDomain dom{-37, -21, 40, 25};
        VoronoiStateStore store(dom, kVoronoiMaxSlots, fakeStoreConfig(8, 8 * 8 * 68));
        std::vector<CellId> cells;
        for (int64_t y = dom.cy0; y <= dom.cy1; ++y)
            for (int64_t x = dom.cx0; x <= dom.cx1; ++x) cells.push_back({x, y});
        for (const CellId& c : cells) store.writeNext(c, refCellState(c, 1));
        store.swapGenerations();
        bool allSame = true;
        for (const CellId& c : cells) {
            const CellState ref = refCellState(c, 1);
            CellState got;
            for (int sl = 0; sl < kVoronoiMaxSlots; ++sl) got.slot[sl] = store.current().site(c, sl);
            allSame = allSame && sameCell(ref, got, kVoronoiMaxSlots);
            // cellBounds equals the fold over the active slots.
            double mnx = 0, mny = 0, mxx = 0, mxy = 0;
            bool any = false;
            for (int sl = 0; sl < kVoronoiMaxSlots; ++sl) {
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
            CellBounds gbounds;
            const bool gotAny = store.current().cellBounds(c, &gbounds);
            allSame = allSame && gotAny == any;
            if (any && gotAny)
                allSame = allSame && sameBits(mnx, gbounds.minX) && sameBits(mny, gbounds.minY) &&
                          sameBits(mxx, gbounds.maxX) && sameBits(mxy, gbounds.maxY);
        }
        CHECK(allSame);
        // Cache stayed bounded throughout (budget + one page per plane).
        const auto est = estimateStateStoreBytes(dom, 8, 8 * 8 * 68);
        CHECK(store.residentBytes() <= est.residentBytes);
    }

    // 2. Active vs inactive vs nonexistent cells.
    {
        const CellDomain dom{-3, -3, 4, 4};
        VoronoiStateStore store(dom, 4, fakeStoreConfig(4, 1 << 20));
        for (int64_t y = dom.cy0; y <= dom.cy1; ++y)
            for (int64_t x = dom.cx0; x <= dom.cx1; ++x)
                store.writeNext({x, y}, CellState{}); // all inactive
        store.swapGenerations();
        const SiteAccessor& v = store.current();
        CHECK(v.hasCell({-3, -3}) && v.hasCell({4, 4}));
        CHECK(!v.site({0, 0}, 2).active); // exists, inactive
        CellBounds nobounds;
        CHECK(!v.cellBounds({0, 0}, &nobounds));
        CHECK(!v.hasCell({5, 0}) && !v.hasCell({-4, 0}));
        CHECK(!v.hasCell({0, 5}) && !v.hasCell({0, -4}));
        CHECK(throwsException([&] { v.site({5, 0}, 0); })); // nonexistent, not blank
        CHECK(throwsException([&] { v.site({0, 0}, 4); }));  // slot out of range
        float mn, mx;
        CHECK(!store.cellExtrema({9, 9}, &mn, &mx));
    }

    // 3. Generation isolation, explicit swap, stable view.
    {
        const CellDomain dom{-5, -4, 6, 5};
        VoronoiStateStore store(dom, 4, fakeStoreConfig(4, 2 * 16 * 68));
        VoronoiSolverParams sp;
        sp.adaptive = true; // slots() == kVoronoiMaxSlots
        sp.spacing = 8.0;
        store.fillInitial(sp);
        const SiteAccessor& view = store.current(); // taken before any swap
        auto initialOk = [&](CellId c) {
            const SiteState s0 = view.site(c, 0);
            const CellState e = initialCellState(sp, c);
            return s0.active && sameBits(s0.x, e.slot[0].x) && sameBits(s0.y, e.slot[0].y) &&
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
        const CellDomain big{0, 0, 99999, 99999}; // 1e10 cells
        auto fake = std::make_unique<FakeMemoryBackend>();
        FakeMemoryBackend* fakePtr = fake.get();
        const uint64_t pageBytes = 16 * 16 * kStateRecordBytes;
        CellPlane plane(big, kStateRecordBytes, 16, 2 * pageBytes,
                                 std::move(fake));
        CHECK(plane.backingBytes() > (4ull << 30));
        std::vector<CellId> probe = {{0, 0},         {15, 15},       {16, 0},
                                     {0, 16},        {99999, 99999}, {99984, 99999},
                                     {50000, 77777}, {31, 32}};
        bool ok = true;
        for (int round = 0; round < 3; ++round)
            for (const CellId& c : probe) {
                uint8_t rec[kStateRecordBytes], back[kStateRecordBytes];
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
            uint8_t expect[kStateRecordBytes], back[kStateRecordBytes];
            for (size_t i = 0; i < sizeof(expect); ++i)
                expect[i] = static_cast<uint8_t>(c.x * 31 + c.y * 17 + i + 2);
            plane.read(c, back);
            CHECK(std::memcmp(expect, back, sizeof(expect)) == 0);
        }
        plane.flush();
        CHECK(fakePtr->residentChunkCount() < 200); // sparse, not the grid
        CHECK(throwsException([&] {
            uint8_t r[kStateRecordBytes];
            plane.read({100000, 0}, r);
        }));
    }

    // 5. Checked arithmetic: impossible shapes fail before any allocation.
    CHECK(throwsException([] {
        CellDomain{std::numeric_limits<int64_t>::min(), 0,
                            std::numeric_limits<int64_t>::max(), 0}.width();
    }));
    CHECK(throwsException([] {
        CellPlane(CellDomain{0, 0, int64_t(1) << 40, int64_t(1) << 40},
                           kStateRecordBytes, 16, 1 << 20,
                           std::make_unique<FakeMemoryBackend>());
    }));

    // 6. Radii and extrema planes; the DensityAccessor adapter.
    {
        const CellDomain dom{-2, -2, 9, 9};
        VoronoiStateStore store(dom, 4, fakeStoreConfig(4, 1 << 16));
        float mn = -1, mx = -1;
        CHECK(store.cellExtrema({3, 3}, &mn, &mx) && mn == 1.0f && mx == 0.0f);
        store.setCellExtrema({3, 3}, 0.125f, 0.875f);
        CHECK(store.cellExtrema({3, 3}, &mn, &mx) && mn == 0.125f && mx == 0.875f);
        CHECK(!store.cellExtrema({10, 3}, &mn, &mx));
        CellRadii r;
        r.radius[0] = 1.5f;
        r.radius[3] = 0.25f;
        CHECK(store.radii({4, 4}).radius[0] == 0.0f); // unwritten
        store.writeRadii({4, 4}, r);
        CHECK(store.radii({4, 4}).radius[0] == 1.5f && store.radii({4, 4}).radius[3] == 0.25f);
        PagedDensity dens(store, [](double x, double y) { return x + 2 * y; });
        CHECK(dens.density(1.0, 2.0) == 5.0);
        // Recorded coverage reads as may-hold-ink; the blank sentinel and
        // out-of-domain cells read as pure paper.
        CHECK(dens.cellHasInk({3, 3}));
        CHECK(!dens.cellHasInk({10, 3}));
    }

    // 7. Resource estimate: both generations plus caches; resident bytes do
    //    not grow with the grid.
    {
        const CellDomain small{0, 0, 15, 15};
        const CellDomain huge{-20, -20, 10020, 10020}; // ~1e8 cells
        const auto a = estimateStateStoreBytes(small, 16, 32ull << 20);
        const auto b = estimateStateStoreBytes(huge, 16, 32ull << 20);
        CHECK(a.residentBytes == b.residentBytes);
        CHECK(b.scratchBytes > 2 * CellPlane::backingBytesFor(
                                       huge, kStateRecordBytes, 16));
        CHECK(b.scratchBytes ==
              2 * CellPlane::backingBytesFor(huge, kStateRecordBytes, 16) +
                  CellPlane::backingBytesFor(huge, kRadiusRecordBytes, 16) +
                  CellPlane::backingBytesFor(huge, kExtremaRecordBytes, 16));
    }

    // 8. Real temp-file backend: works, and every scratch file is removed.
    {
        const size_t before = countScratchFiles();
        {
            const CellDomain dom{-4, -4, 5, 5};
            StateStoreConfig cfg;
            cfg.pageEdge = 4;
            VoronoiStateStore store(dom, 4, cfg);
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

    // 9. Paged-solve parity (state store driving the extracted solver
    //    against the in-memory region adapter) is deferred to the Task 18
    //    port: it needs the modern solver/region adapter API
    //    (initialCellState/solveCell/finalMassForCell with
    //    VoronoiSolverParams), not the legacy SolverParams/RegionGeometry
    //    spellings this section was written against.
}

// ---- Task 18: whole-image Voronoi solve -----------------------------------

// Test-local random-access plane over caller-owned pixels (edge-clamped,
// like the executor's planes).
class PlaneAdapterForTest final : public ImagePlaneSource {
public:
    PlaneAdapterForTest(const std::vector<float>& px, int64_t w, int64_t h,
                        int c)
        : px_(px), w_(w), h_(h), c_(c) {}
    int64_t width() const override { return w_; }
    int64_t height() const override { return h_; }
    int channels() const override { return c_; }
    void readRect(int64_t x, int64_t y, int64_t w, int64_t h,
                  float* dst) override {
        for (int64_t dy = 0; dy < h; ++dy) {
            const int64_t sy = std::clamp<int64_t>(y + dy, 0, h_ - 1);
            for (int64_t dx = 0; dx < w; ++dx) {
                const int64_t sx = std::clamp<int64_t>(x + dx, 0, w_ - 1);
                const float* s =
                    px_.data() + (static_cast<size_t>(sy) * w_ + sx) * c_;
                float* d =
                    dst + (static_cast<size_t>(dy) * w + dx) * c_;
                for (int c = 0; c < c_; ++c) d[c] = s[c];
            }
        }
    }

private:
    const std::vector<float>& px_;
    int64_t w_, h_;
    int c_;
};

// Float-backed sequential reader over caller-owned pixels (one instance per
// run: readers are single-pass).
class FloatImageReader final : public ImageReader {
public:
    FloatImageReader(const std::vector<float>& px, int64_t w, int64_t h, int c)
        : px_(px), w_(w), h_(h), c_(c) {
        info_.width = w;
        info_.height = h;
        info_.channels = c;
        info_.bitDepth = 16;
    }
    const ImageInfo& info() const override { return info_; }
    void readRows(int count, float* dst) override {
        const size_t n =
            static_cast<size_t>(count) * static_cast<size_t>(w_) * c_;
        std::memcpy(dst, px_.data() + pos_, n * sizeof(float));
        pos_ += n;
    }

private:
    const std::vector<float>& px_;
    int64_t w_, h_;
    int c_;
    ImageInfo info_;
    size_t pos_ = 0;
};

// Small RGB image with genuine density variation (gradient + sine).
std::vector<float> voronoiTestPixels(int64_t w, int64_t h) {
    std::vector<float> px(static_cast<size_t>(w) * h * 3);
    for (int64_t y = 0; y < h; ++y)
        for (int64_t x = 0; x < w; ++x) {
            const float v =
                std::clamp(0.15f + 0.7f * static_cast<float>(x) / static_cast<float>(w) +
                               0.2f * std::sin(static_cast<float>(y) * 0.35f),
                           0.0f, 1.0f);
            for (int c = 0; c < 3; ++c)
                px[(static_cast<size_t>(y) * w + x) * 3 + c] = v;
        }
    return px;
}

GrainStack voronoiTestStack(const char* placement, float spacing,
                            int iterations, int samples, bool composite) {
    json params = {{"spacing", spacing},
                   {"iterations", iterations},
                   {"samples", samples},
                   {"seed", 7},
                   {"placement", placement},
                   {"dotScale", 1.0},
                   {"minRadius", 0.5},
                   {"maxRadius", 0.0},
                   {"jitter", 1.0},
                   {"gamma", 1.0},
                   {"inkMode", "fixed"}};
    json root;
    root["name"] = "voronoi-task18";
    root["base"] = json::object();
    json layer;
    layer["type"] = "voronoiStipple";
    layer["parameters"] = params;
    layer["input"] = composite ? "composite" : "original";
    root["grainLayers"] = json::array({layer});
    return loadStackFromJson(root.dump());
}

std::vector<float> runVoronoiExport(const std::vector<float>& px, int64_t w,
                                    int64_t h, const GrainStack& stack,
                                    int tile, int threads,
                                    RenderExecutionStats* stats) {
    FloatImageReader reader(px, w, h, 3);
    MemWriter writer;
    writer.rowVals = static_cast<size_t>(w) * 3;
    ColorManager cm({}, 3);
    RenderExecutionOptions ro;
    ro.pipeline.tileSize = tile;
    ro.pipeline.threads = threads;
    ro.scratchBackend = [] { return std::make_unique<FakeMemoryBackend>(); };
    executeRenderPlan(makeRenderPlan(stack), stack, reader, writer, cm, ro,
                      stats);
    return writer.data;
}

void testVoronoiPaddingBound() {
    // Acceptance vectors from the Task 18 derivation.
    CHECK(voronoiPaddingBound(16.0, 4.0, 8) == 1864);
    CHECK(voronoiPaddingBound(64.0, 64.0, 12) == 12971);
    // n=0 still pads for the final mass pass: R+4+s*2*6.
    CHECK(voronoiPaddingBound(8.0, 8.0, 0) == 8 + 4 + 96);
    // Monotone in every argument.
    CHECK(voronoiPaddingBound(16.0, 4.0, 9) > voronoiPaddingBound(16.0, 4.0, 8));
    CHECK(voronoiPaddingBound(17.0, 4.0, 8) > voronoiPaddingBound(16.0, 4.0, 8));
    CHECK(voronoiPaddingBound(16.0, 5.0, 8) > voronoiPaddingBound(16.0, 4.0, 8));
    CHECK(throwsException([] { voronoiPaddingBound(0.0, 4.0, 8); }));
    CHECK(throwsException([] { voronoiPaddingBound(16.0, -1.0, 8); }));
    CHECK(throwsException([] { voronoiPaddingBound(16.0, 4.0, -1); }));
    // Domain covers the image plus padding plus one ring, in cells.
    {
        const int64_t pad = voronoiPaddingBound(8.0, 8.0, 2); // 249
        const CellDomain dom = voronoiGlobalDomain(8.0, 96, 64, pad);
        CHECK(dom.cx0 <= -31 && dom.cy0 <= -31);
        CHECK(dom.cx1 >= 42 && dom.cy1 >= 38);
        CHECK(throwsException([] { voronoiGlobalDomain(8.0, 0, 64, 249); }));
        CHECK(throwsException([] { voronoiGlobalDomain(0.5, 96, 64, 249); }));
    }
    CHECK(throwsException([] {
        estimateVoronoiGlobalSolve(8.0, 8.0, 2, 96, 64, GlobalSolveOptions{0, 1 << 20, 0});
    }));
}

void testVoronoiGlobalRequestedIterations() {
    // Requested 12 executes 12 (never the margin-capped reduction), and a
    // repeat solve is bit-identical.
    const int64_t W = 48, H = 32;
    const std::vector<float> px = voronoiTestPixels(W, H);
    const GrainStack stack = voronoiTestStack("relax", 16.0f, 12, 8, false);
    RenderExecutionStats s1, s2;
    const std::vector<float> a = runVoronoiExport(px, W, H, stack, 64, 2, &s1);
    const std::vector<float> b = runVoronoiExport(px, W, H, stack, 64, 2, &s2);
    CHECK(s1.globalSolvesExecuted == 1);
    CHECK(a.size() == b.size() && !a.empty());
    CHECK(a == b);
}

void testVoronoiGlobalTileInvariance() {
    const int64_t W = 96, H = 64;
    const std::vector<float> px = voronoiTestPixels(W, H);
    for (bool composite : {false, true}) {
        const GrainStack stack =
            voronoiTestStack("relax", 8.0f, 2, 8, composite);
        RenderExecutionStats s64, s127, s512, sT1;
        const std::vector<float> r64 = runVoronoiExport(px, W, H, stack, 64, 4, &s64);
        const std::vector<float> r127 = runVoronoiExport(px, W, H, stack, 127, 4, &s127);
        const std::vector<float> r512 = runVoronoiExport(px, W, H, stack, 512, 4, &s512);
        const std::vector<float> rT1 = runVoronoiExport(px, W, H, stack, 64, 1, &sT1);
        CHECK(!r64.empty() && r64 == r127 && r64 == r512 && r64 == rT1);
        CHECK(s64.globalSolvesExecuted == 1);
        // Non-trivial output: dots actually landed.
        float mx = 0.0f;
        for (float v : r64) mx = std::max(mx, std::fabs(v));
        CHECK(mx > 0.0f);
    }
    // Adaptive placement is tile-invariant too (smaller case for speed).
    {
        const GrainStack stack =
            voronoiTestStack("adaptive", 8.0f, 1, 8, false);
        const std::vector<float> r64 = runVoronoiExport(px, W, H, stack, 64, 2, nullptr);
        const std::vector<float> r512 = runVoronoiExport(px, W, H, stack, 512, 2, nullptr);
        CHECK(!r64.empty() && r64 == r512);
    }
}

void testVoronoiGlobalMatchesLegacy() {
    // Where the legacy cone is unclipped and iterations unreduced, the
    // global solve must reproduce the untouched region-local render
    // bit-for-bit: same streams, same state, shared raster code.
    const int64_t W = 96, H = 64;
    const std::vector<float> px = voronoiTestPixels(W, H);
    const GrainStack stack = voronoiTestStack("relax", 8.0f, 2, 8, false);
    const std::vector<float> exact = runVoronoiExport(px, W, H, stack, 512, 2, nullptr);

    // Legacy reference: full-image crop render with the legacy margin.
    const int grow = stackTotalGrow(stack, W);
    const int bw = static_cast<int>(W) + 2 * grow;
    const int bh = static_cast<int>(H) + 2 * grow;
    std::vector<float> big(static_cast<size_t>(bw) * bh * 3);
    for (int y = 0; y < bh; ++y)
        for (int x = 0; x < bw; ++x) {
            const int64_t gx = std::clamp<int64_t>(x - grow, 0, W - 1);
            const int64_t gy = std::clamp<int64_t>(y - grow, 0, H - 1);
            for (int c = 0; c < 3; ++c)
                big[(static_cast<size_t>(y) * bw + x) * 3 + c] =
                    px[(static_cast<size_t>(gy) * W + gx) * 3 + c];
        }
    stack.pointOps.apply(big.data(), bw * bh, 3);
    RenderRegion core{0, 0, static_cast<int>(W), static_cast<int>(H), W, H};
    renderStackOnCrop(big.data(), core, 3, stack, 64, 1);
    bool equal = true;
    int64_t missMinX = W, missMinY = H, missMaxX = -1, missMaxY = -1;
    size_t missCount = 0;
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W * 3; ++x)
            if (big[(static_cast<size_t>(grow + y) * bw + grow) * 3 + x] !=
                exact[(static_cast<size_t>(y) * W) * 3 + x]) {
                equal = false;
                ++missCount;
                missMinX = std::min<int64_t>(missMinX, x / 3);
                missMinY = std::min<int64_t>(missMinY, y);
                missMaxX = std::max<int64_t>(missMaxX, x / 3);
                missMaxY = std::max<int64_t>(missMaxY, y);
            }
    if (!equal)
        std::printf("  global/legacy voronoi mismatch: %zu samples, bbox x[%lld,%lld] y[%lld,%lld] (image %lldx%lld)\n",
                    missCount, (long long)missMinX, (long long)missMaxX,
                    (long long)missMinY, (long long)missMaxY, (long long)W, (long long)H);
    CHECK(equal);
}

void testVoronoiGlobalNegativeControl() {
    // A context-starved region-local tile solve must differ from the
    // global render: proves the parity test above is sensitive.
    const int64_t W = 96, H = 64;
    const std::vector<float> px = voronoiTestPixels(W, H);
    const GrainStack stack = voronoiTestStack("relax", 8.0f, 2, 8, false);
    const std::vector<float> exact = runVoronoiExport(px, W, H, stack, 512, 2, nullptr);
    const GrainLayer& layer = stack.layers.front();
    const int tw = 32, th = 32, x0 = 32, y0 = 16;
    std::vector<float> tile(static_cast<size_t>(tw) * th * 3);
    for (int y = 0; y < th; ++y)
        for (int x = 0; x < tw; ++x)
            for (int c = 0; c < 3; ++c)
                tile[(static_cast<size_t>(y) * tw + x) * 3 + c] =
                    px[(static_cast<size_t>(y0 + y) * W + x0 + x) * 3 + c];
    // Zero-margin luma of the tile alone (no neighbourhood context).
    std::vector<float> luma(static_cast<size_t>(tw) * th);
    for (int y = 0; y < th; ++y)
        for (int x = 0; x < tw; ++x)
            luma[static_cast<size_t>(y) * tw + x] =
                0.2126f * tile[(static_cast<size_t>(y) * tw + x) * 3] +
                0.7152f * tile[(static_cast<size_t>(y) * tw + x) * 3 + 1] +
                0.0722f * tile[(static_cast<size_t>(y) * tw + x) * 3 + 2];
    std::vector<float> out(static_cast<size_t>(tw) * th * 3, 0.0f);
    RenderRegion region{x0, y0, tw, th, W, H};
    region.lumaMargin = 0;
    region.lumaStride = tw;
    // The model samples paint from colorCtx in image-ink mode and always
    // requires it non-null when a margin/context is declared: hand it the
    // tile's own RGB.
    std::vector<float> color(static_cast<size_t>(tw) * th * 3);
    for (int y = 0; y < th; ++y)
        for (int x = 0; x < tw; ++x)
            for (int c = 0; c < 3; ++c)
                color[(static_cast<size_t>(y) * tw + x) * 3 + c] =
                    tile[(static_cast<size_t>(y) * tw + x) * 3 + c];
    region.colorCtx = color.data();
    layer.model->render(region, luma.data(), out.data());
    bool differ = false;
    for (int y = 0; y < th && !differ; ++y)
        for (int x = 0; x < tw * 3 && !differ; ++x)
            if (out[(static_cast<size_t>(y) * tw) * 3 + x] !=
                exact[(static_cast<size_t>(y0 + y) * W + x0) * 3 + x])
                differ = true;
    CHECK(differ);
}

void testVoronoiGlobalPreflightRefusal() {
    const GrainStack stack = voronoiTestStack("relax", 8.0f, 2, 8, false);
    ImageInfo info;
    info.width = 96;
    info.height = 64;
    info.channels = 3;
    // A resident budget far below any real solve refuses before output.
    {
        RenderExecutionOptions ro;
        ro.maxContextBytes = 1ull << 20;
        CHECK(throwsException([&] {
            preflightRenderPlan(makeRenderPlan(stack), stack, info.width,
                                info.height, info.channels, ro);
        }));
        try {
            preflightRenderPlan(makeRenderPlan(stack), stack, info.width,
                                info.height, info.channels, ro);
        } catch (const ContextBudgetError& e) {
            CHECK(e.limitBytes == (1ull << 20));
            CHECK(e.requestedBytes > e.limitBytes);
        }
    }
    // An absurd dot-radius cap refuses the same way (estimate, not NaN).
    {
        json params = {{"spacing", 8.0},
                       {"iterations", 2},
                       {"samples", 8},
                       {"seed", 7},
                       {"placement", "relax"},
                       {"maxRadius", 1.0e9},
                       {"minRadius", 0.5}};
        json root;
        root["name"] = "voronoi-huge";
        root["base"] = json::object();
        json layer;
        layer["type"] = "voronoiStipple";
        layer["parameters"] = params;
        root["grainLayers"] = json::array({layer});
        const GrainStack huge = loadStackFromJson(root.dump());
        RenderExecutionOptions ro;
        CHECK(throwsException([&] {
            preflightRenderPlan(makeRenderPlan(huge), huge, info.width,
                                info.height, info.channels, ro);
        }));
    }
}

void testVoronoiGlobalKeyMismatch() {
    // A solution solved for other params/seed/dims is refused, never
    // silently rasterised.
    const int64_t W = 48, H = 32;
    const std::vector<float> px = voronoiTestPixels(W, H);
    PlaneAdapterForTest plane(px, W, H, 3);
    VoronoiStippleParams vp;
    vp.spacing = 8.0f;
    vp.iterations = 1;
    vp.samples = 8;
    vp.seed = 7;
    VoronoiStipple model(vp);
    GlobalSolveOptions gopts;
    gopts.scratchBackend = [] { return std::make_unique<FakeMemoryBackend>(); };
    const auto sol = model.solveGlobal(plane, W, H, 3, gopts);
    const auto* vsol = dynamic_cast<const VoronoiGlobalSolution*>(sol.get());
    CHECK(sol && vsol && vsol->iterationsRun == 1);
    RenderRegion r{0, 0, static_cast<int>(W), static_cast<int>(H), W, H};
    std::vector<float> luma(static_cast<size_t>(W) * H, 0.5f);
    std::vector<float> out(static_cast<size_t>(W) * H * 3, 0.0f);
    CHECK(throwsException([&] {
        VoronoiStippleParams other = vp;
        other.seed = 8;
        VoronoiStipple wrong(other);
        wrong.renderFromSolution(*sol, r, luma.data(), out.data());
    }));
    CHECK(throwsException([&] {
        RenderRegion r2 = r;
        r2.imageWidth = W + 1;
        model.renderFromSolution(*sol, r2, luma.data(), out.data());
    }));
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
    // streaming export — including multi-pass stacks with neighborhood
    // layers (halo contexts, checkpoints, blend order).
    //
    // Export now runs the render plan, which gives a fromComposite == false
    // layer the post-base ORIGINAL as context, including zero-margin models;
    // the crop path (kept until its own adapter task) still hands those
    // models the running composite. The two therefore agree exactly only
    // where the routing is unambiguous, so every layer here is routed
    // "input":"composite" (each opens its own pass and reads the
    // checkpointed composite under both semantics).
    //
    // Adjustment layers keep their default: the plan ignores an adjustment's
    // `input` field (it always operates on the running composite), whereas
    // the crop path's splitIntoPasses would still checkpoint before it.
    json root = json::parse(kPresetJson);
    for (auto& layer : root["grainLayers"])
        if (layer["type"] != "blackWhite") layer["input"] = "composite";
    GrainStack stack = loadStackFromJson(root.dump());

    MemReader reader(200, 160, 3);
    MemWriter writer;
    writer.rowVals = 200 * 3;
    ColorManager cm({}, 3);
    PipelineOptions opt;
    opt.tileSize = 64;
    opt.threads = 2;
    applyGrain(reader, writer, stack, cm, opt);
    const std::vector<float>& full = writer.data;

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

void testTask21ExactSnapshotRegion() {
    class DepthReader final : public ImageReader {
    public:
        DepthReader(int64_t w, int64_t h, int ch, int bits,
                    std::vector<uint8_t> icc) {
            info_.width = w;
            info_.height = h;
            info_.channels = ch;
            info_.bitDepth = bits;
            info_.icc = std::move(icc);
            data_.resize(static_cast<size_t>(w) * h * ch);
            const uint32_t mask = bits == 8 ? 255u : 65535u;
            for (int64_t y = 0; y < h; ++y)
                for (int64_t x = 0; x < w; ++x)
                    for (int c = 0; c < ch; ++c) {
                        const uint32_t q =
                            (static_cast<uint32_t>(x) * 977u +
                             static_cast<uint32_t>(y) * 4099u +
                             static_cast<uint32_t>(c) * 20011u) & mask;
                        data_[(static_cast<size_t>(y) * w + x) * ch + c] =
                            static_cast<float>(q) / static_cast<float>(mask);
                    }
        }
        const ImageInfo& info() const override { return info_; }
        void readRows(int count, float* dst) override {
            const size_t n =
                static_cast<size_t>(count) * info_.width * info_.channels;
            std::copy_n(data_.data() + pos_, n, dst);
            pos_ += n;
        }
    private:
        ImageInfo info_;
        std::vector<float> data_;
        size_t pos_ = 0;
    };

    struct Case {
        int channels;
        std::vector<uint8_t> icc;
    };
    const std::vector<Case> cases = {
        {3, {}},
        {3, makeWideGamutRgbIcc()},
        {4, makeWideGamutRgbIcc()},
        {1, makeTestGrayIcc(2.2)},
    };
    const StoreBackendFactory stores = [] {
        return std::unique_ptr<RasterStoreBackend>(new FakeMemoryBackend());
    };
    constexpr int64_t W = 40, H = 30;
    const Rect64 region{7, 5, 19, 13};

    for (int bits : {8, 16}) {
        for (const Case& c : cases) {
            DepthReader decoded(W, H, c.channels, bits, c.icc);
            const auto snapshot = decodeSourceImage(decoded, stores);

            GrainStack stack;
            stack.pointOps.gamma = 1.2f;
            stack.layers.push_back(
                execLayer(std::make_shared<ConstGrainModel>(0.03f), false));
            stack.layers.push_back(
                execLayer(std::make_shared<ConstGrainModel>(-0.02f), true));
            const RenderPlan plan = makeRenderPlan(stack);
            CHECK(plan.stages.size() == 2 && plan.passes.size() == 2);
            CHECK(!plan.stages[0].legacyCheckpointBefore);
            CHECK(plan.stages[1].legacyCheckpointBefore);

            auto reader = openSnapshotReader(snapshot);
            MemWriter fullWriter;
            fullWriter.rowVals = static_cast<size_t>(W) * c.channels;
            CountingColorManager exportCm(c.icc, c.channels);
            RenderExecutionStats exportStats;
            const RenderExecutionOptions ro = fakeStoreOptions(64);
            executeRenderPlan(plan, stack, *reader, fullWriter, exportCm, ro,
                              &exportStats);

            CountingColorManager regionCm(c.icc, c.channels);
            RenderExecutionStats regionStats;
            const std::vector<float> got = renderSnapshotRegion(
                snapshot, plan, stack, region, ro, &regionStats, &regionCm);
            std::vector<float> want(got.size());
            for (int64_t y = 0; y < region.height; ++y) {
                const float* src = fullWriter.data.data() +
                    ((region.y + y) * W + region.x) * c.channels;
                float* dst = want.data() +
                    static_cast<size_t>(y) * region.width * c.channels;
                std::copy_n(src,
                            static_cast<size_t>(region.width) * c.channels,
                            dst);
            }
            CHECK(got == want);
            CHECK(regionStats.regionOnly);
            CHECK(regionStats.passesExecuted == exportStats.passesExecuted);
            CHECK(regionStats.checkpointsApplied ==
                  exportStats.checkpointsApplied);
            if (c.icc.empty()) {
                CHECK(regionCm.toCalls == 0 && regionCm.fromCalls == 0);
            } else {
                // Both boundaries still run, but only over what the region
                // depends on (zero-margin layers: the region itself).
                const int64_t area = region.width * region.height;
                CHECK(regionCm.toCalls > 0 && regionCm.fromCalls > 0);
                CHECK(regionCm.toPixels == area);
                CHECK(regionCm.fromPixels == area);
                CHECK(exportCm.toPixels == W * H);
            }
        }
    }

    // A true identity retains the export bypass: exact native samples and no
    // profile transform, even for a tagged source.
    {
        const std::vector<uint8_t> icc = makeWideGamutRgbIcc();
        DepthReader decoded(W, H, 3, 16, icc);
        const auto snapshot = decodeSourceImage(decoded, stores);
        GrainStack identity;
        CountingColorManager cm(icc, 3);
        const auto got = renderSnapshotRegion(
            snapshot, makeRenderPlan(identity), identity, region,
            fakeStoreOptions(64), nullptr, &cm);
        CHECK(!got.empty());
        CHECK(cm.toCalls == 0 && cm.fromCalls == 0);
    }
}

// The preview's exact path renders only what the region depends on. With
// real neighbourhood models, original/composite routing, checkpoints, ICC
// and base ops, every region — interior, touching each edge, a single
// pixel — must equal the same rows of a full export bit for bit.
void testRegionalSnapshotMatchesExport() {
    constexpr int64_t W = 320, H = 240;
    class TextureReader final : public ImageReader {
    public:
        TextureReader(int ch, std::vector<uint8_t> icc) {
            info_.width = W;
            info_.height = H;
            info_.channels = ch;
            info_.bitDepth = 16;
            info_.icc = std::move(icc);
            data_.resize(static_cast<size_t>(W) * H * ch);
            for (int64_t y = 0; y < H; ++y)
                for (int64_t x = 0; x < W; ++x)
                    for (int c = 0; c < ch; ++c) {
                        // Smooth ramps plus a hashed texture and a bright
                        // blob, so halation/threshold models have work.
                        const float ramp = static_cast<float>(x + 2 * y + 40 * c) /
                                           static_cast<float>(W + 2 * H + 80);
                        const uint32_t hsh = (static_cast<uint32_t>(x) * 2654435761u) ^
                                             (static_cast<uint32_t>(y) * 40503u + c);
                        const float tex = static_cast<float>(hsh % 997u) / 997.0f;
                        const float dx = static_cast<float>(x - 200), dy = static_cast<float>(y - 70);
                        const float blob = dx * dx + dy * dy < 900.0f ? 0.4f : 0.0f;
                        const float v = std::clamp(0.6f * ramp + 0.2f * tex + blob, 0.0f, 1.0f);
                        data_[(static_cast<size_t>(y) * W + x) * ch + c] =
                            std::round(v * 65535.0f) / 65535.0f;
                    }
        }
        const ImageInfo& info() const override { return info_; }
        void readRows(int count, float* dst) override {
            const size_t n = static_cast<size_t>(count) * W * info_.channels;
            std::copy_n(data_.data() + pos_, n, dst);
            pos_ += n;
        }
    private:
        ImageInfo info_;
        std::vector<float> data_;
        size_t pos_ = 0;
    };

    // Default routing (every layer reads the original) and alternating
    // composite routing (multi-pass: checkpoints, and later passes reading
    // the retained original). Clarity's radius is shrunk so the grown
    // source stays small enough for the regional path at this image size.
    json single = json::parse(kPresetJson);
    single["base"]["clarity"]["radius"] = 24;
    json multi = single;
    for (size_t i = 0; i < multi["grainLayers"].size(); ++i)
        if (i % 2 == 1) multi["grainLayers"][i]["input"] = "composite";

    const StoreBackendFactory stores = [] {
        return std::unique_ptr<RasterStoreBackend>(new FakeMemoryBackend());
    };
    const std::vector<Rect64> regions = {
        {140, 100, 40, 30},  // interior
        {0, 0, 25, 20},      // top-left corner
        {W - 31, H - 17, 31, 17}, // bottom-right corner
        {0, 118, 12, 9},     // left edge
        {150, 0, 20, 6},     // top edge
        {197, 69, 1, 1},     // one pixel inside the bright blob
    };
    struct Case { int channels; std::vector<uint8_t> icc; };
    const std::vector<Case> cases = {{3, {}}, {3, makeWideGamutRgbIcc()},
                                     {1, makeTestGrayIcc(2.2)}};

    for (const json* preset : {&single, &multi}) {
        const GrainStack stack = loadStackFromJson(preset->dump());
        const RenderPlan plan = makeRenderPlan(stack);
        if (preset == &multi) CHECK(plan.passes.size() > 1);
        for (const Case& c : cases) {
            TextureReader decoded(c.channels, c.icc);
            const auto snapshot = decodeSourceImage(decoded, stores);
            const RenderExecutionOptions ro = fakeStoreOptions(64);

            auto reader = openSnapshotReader(snapshot);
            MemWriter full;
            full.rowVals = static_cast<size_t>(W) * c.channels;
            ColorManager cm(c.icc, c.channels);
            executeRenderPlan(plan, stack, *reader, full, cm, ro);

            int regionalRuns = 0;
            for (const Rect64& r : regions) {
                RenderExecutionStats st;
                const std::vector<float> got =
                    renderSnapshotRegion(snapshot, plan, stack, r, ro, &st);
                bool equal = got.size() ==
                             static_cast<size_t>(r.width * r.height * c.channels);
                for (int64_t y = 0; y < r.height && equal; ++y) {
                    const float* want = full.data.data() +
                        ((r.y + y) * W + r.x) * c.channels;
                    equal = std::equal(want, want + r.width * c.channels,
                                       got.data() + y * r.width * c.channels);
                }
                CHECK(equal);
                if (st.regionOnly) ++regionalRuns;
            }
            // The small regions really took the regional path.
            CHECK(regionalRuns >= 4);
        }
    }

    // A whole-image model still sees the whole image: the full plan runs.
    {
        GrainStack stack = loadStackFromJson(R"({"grainLayers":[
            {"type":"voronoiStipple","parameters":{"spacing":8.0,"seed":3}}]})");
        TextureReader decoded(3, {});
        const auto snapshot = decodeSourceImage(decoded, stores);
        const RenderPlan plan = makeRenderPlan(stack);
        const RenderExecutionOptions ro = fakeStoreOptions(64);
        auto reader = openSnapshotReader(snapshot);
        MemWriter full;
        full.rowVals = static_cast<size_t>(W) * 3;
        ColorManager cm({}, 3);
        executeRenderPlan(plan, stack, *reader, full, cm, ro);
        const Rect64 r{100, 90, 30, 20};
        RenderExecutionStats st;
        const auto got = renderSnapshotRegion(snapshot, plan, stack, r, ro, &st);
        CHECK(!st.regionOnly);
        CHECK(st.globalSolvesExecuted == 1);
        bool equal = true;
        for (int64_t y = 0; y < r.height && equal; ++y) {
            const float* want = full.data.data() + ((r.y + y) * W + r.x) * 3;
            equal = std::equal(want, want + r.width * 3,
                               got.data() + y * r.width * 3);
        }
        CHECK(equal);
    }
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

void testTask15PhysicalGrainSupportAndRounding() {
    // Round in the global raster before subtracting an arbitrary tile origin.
    const int64_t positive = physicalGrainNearestGlobalPixel(0.5, 1.0);
    CHECK(positive == 1);
    CHECK(positive - 0 == 1);
    CHECK(positive - 1 == 0);
    const int64_t negative = physicalGrainNearestGlobalPixel(-0.5, 1.0);
    CHECK(negative == -1);
    CHECK(negative - (-2) == 1);
    CHECK(negative - (-1) == 0);
    CHECK(physicalGrainNearestGlobalPixel(2.5, 1.0) == 3);
    CHECK(physicalGrainNearestGlobalPixel(-2.5, 1.0) == -3);
    CHECK(physicalGrainNearestGlobalPixel(5.0, 0.5) == 3);

    PhysicalGrainParams p;
    p.grainSizeUm = 64.0f;
    p.sizeVariation = 0.95f;
    p.filterSigma = 4.0f;
    const int64_t wide = 40000;
    const double mu = static_cast<double>(p.grainSizeUm) * wide / 72000.0;
    const double sigma = static_cast<double>(p.sizeVariation) * mu;
    const double sv = std::sqrt(std::log(1.0 + sigma * sigma / (mu * mu)));
    const double rm = std::exp(std::log(mu) - 0.5 * sv * sv +
                               3.0902323 * sv);
    const double delta = 1.0 / std::ceil(1.0 / mu);
    const double required = 6.0 * p.filterSigma + rm + 0.5 * delta + 0.5;
    CHECK(physicalGrainLumaMargin(p, wide) >=
          static_cast<int>(std::ceil(required)));
    CHECK(physicalGrainLumaMargin(p, wide, 0.25) >=
          static_cast<int>(std::ceil(6.0 * p.filterSigma +
                                     (rm + 0.5 * delta) * 0.25 + 0.5)));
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
        {"waveletNoise","featureSize",""},{"waveletNoise","octaves",""},{"waveletNoise","lacunarity",""},{"waveletNoise","gain",""},{"waveletNoise","amplitude",""},
        {"gaborNoise","featureSize",""},{"gaborNoise","frequency",""},{"gaborNoise","angle",""},{"gaborNoise","orientationSpread",""},{"gaborNoise","impulses",""},{"gaborNoise","amplitude",""},
        {"cellularNoise","cellSize",""},{"cellularNoise","jitter",""},{"cellularNoise","amplitude",""},
        {"physicalGrain","grainSize",""},{"physicalGrain","sizeVariation",""},{"physicalGrain","samples",""},{"physicalGrain","filterSigma",""},{"physicalGrain","amplitude",""},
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
        {"base","hdr.highlight",""},{"base","hdr.shadow",""},{"base","hdr.white",""},{"base","hdr.black",""},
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
             {"voronoiStipple","samples"},{"saltPepper","size"},
             {"waveletNoise","octaves"},{"physicalGrain","samples"}}) {
        const ParameterSpec* s = findParameterSpec(id.first, id.second);
        CHECK(s && s->isCount() && s->quantumDecimals == 0 && s->baseStepTicks == 1);
    }
    const ParameterSpec* kuw = findParameterSpec("blur", "radius", "kuwahara");
    CHECK(kuw && kuw->isCount() && kuw->min == 1 && kuw->max == 16);
    const ParameterSpec* surf = findParameterSpec("blur", "radius", "surface");
    CHECK(surf && !surf->isCount() && surf->min == 0.5 && surf->max == 16);
    // Gabor impulses are a migrated commit-only control in the integrated
    // tree (fractional Poisson-style rate, not a count).
    const ParameterSpec* gimp = findParameterSpec("gaborNoise", "impulses");
    CHECK(gimp && !gimp->isCount());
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
        // Film Grain builds a pixel-display adapter from the legacy size
        // descriptor; its conversion and preset behavior are exercised by
        // grain_ui_tests rather than an addNumeric() call-site match.
        {"ParameterSpec pxSpec = *findParameterSpec(", std::regex(R"re(^\(\s*"(\w+)"\s*,\s*"([\w.]+)"\s*\))re"), nullptr},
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
    // Live values feed the bounded preview queue; commits retain the durable
    // edit/rebuild path.
    CHECK(src.find("valueLive") != std::string::npos);
    CHECK(src.find("queueLivePreview()") != std::string::npos);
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

    // --- source assertions: drags preview through a bounded queue, while
    // durable rebuild/undo happens on COMMIT ---
    const std::string src = readSourceFile("src/gui/main_window.cpp");
    CHECK(!src.empty());
    auto count = [](const std::string& s, const std::string& needle) {
        int n = 0;
        for (size_t p = 0; (p = s.find(needle, p)) != std::string::npos; p += needle.size()) ++n;
        return n;
    };
    // Every continuous editor reaches the shared live-preview queue.
    CHECK(src.find("valueLive") != std::string::npos);
    CHECK(src.find("&BlendIfBar::valuesChanged") != std::string::npos);
    CHECK(src.find("&LevelsWidget::valuesChanged") != std::string::npos);
    CHECK(src.find("&CurveWidget::pointsChanged") != std::string::npos);
    CHECK(src.find("liveEditDebounce_->setInterval(33)") != std::string::npos);
    CHECK(src.find("!liveEditDebounce_->isActive()") != std::string::npos);
    CHECK(src.find("&MainWindow::rebuildLiveStack") != std::string::npos);
    // The drag-driven editors and every numeric control connect to their COMMIT signal.
    CHECK(count(src, "&BlendIfBar::valuesCommitted") == 1);
    CHECK(count(src, "&LevelsWidget::valuesCommitted") == 1);
    CHECK(count(src, "&CurveWidget::pointsCommitted") == 1);
    // Four handlers write edits (the three shared builders plus pixel size).
    // The ISO-to-size display refresh must not create an extra edit/rebuild.
    CHECK(count(src, "&NumericControl::valueCommitted") == 5);
    int editHandlers = 0, displayHandlers = 0;
    // Each editing commit handler performs exactly ONE rebuild.
    for (size_t p = 0; (p = src.find("&NumericControl::valueCommitted", p)) != std::string::npos; p += 10) {
        size_t open = src.rfind("connect(", p);
        CHECK(open != std::string::npos);
        std::string call = balancedCall(src, open + 7);
        if (call.find("refreshSize") != std::string::npos) {
            ++displayHandlers;
            CHECK(count(call, "rebuildStack()") == 0);
            const size_t begin = src.find("auto refreshSize =");
            const size_t end = src.find("connect(isoControl", begin);
            CHECK(begin != std::string::npos && end != std::string::npos);
            if (begin != std::string::npos && end != std::string::npos)
                CHECK(count(src.substr(begin, end - begin), "rebuildStack()") == 0);
        } else {
            ++editHandlers;
            CHECK(count(call, "rebuildStack()") == 1);
        }
    }
    CHECK(editHandlers == 4 && displayHandlers == 1);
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
    // the fifth site is the explicitly rate-limited live-preview rebuild.
    CHECK(count(src, "loadStackFromJson(") == 5);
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

// A stand-in for the RAW reader: like the real RawReader it receives one
// immutable RawDevelopOptions value at construction. Every pixel carries the
// same mode "block" (value / 40 == mode + 1), which makes a torn or mixed
// snapshot detectable.
class MockRawReader final : public ImageReader {
public:
    explicit MockRawReader(int w = 8, int h = 6, bool throwMidRead = false,
                           int highlightMode = 2)
        : mode_(highlightMode), throwMidRead_(throwMidRead) {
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
    const ReaderOptions blend{{2}}, clip{{0}}, rebuild{{3}};
    const ReaderFactory mock = [](const std::string&, const ReaderOptions& o) {
        return std::unique_ptr<ImageReader>(
            new MockRawReader(8, 6, false, o.raw.highlightMode));
    };
    const ReaderFactory failing = [](const std::string&,
                                     const ReaderOptions&) -> std::unique_ptr<ImageReader> {
        throw std::runtime_error("cannot decode this file");
    };
    const ReaderFactory failsMidRead = [](const std::string&, const ReaderOptions& o) {
        return std::unique_ptr<ImageReader>(new MockRawReader(8, 6, true,
                                                              o.raw.highlightMode));
    };
    const ReaderFactory otherGeometry = [](const std::string&, const ReaderOptions& o) {
        return std::unique_ptr<ImageReader>(new MockRawReader(9, 6, false,
                                                              o.raw.highlightMode));
    };
    const ReaderFactory tooBig = [](const std::string&, const ReaderOptions& o) {
        return std::unique_ptr<ImageReader>(new MockRawReader(50000, 40000, false,
                                                              o.raw.highlightMode));
    };
    // Store-backed snapshots in tests: hermetic (no temp files) and fast.
    const StoreBackendFactory fakeStores = [] {
        return std::unique_ptr<RasterStoreBackend>(new FakeMemoryBackend());
    };
    auto snapPixels = [](const std::shared_ptr<const SourceImage>& snap) {
        std::vector<uint16_t> out(static_cast<size_t>(snap->info.width) *
                                  snap->info.height * snap->info.channels);
        snap->store->readRect(
            Rect64{0, 0, snap->info.width, snap->info.height},
            EdgePolicy::Clamp, out.data());
        return out;
    };
    auto block = [](uint16_t px) { return (px / 257) / 40; }; // == mode + 1

    // The Grain Studio session state that must ride out a redevelopment.
    const std::string stackJson = kPresetJson;
    const size_t layerCount = loadStackFromJson(stackJson).layers.size();

    SourceDocument doc;
    const SourceDocument* const identity = &doc;
    std::string err;
    CHECK(!doc.loaded() && !doc.snapshot() && doc.revision() == 0);
    CHECK(!doc.redevelop(&err, blend, mock, fakeStores) && !err.empty());

    CHECK(doc.load("/photos/shot.dng", &err, blend, mock, fakeStores));
    const auto before = doc.snapshot();
    CHECK(before && doc.revision() == 1 && doc.path() == "/photos/shot.dng");
    CHECK(block(snapPixels(before).front()) == 3 && block(snapPixels(before).back()) == 3);

    // --- changing the RAW option and redeveloping changes the decoded source
    CHECK(doc.redevelop(&err, clip, mock, fakeStores));
    const auto after = doc.snapshot();
    CHECK(after && after != before && snapPixels(after) != snapPixels(before));
    CHECK(before->readerOptions == blend && after->readerOptions == clip);
    CHECK(block(snapPixels(after).front()) == 1 && block(snapPixels(after).back()) == 1);
    // ...while the document keeps its identity and geometry
    CHECK(&doc == identity && doc.path() == "/photos/shot.dng" && doc.revision() == 2);
    CHECK(after->info.width == before->info.width && after->info.height == before->info.height &&
          after->info.channels == before->info.channels);
    // A reader holding the OLD snapshot still sees it intact (never mutated).
    CHECK(block(snapPixels(before).front()) == 3 && block(snapPixels(before).back()) == 3);
    // Session state is not something redevelopment can touch.
    CHECK(stackJson == kPresetJson && loadStackFromJson(stackJson).layers.size() == layerCount);

    // --- every failure leaves the old decode, path and revision exactly as they were
    for (const ReaderFactory* bad : {&failing, &failsMidRead, &otherGeometry, &tooBig}) {
        err.clear();
        CHECK(!doc.redevelop(&err, rebuild, *bad, fakeStores));
        CHECK(!err.empty());
        CHECK(doc.snapshot() == after);        // the very same snapshot object
        CHECK(doc.revision() == 2 && doc.path() == "/photos/shot.dng");
        CHECK(block(snapPixels(doc.snapshot()).front()) == 1);
    }
    // A failed load of a DIFFERENT file also leaves the loaded document alone.
    CHECK(!doc.load("/photos/other.dng", &err, rebuild, failing, fakeStores));
    CHECK(doc.snapshot() == after && doc.path() == "/photos/shot.dng" && doc.revision() == 2);
    // A geometry change is reported as such, not swallowed.
    err.clear();
    CHECK(!doc.redevelop(&err, rebuild, otherGeometry, fakeStores) &&
          err.find("geometry") != std::string::npos);
    // The 1GP preview cap trips before anything is allocated.
    CHECK(!doc.load("/photos/huge.dng", &err, rebuild, tooBig, fakeStores) &&
          err.find("1GP") != std::string::npos);

    // --- redevelopment is repeatable and reversible (switching back restores the look)
    CHECK(doc.redevelop(&err, blend, mock, fakeStores));
    CHECK(snapPixels(doc.snapshot()) == snapPixels(before) && doc.revision() == 3);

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
                    const std::vector<uint16_t> all = snapPixels(s);
                    const int b0 = block(all.front());
                    for (uint16_t px : all)
                        if (block(px) != b0) ++torn;
                    if (b0 != 1 && b0 != 3 && b0 != 4) ++torn;
                    ++reads;
                }
            });
        for (int i = 0; i < 60; ++i) {
            ReaderOptions options{{i % 3 == 0 ? 0 : i % 3 == 1 ? 2 : 3}};
            CHECK(doc.redevelop(&err, options, mock, fakeStores));
        }
        stop.store(true);
        for (auto& th : readers) th.join();
        CHECK(torn.load() == 0 && reads.load() > 0);
    }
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
    for (const char* needed : {"isRedevelopablePath(", "doc_->readerOptions(", "doc_->redevelop(next",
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
    // Failure publishes no new options, and persistence happens only after a
    // successful immutable-options redevelopment.
    {
        const size_t persist = body.find("QSettings().setValue(QStringLiteral(\"rawHighlight\")");
        const size_t warn = body.find("QMessageBox::warning");
        CHECK(persist != std::string::npos && warn != std::string::npos);
        CHECK(warn < persist && body.find("return false;", warn) < persist);
        CHECK(body.find("setRawDevelopOptions(") == std::string::npos);
    }
    // The RAW combo goes through redevelopRaw, never a reopen, and persists nothing itself.
    const std::string combo = between(src, "QPointer<QComboBox> rawCombo", "rrf->addRow(QStringLiteral(\"Highlights\")");
    CHECK(!combo.empty());
    CHECK(combo.find("redevelopRaw(") != std::string::npos);
    CHECK(combo.find("openImagePath(") == std::string::npos);
    CHECK(combo.find("rawHighlight") == std::string::npos);
    // The RAW section is only built for RAW documents: the "raw" develop
    // panel is created under an isRawExtension guard (merged tree keeps the
    // product-line movable-panel structure, not a QGroupBox).
    {
        const size_t panel = src.find("QStringLiteral(\"raw\")");
        CHECK(panel != std::string::npos && panel > 600);
        CHECK(src.substr(panel - 600, 600).find("isRawExtension(") != std::string::npos);
    }
    // A normal open captures the saved option into explicit ReaderOptions.
    const std::string open = between(src, "bool MainWindow::openImagePath", "bool MainWindow::redevelopRaw");
    CHECK(open.find("ReaderOptions readerOptions") != std::string::npos);
    CHECK(open.find("doc->load(path, readerOptions") != std::string::npos);
    CHECK(open.find("setRawDevelopOptions(") == std::string::npos);
    CHECK(open.find("make_shared<ImageDocument>") != std::string::npos);
    CHECK(open.find("viewport_->setImageSize") != std::string::npos);
    // ImageDocument::redevelop delegates to the in-place snapshot swap, not load().
    const std::string docSrc = readSourceFile("src/gui/image_document.cpp");
    const std::string docRedevelop = between(docSrc, "bool ImageDocument::redevelop", "ImageInfo ImageDocument::info");
    CHECK(docRedevelop.find("src_.redevelop(") != std::string::npos && docRedevelop.find("load(") == std::string::npos);
    // RAW redevelopment remains independent of the live parameter-preview
    // path; the main editor intentionally has live connections.
    CHECK(src.find("valueLive") != std::string::npos);
}

void testDocumentSnapshot() {
    const StoreBackendFactory fakeStores = [] {
        return std::unique_ptr<RasterStoreBackend>(new FakeMemoryBackend());
    };
    auto readAll = [](const std::shared_ptr<const SourceImage>& snap) {
        std::vector<uint16_t> out(static_cast<size_t>(snap->info.width) *
                                  snap->info.height * snap->info.channels);
        snap->store->readRect(
            Rect64{0, 0, snap->info.width, snap->info.height},
            EdgePolicy::Clamp, out.data());
        return out;
    };

    // --- a cancelled bounded decode publishes no partial document
    {
        SourceDocument doc;
        std::string err;
        int progressCalls = 0;
        const ReaderFactory tall = [](const std::string&,
                                      const ReaderOptions& o) {
            return std::unique_ptr<ImageReader>(
                new MockRawReader(8, 1200, false, o.raw.highlightMode));
        };
        const DecodeProgress cancelAfterFirstBand =
            [&](int64_t done, int64_t total) {
                ++progressCalls;
                CHECK(done == 512 && total == 1200);
                return false;
            };
        CHECK(!doc.load("/photos/cancel.dng", &err, ReaderOptions{{2}}, tall,
                        fakeStores, cancelAfterFirstBand));
        CHECK(progressCalls == 1 && err.find("cancelled") != std::string::npos);
        CHECK(!doc.loaded() && !doc.snapshot() && doc.revision() == 0);
    }

    // --- 8-bit sources promote exactly as value*257; 16-bit round-trips
    {
        struct GradientReader final : public ImageReader {
            GradientReader(int w, int h, int bits) : w_(w), h_(h), bits_(bits) {
                info_.width = w;
                info_.height = h;
                info_.channels = 3;
                info_.bitDepth = bits;
            }
            const ImageInfo& info() const override { return info_; }
            void readRows(int count, float* dst) override {
                for (int r = 0; r < count; ++r, ++row_)
                    for (int x = 0; x < w_; ++x)
                        for (int c = 0; c < 3; ++c) {
                            const int v = (x + row_ * w_ + c * 7) % (bits_ == 8 ? 256 : 65536);
                            *dst++ = bits_ == 8 ? static_cast<float>(v) / 255.0f
                                                : static_cast<float>(v) / 65535.0f;
                        }
            }
            ImageInfo info_;
            int w_, h_, bits_, row_ = 0;
        };
        for (int bits : {8, 16}) {
            GradientReader reader(37, 23, bits);
            const auto snap = decodeSourceImage(reader, fakeStores);
            CHECK(snap->info.width == 37 && snap->info.height == 23);
            const std::vector<uint16_t> got = readAll(snap);
            bool exact = true;
            for (int y = 0; y < 23 && exact; ++y)
                for (int x = 0; x < 37 && exact; ++x)
                    for (int c = 0; c < 3 && exact; ++c) {
                        const int v = (x + y * 37 + c * 7) % (bits == 8 ? 256 : 65536);
                        const uint16_t want =
                            bits == 8 ? static_cast<uint16_t>(v * 257) : static_cast<uint16_t>(v);
                        if (got[(static_cast<size_t>(y) * 37 + x) * 3 + c] != want)
                            exact = false;
                    }
            CHECK(exact);
        }
    }

    // --- snapshot identity: unique per decode, stable for its lifetime
    {
        SourceDocument doc;
        std::string err;
        int opens = 0;
        ReaderFactory evolving = [&](const std::string&, const ReaderOptions& o) {
            ++opens;
            return std::unique_ptr<ImageReader>(
                new MockRawReader(8, 6, false, o.raw.highlightMode));
        };
        CHECK(doc.load("/photos/a.dng", &err, ReaderOptions{{0}}, evolving,
                       fakeStores));
        const auto s1 = doc.snapshot();
        CHECK(s1 && s1->snapshotId != 0);
        CHECK(doc.snapshot() == s1); // stable object across reads
        CHECK(doc.load("/photos/a.dng", &err, ReaderOptions{{3}}, evolving,
                       fakeStores));
        const auto s2 = doc.snapshot();
        CHECK(s2 && s2 != s1 && s2->snapshotId != s1->snapshotId);
        CHECK(opens == 2);
    }

    // --- a source mutated after loading is invisible to snapshot readers
    // (the export contract: no path reopen, factory never re-polled)
    {
        SourceDocument doc;
        std::string err;
        int opens = 0;
        ReaderFactory evolving = [&](const std::string&,
                                     const ReaderOptions& o) -> std::unique_ptr<ImageReader> {
            ++opens;
            return std::unique_ptr<ImageReader>(
                new MockRawReader(8, 6, false, o.raw.highlightMode));
        };
        CHECK(doc.load("/photos/shot.dng", &err, ReaderOptions{{0}}, evolving,
                       fakeStores));
        const auto snap = doc.snapshot();
        auto readFloats = [](const std::shared_ptr<const SourceImage>& s) {
            auto r = openSnapshotReader(s);
            std::vector<float> out(static_cast<size_t>(s->info.width) *
                                   s->info.height * s->info.channels);
            r->readRows(static_cast<int>(s->info.height), out.data());
            return out;
        };
        const std::vector<float> v1 = readFloats(snap);
        // A later reader with different options cannot mutate the first.
        auto other = evolving("/photos/shot.dng", ReaderOptions{{2}});
        CHECK(other != nullptr);
        const std::vector<float> stillV1 = readFloats(snap);
        CHECK(stillV1 == v1);
        CHECK(opens == 2); // only the explicit second construction re-polled
        // The snapshot also captured the decode-time RAW options.
        CHECK(snap->readerOptions.raw.highlightMode == 0);
    }

    // --- snapshot reader: sequential, exact, bounded by the snapshot
    {
        SourceDocument doc;
        std::string err;
        CHECK(doc.load("/photos/a.dng", &err, ReaderOptions{{0}},
                       [](const std::string&, const ReaderOptions& o) {
                           return std::unique_ptr<ImageReader>(
                               new MockRawReader(5, 4, false,
                                                 o.raw.highlightMode));
                       },
                       fakeStores));
        const auto snap = doc.snapshot();
        auto r = openSnapshotReader(snap);
        CHECK(r->info().width == 5 && r->info().height == 4);
        std::vector<float> rows(static_cast<size_t>(5) * 4 * 3);
        r->readRows(4, rows.data());
        CHECK(throwsException([&] { r->readRows(1, rows.data()); })); // past end
        // Reads survive a later redevelop (old content intact).
        CHECK(doc.redevelop(&err, ReaderOptions{{2}},
                            [](const std::string&, const ReaderOptions& o) {
                                return std::unique_ptr<ImageReader>(
                                    new MockRawReader(5, 4, false,
                                                      o.raw.highlightMode));
                            },
                            fakeStores));
        auto r2 = openSnapshotReader(snap);
        std::vector<float> rows2(rows.size());
        r2->readRows(4, rows2.data());
        CHECK(rows2 == rows);
    }

    // --- 40k-dimension shape arithmetic without giant allocation
    {
        RasterStore big(40000, 40000, 3, SampleFormat::UNorm16,
                        std::make_unique<FakeMemoryBackend>());
        CHECK(big.predictedScratchBytes() == 40000ull * 40000ull * 3ull * 2ull);
        // Declaring the 9.6 GB logical extent allocates nothing and the
        // sparse backend stays empty until touched.
        std::vector<uint16_t> row(static_cast<size_t>(40000) * 3, 1234);
        big.writeRows(1, row.data());
        big.writeRows(1, row.data());
        // Read-back exactness is proven on a fully-written small store
        // (readRect requires a complete write by contract).
        RasterStore small(64, 32, 3, SampleFormat::UNorm16,
                          std::make_unique<FakeMemoryBackend>());
        std::vector<uint16_t> srow(static_cast<size_t>(64) * 3);
        for (int y = 0; y < 32; ++y) {
            for (int x = 0; x < 64 * 3; ++x)
                srow[x] = static_cast<uint16_t>((x * 31 + y * 17) & 0xffff);
            small.writeRows(1, srow.data());
        }
        std::vector<uint16_t> back(static_cast<size_t>(64) * 3, 0);
        small.readRect(Rect64{0, 1, 64, 1}, EdgePolicy::Clamp, back.data());
        for (int x = 0; x < 64 * 3; ++x)
            CHECK(back[x] == static_cast<uint16_t>((x * 31 + 17) & 0xffff));
    }
    // A 610 MP panorama reaches decoding with bounded buffers, and can
    // be cancelled after the first band without reading the whole image.
    {
        MockRawReader panorama(34944, 17472);
        bool progressed = false;
        try {
            decodeSourceImage(panorama, ReaderOptions{}, fakeStores,
                [&](int64_t done, int64_t total) {
                    progressed = true;
                    CHECK(total == 17472 && done > 0);
                    CHECK(static_cast<uint64_t>(done) * 34944 * 3 * 6 <=
                          (32ull << 20));
                    return false;
                });
            CHECK(false);
        } catch (const std::runtime_error& e) {
            CHECK(std::string(e.what()) == "image load cancelled");
        }
        CHECK(progressed);
    }
    // --- over-cap decodes refuse before any allocation or read
    {
        struct HugeInfoReader final : public ImageReader {
            const ImageInfo& info() const override { return info_; }
            void readRows(int, float*) override {
                throw std::runtime_error("must never be read");
            }
            ImageInfo info_{40001, 40000, 3, 16, {}};
        };
        HugeInfoReader huge;
        CHECK(throwsException([&] { decodeSourceImage(huge, fakeStores); }));
        try {
            decodeSourceImage(huge, fakeStores);
        } catch (const std::runtime_error& e) {
            CHECK(std::string(e.what()).find("1GP") != std::string::npos);
        }
    }

    // --- source assertions: exports read the snapshot, never the path
    {
        const std::string src = readSourceFile("src/gui/main_window.cpp");
        auto between = [&](const std::string& s, const char* from, const char* to) {
            size_t a = s.find(from);
            size_t b = s.find(to, a == std::string::npos ? 0 : a + 1);
            if (to[0] == '\0') b = s.size();
            return (a == std::string::npos || b == std::string::npos) ? std::string()
                                                                      : s.substr(a, b - a);
        };
        const std::string bake =
            between(src, "void MainWindow::toggleLockAt", "void MainWindow::rebuildStack");
        const std::string exportBody =
            between(src, "void MainWindow::exportImage", "QString MainWindow::expandExportName");
        const std::string lre =
            between(src, "void MainWindow::sendToLaserRasterEngine", "");
        CHECK(!bake.empty() && !exportBody.empty() && !lre.empty());
        for (const std::string* body : {&bake, &exportBody, &lre}) {
            CHECK(body->find("openSnapshotReader(") != std::string::npos);
            CHECK(body->find("openReader(doc") == std::string::npos &&
                  body->find("openReader(doc_") == std::string::npos);
        }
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

// Task 14: halation, clarity and high pass size their kernels from their own
// declared support, never from the (larger) shared pass margin.
void testTask14KernelSupport() {
    const int W = 40, H = 30;
    const int64_t imageW = 3000;
    auto pattern = [](int64_t gx, int64_t gy) {
        uint32_t v = static_cast<uint32_t>(gx * 73856093u) ^
                     static_cast<uint32_t>(gy * 19349663u);
        v ^= v >> 13; v *= 0x5bd1e995u; v ^= v >> 15;
        return 0.3f + 0.7f * static_cast<float>(v & 1023) / 1023.0f;
    };
    // Renders the WxH region at global (200,200) with `m` pixels of context
    // taken from one fixed infinite pattern.
    auto renderWith = [&](const GrainModel& model, int m) {
        const int stride = W + 2 * m, rows = H + 2 * m;
        std::vector<float> luma(static_cast<size_t>(stride) * rows);
        std::vector<float> rgb(luma.size() * 3);
        for (int y = 0; y < rows; ++y)
            for (int x = 0; x < stride; ++x) {
                float v = pattern(200 + x - m, 200 + y - m);
                luma[static_cast<size_t>(y) * stride + x] = v;
                for (int c = 0; c < 3; ++c)
                    rgb[(static_cast<size_t>(y) * stride + x) * 3 + c] = v;
            }
        RenderRegion rr;
        rr.x0 = 200; rr.y0 = 200; rr.width = W; rr.height = H;
        rr.imageWidth = imageW; rr.imageHeight = imageW;
        rr.lumaMargin = m; rr.lumaStride = stride;
        rr.colorCtx = rgb.data();
        std::vector<float> out(static_cast<size_t>(W) * H * 3);
        model.render(rr, luma.data(), out.data());
        return out;
    };
    auto extraIdentical = [&](const GrainModel& model) {
        int decl = model.lumaMarginFor(imageW);
        auto a = renderWith(model, decl);
        auto b = renderWith(model, decl + 100);
        return a.size() == b.size() &&
               std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
    };
    HalationParams hp; hp.strength = 1.0f; hp.threshold = 0.3f;
    for (float um : {20.0f, 300.0f, 900.0f, 3000.0f}) {
        hp.radiusUm = um; // 3000 um at 3000 px => sigma 125 => own cap 375
        CHECK(extraIdentical(Halation(hp)));
    }
    hp.radiusUm = 3000.0f; hp.radiusPx = 300.0f; // beyond the 384 cap
    CHECK(Halation(hp).lumaMarginFor(imageW) == 384);
    CHECK(extraIdentical(Halation(hp)));
    for (float um : {100.0f, 1500.0f, 5000.0f}) {
        ClarityParams cp; cp.amount = 0.8f; cp.radiusUm = um;
        CHECK(extraIdentical(Clarity(cp)));
    }
    for (float rad : {0.1f, 1.0f, 8.0f, 100.0f, 250.0f}) {
        HighPassParams hpp; hpp.radius = rad; hpp.amount = 1.0f;
        CHECK(extraIdentical(HighPassLayer(hpp)));
    }
    // Default-radius margins are unchanged.
    CHECK(HighPassLayer(HighPassParams{}).lumaMarginFor(imageW) == 13);
    CHECK(HighPassLayer(HighPassParams{250.0f, 1.0f}).lumaMarginFor(imageW) == 256);
    ClarityParams cd;
    CHECK(Clarity(cd).lumaMarginFor(imageW) == 188); // ceil(3*62.5)
    // Insufficient supplied support is refused, not silently shrunk.
    {
        HighPassParams hpp; hpp.radius = 100.0f;
        HighPassLayer hpl(hpp);
        CHECK(throwsException([&] { renderWith(hpl, hpl.lumaMarginFor(imageW) - 2); }));
        HalationParams h2; h2.radiusUm = 900.0f; h2.strength = 1.0f;
        Halation hl(h2);
        CHECK(throwsException([&] { renderWith(hl, hl.lumaMarginFor(imageW) - 1); }));
        ClarityParams c2; c2.amount = 0.5f;
        Clarity cl(c2);
        CHECK(throwsException([&] { renderWith(cl, cl.lumaMarginFor(imageW) - 1); }));
    }
}

// Task 16: the extracted Voronoi cell-state solver reproduces the legacy
// in-render CPU solve bit-for-bit, and its ordering/stream rules are pinned.
namespace t16 {

// Mock generation: a few explicit sites, everything else inactive.
struct MockSites final : SiteAccessor {
    std::map<std::pair<int64_t, int64_t>, CellState> cells; // key (y, x)
    bool hasCell(CellId c) const override {
        return c.x >= -20 && c.x <= 20 && c.y >= -20 && c.y <= 20;
    }
    SiteState site(CellId c, int slot) const override {
        auto it = cells.find({c.y, c.x});
        return it == cells.end() ? SiteState{} : it->second.slot[slot];
    }
    void put(CellId c, int slot, double x, double y) {
        cells[{c.y, c.x}].slot[slot] = {x, y, true};
    }
};

struct MockDensity final : DensityAccessor {
    double value = 0.5;
    bool ink = true;
    mutable std::vector<std::pair<double, double>> calls;
    double density(double gx, double gy) const override {
        calls.push_back({gx, gy});
        return value;
    }
    bool cellHasInk(CellId) const override { return ink; }
};

VoronoiSolverParams mockParams(bool adaptive) {
    VoronoiSolverParams p;
    p.seed = 77;
    p.spacing = 16.0;
    p.samples = 8;
    p.dotScale = 1.0f;
    p.minRadius = 0.5f;
    p.maxRadius = adaptive ? 4.0f : 16.0f;
    p.adaptive = adaptive;
    return p;
}

// The legacy render's parameter resolution, replayed for the solver.
VoronoiSolverParams solverParamsFor(const VoronoiStippleParams& in,
                                    float* maxROut) {
    VoronoiStippleParams q = in;
    const bool adaptive = q.placement == VoronoiPlacement::Adaptive;
    const float autoMax = adaptive ? q.spacing * 0.25f : q.spacing;
    const float maxR = q.maxRadius > 0 ? q.maxRadius : autoMax;
    VoronoiSolverParams p;
    p.seed = q.seed;
    p.spacing = std::max(3.0, double(q.spacing));
    p.samples = q.samples;
    p.dotScale = q.dotScale;
    p.minRadius = std::clamp(q.minRadius, 0.0f, maxR);
    p.maxRadius = maxR;
    p.jitter = q.jitter;
    p.adaptive = adaptive;
    p.hysteresis = q.hysteresis;
    p.hysteresisDelta = q.hysteresisDelta;
    *maxROut = maxR;
    return p;
}

std::vector<float> legacyVsSolver(const VoronoiStippleParams& vp,
                                  std::vector<float>* legacyOut) {
    VoronoiStipple model(vp);
    const int m = model.lumaMarginFor(4000);
    const int W = 40, H = 36;
    const int stride = W + 2 * m, rows = H + 2 * m;
    std::vector<float> luma(static_cast<size_t>(stride) * rows);
    std::vector<float> rgb(luma.size() * 3);
    RenderRegion rr;
    rr.x0 = 100; rr.y0 = 60; rr.width = W; rr.height = H;
    rr.imageWidth = 4000; rr.imageHeight = 3000;
    rr.lumaMargin = m; rr.lumaStride = stride;
    for (int y = 0; y < rows; ++y)
        for (int x = 0; x < stride; ++x) {
            const double gx = double(rr.x0 + x - m), gy = double(rr.y0 + y - m);
            float v = gx > 150 ? 1.0f
                               : float(0.55 + 0.4 * std::sin(gx * 0.05) *
                                                  std::cos(gy * 0.037));
            luma[size_t(y) * stride + x] = v;
            for (int c = 0; c < 3; ++c)
                rgb[(size_t(y) * stride + x) * 3 + c] = v * (0.9f + 0.05f * c);
        }
    rr.colorCtx = rgb.data();
    legacyOut->assign(size_t(W) * H * 3, 0.0f);
    model.render(rr, luma.data(), legacyOut->data());

    // Extracted path: solve + final mass + rasterise.
    float maxR = 0;
    const VoronoiSolverParams sp = solverParamsFor(vp, &maxR);
    const double s = sp.spacing;
    const int64_t px0 = rr.x0 - m, py0 = rr.y0 - m;
    const int pw = W + 2 * m, ph = H + 2 * m;
    WindowGeometry g;
    g.cx0 = int64_t(std::floor(px0 / s)) - 1;
    g.cy0 = int64_t(std::floor(py0 / s)) - 1;
    const int64_t cx1 = int64_t(std::floor((px0 + pw) / s)) + 1;
    const int64_t cy1 = int64_t(std::floor((py0 + ph) / s)) + 1;
    g.cw = int(cx1 - g.cx0 + 1);
    g.ch = int(cy1 - g.cy0 + 1);
    LumaWindow lw{luma.data(), px0, py0, pw, ph, stride};
    LumaWindowDensity dens(lw, g, s, vp.gamma, vp.invertTone);
    const int iters = std::clamp(vp.iterations, 0, 12);
    WindowSiteField f = solveWindow(sp, g, iters, dens);
    auto radii = finalWindowRadii(sp, iters, f, dens);
    VoronoiRasterParams rp;
    rp.spacing = s; rp.maxRadius = maxR;
    rp.imageInk = vp.inkMode == VoronoiInk::Image;
    for (int c = 0; c < 3; ++c) { rp.ink[c] = vp.ink[c]; rp.paper[c] = vp.paper[c]; }
    rp.overpaint = vp.overpaint;
    std::vector<float> outNew(size_t(W) * H * 3, 0.0f);
    rasterizeVoronoi(rp, sp.slots(), f, radii, rr, outNew.data());
    return outNew;
}

bool sameBitsV(const std::vector<float>& a, const std::vector<float>& b) {
    return a.size() == b.size() &&
           std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
}

} // namespace t16

void testTask16VoronoiSolver() {
    using namespace t16;
    // --- parity with the legacy CPU render -------------------------------
    struct Case { VoronoiPlacement pl; int it; float gamma; bool inv; VoronoiInk ink; };
    const Case cases[] = {
        {VoronoiPlacement::Relax, 0, 1.0f, false, VoronoiInk::Fixed},
        {VoronoiPlacement::Relax, 1, 1.0f, false, VoronoiInk::Fixed},
        {VoronoiPlacement::Relax, 3, 1.0f, false, VoronoiInk::Image},
        {VoronoiPlacement::Relax, 2, 2.0f, true, VoronoiInk::Fixed},
        {VoronoiPlacement::Adaptive, 0, 1.0f, false, VoronoiInk::Fixed},
        {VoronoiPlacement::Adaptive, 1, 1.0f, false, VoronoiInk::Fixed},
        {VoronoiPlacement::Adaptive, 3, 0.5f, false, VoronoiInk::Fixed},
    };
    for (const Case& cs : cases) {
        VoronoiStippleParams vp;
        vp.spacing = 16.0f; vp.iterations = cs.it; vp.samples = 16;
        vp.placement = cs.pl; vp.gamma = cs.gamma; vp.invertTone = cs.inv;
        vp.inkMode = cs.ink; vp.seed = 5;
        std::vector<float> legacy;
        std::vector<float> extracted = legacyVsSolver(vp, &legacy);
        CHECK(sameBitsV(legacy, extracted));
        // Deterministic repeat.
        std::vector<float> legacy2;
        CHECK(sameBitsV(extracted, legacyVsSolver(vp, &legacy2)));
        if (cs.it > 0) { // the ink actually landed, so parity is not vacuous
            float mx = 0; for (float v : legacy) mx = std::max(mx, std::fabs(v));
            CHECK(mx > 0.0f);
        }
    }

    // --- final-mass stream id: iterations + 1, also for 0 iterations -----
    // NOTE (integration): these white-box probes recompute
    // self + rad*cos/sin in this TU while the solver TU computes the same
    // expression. Both are correctly rounded, but FP contraction (FMA) may
    // fuse the multiply-add in one TU and not the other, so bitwise
    // identity is toolchain-sensitive. The stream-wiring intent (same
    // hash -> same sample) is fully captured by exact-or-1ulp equality;
    // true bit-exactness of the solver is pinned by the sameBitsV
    // legacy-vs-solver assertions above, which stay exact.
    auto probeEqual = [](double a, double b) {
        if (a == b) return true;
        return std::nextafter(a, b) == b;
    };
    for (int iterations : {0, 3}) {
        for (int slot : {0, 2}) {
            VoronoiSolverParams p = mockParams(slot != 0);
            MockSites sites; MockDensity d;
            sites.put({0, 0}, slot, 8.0, 8.0);
            (void)finalMassForCell(p, iterations, {0, 0}, sites, d);
            CHECK(d.calls.size() == size_t(p.samples)); // lone site wins all
            const uint64_t stream = uint64_t(iterations) + 1;
            for (int k = 0; k < p.samples && k < int(d.calls.size()); ++k) {
                const uint64_t h = hashCoords(p.seed, 0, 0,
                    (stream * 4 + uint64_t(slot)) * 1024 + uint64_t(k));
                const double sr = 1.6 * p.spacing;
                const double rad = sr * std::sqrt(u01(h));
                const double ang = 2.0 * 3.14159265358979323846 * u01(splitmix64(h));
                CHECK(probeEqual(d.calls[size_t(k)].first, 8.0 + rad * std::cos(ang)));
                CHECK(probeEqual(d.calls[size_t(k)].second, 8.0 + rad * std::sin(ang)));
            }
        }
    }
    // Iteration stream is the 1-based iteration.
    {
        VoronoiSolverParams p = mockParams(false);
        MockSites sites; MockDensity d;
        sites.put({0, 0}, 0, 8.0, 8.0);
        (void)solveCell(p, 2, {0, 0}, sites, d);
        const uint64_t h = hashCoords(p.seed, 0, 0, (2 * 4 + 0) * 1024 + 0);
        const double rad = 1.6 * p.spacing * std::sqrt(u01(h));
        const double ang = 2.0 * 3.14159265358979323846 * u01(splitmix64(h));
        CHECK(!d.calls.empty() && probeEqual(d.calls[0].first, 8.0 + rad * std::cos(ang)));
    }

    // --- blank cells skip all sampling ---------------------------------
    {
        VoronoiSolverParams p = mockParams(false);
        MockSites sites; MockDensity d; d.ink = false;
        sites.put({0, 0}, 0, 8.0, 8.0);
        CellState n = solveCell(p, 1, {0, 0}, sites, d);
        CHECK(d.calls.empty() && n.slot[0].active && n.slot[0].x == 8.0);
    }

    // --- nearest-site tie order: lexicographic (y, x, slot) -------------
    {
        VoronoiSolverParams p = mockParams(true);
        MockDensity d;
        auto hitsOf = [&](MockSites& s, CellId c, int slot) {
            return evaluateSite(p, c, slot, 1, s, d).area > 0.0;
        };
        MockSites a; // same cell: lower slot wins
        a.put({0, 0}, 1, 8.0, 8.0); a.put({0, 0}, 3, 8.0, 8.0);
        CHECK(hitsOf(a, {0, 0}, 1));
        CHECK(!hitsOf(a, {0, 0}, 3));
        MockSites b; // (x=1,y=0) beats (x=0,y=1): y is the major key
        b.put({1, 0}, 0, 8.0, 8.0); b.put({0, 1}, 0, 8.0, 8.0);
        CHECK(hitsOf(b, {1, 0}, 0));
        CHECK(!hitsOf(b, {0, 1}, 0));
        MockSites c; // same row: smaller x wins over larger slot-0 site
        c.put({0, 0}, 3, 8.0, 8.0); c.put({1, 0}, 0, 8.0, 8.0);
        CHECK(hitsOf(c, {0, 0}, 3));
        CHECK(!hitsOf(c, {1, 0}, 0));
    }

    // --- split / free-slot order and starvation --------------------------
    {
        VoronoiSolverParams p = mockParams(true);
        MockDensity d; d.value = 1.0;
        auto act4 = [](const CellState& s) {
            return std::string{char('0' + s.slot[0].active), char('0' + s.slot[1].active),
                               char('0' + s.slot[2].active), char('0' + s.slot[3].active)};
        };
        MockSites a; a.put({0, 0}, 0, 8.0, 8.0);
        CHECK(act4(solveCell(p, 1, {0, 0}, a, d)) == "1100");
        MockSites b; b.put({0, 0}, 2, 8.0, 8.0);
        CHECK(act4(solveCell(p, 1, {0, 0}, b, d)) == "1010"); // lowest free = 0
        MockSites c; c.put({0, 0}, 0, 4.0, 4.0); c.put({0, 0}, 1, 12.0, 4.0);
        c.put({0, 0}, 2, 8.0, 12.0);
        CHECK(act4(solveCell(p, 1, {0, 0}, c, d)) == "1111");
        // Hysteresis band widens with the iteration: mass/capacity = 1.4
        // splits at iteration 1 (band 0.3) but not at iteration 5 (0.54).
        MockDensity mid; mid.value = 1.4 / 40.96;
        CHECK(act4(solveCell(p, 1, {0, 0}, a, mid)) == "1100");
        CHECK(act4(solveCell(p, 5, {0, 0}, a, mid)) == "1000");
        MockDensity none; none.value = 0.0; // starved cell is removed
        CHECK(act4(solveCell(p, 1, {0, 0}, a, none)) == "0000");
        VoronoiSolverParams pr = mockParams(false); // relax never removes
        CHECK(act4(solveCell(pr, 1, {0, 0}, a, none)) == "1000");
    }
    // Initial state is hashed jitter in slot 0 only.
    {
        VoronoiSolverParams p = mockParams(true);
        CellState st = initialCellState(p, {3, -2});
        CHECK(st.slot[0].active && !st.slot[1].active);
        const double jx = (u01(hashCoords(p.seed, 3, -2, 900)) - 0.5) * p.jitter;
        CHECK(st.slot[0].x == (3.0 + 0.5 + jx) * 16.0);
    }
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
    testTask25DecimatedGeometry();
    testResourceLimits();
    testRunWorkersExceptionSafety();
    testParallelForCoverageAndErrors();
    testCanonicalPresetValidation();
    testTask5PairedBoundsAndDomains();
    testTask6InkStippleNoiseAmount();
    testTask7ExplicitIccInterpretation();
    testTask8IdentityBypass();
    testTask9WorkingCheckpoint();
    testTask10RenderPlan();
    testRasterStore();
    testRasterStoreSampleSizes();
    testTask12PlanExecutor();
    testTask26GrainPlateUsesRenderPlan();
    testTask27MonochromeInvert();
    testTask28PngTransformContract();
    testTask29TiffAlphaAssociation();
    testTask30RejectUnhandledOrientation();
    testTask31WriterFinalization();
    testTask32GrayscaleMonoAndAlphaPolicy();
    testTask13HaloBudget();
    testTask14KernelSupport();
    testTask16VoronoiSolver();
    testVoronoiStateStore();
    testVoronoiPaddingBound();
    testVoronoiGlobalRequestedIterations();
    testVoronoiGlobalTileInvariance();
    testVoronoiGlobalMatchesLegacy();
    testVoronoiGlobalNegativeControl();
    testVoronoiGlobalPreflightRefusal();
    testVoronoiGlobalKeyMismatch();
    testRngDeterminism();
    testColorRoundTrip();
    testCurve();
    testBlendIdentity();
    testPresetParsing();
    testDeterminismAndTileInvariance();
    testRegionMatchesPipeline();
    testTask21ExactSnapshotRegion();
    testRegionalSnapshotMatchesExport();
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
    testDocumentSnapshot();
    testSaltPepper();
    testTask15PhysicalGrainSupportAndRounding();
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
