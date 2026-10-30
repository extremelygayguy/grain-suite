// graingen — grain texture generator CLI (Phase 1).
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

#include "core/color.h"
#include "core/pipeline.h"
#include "core/resource_limits.h"
#include "core/stack.h"
#include "io/image_io.h"
#include "io/test_chart.h"

namespace {

using namespace grain;

const char* kUsage = R"(graingen — film & procedural grain texture generator

Usage:
  graingen apply -i <input> -o <out.tif|png> -p <preset.json> [options]
      Apply a grain stack to an image. Input: TIFF, PNG, JPEG, or camera
      RAW (DNG, CR2/CR3, NEF, ARW, RAF, ORF, RW2, and more via LibRaw;
      developed with as-shot white balance into sRGB 16-bit).
      --bit-depth 8|16      output bit depth (default: match input)
      --dpi <n>             embed print resolution metadata
      --compression none|lzw|zip   TIFF compression (default zip)
      --opacity-scale <f>   master grain intensity multiplier (default 1)
      --grain-plate <path>  also export the grain alone over mid-gray
      --tile <n>            processing tile size (default 512)
      --threads <n>         worker threads (default: all cores)
      --memory-budget <MB>  per-stage working-memory budget (default 4096)
      --scratch-budget <MB> accepted but not yet enforced (see below)

  graingen plate -o <out.tif|png> -p <preset.json> --width <n> --height <n>
      Render a standalone grain plate for external compositing.

  graingen demo -o <out.png> [--width <n>] [--height <n>]
      Generate a test chart (tonal ramps + patches) to evaluate grain.

Presets are JSON grain stacks; see presets/ for examples. Phase 1 models:
filmGrain, stochastic, spectral.
)";

// Whole-token unsigned megabyte count; rejects empty, signs and junk.
uint64_t parseMegabytes(const std::string& s, const char* name) {
    if (s.empty() || s.find_first_not_of("0123456789") != std::string::npos)
        throw std::runtime_error(std::string(name) + " needs a whole number of megabytes");
    const uint64_t v = std::stoull(s);
    if (v > (uint64_t(1) << 40))
        throw std::runtime_error(std::string(name) + " is too large");
    return v;
}

struct Args {
    std::string cmd;
    std::string input, output, preset, grainPlate;
    int bitDepth = 0; // 0 = match input
    float dpi = 0.0f;
    std::string compression = "zip";
    float opacityScale = 1.0f;
    int tile = 512;
    int threads = 0;
    uint64_t memoryBudgetMb = 0;  // 0 = pipeline default
    uint64_t scratchBudgetMb = 0; // 0 = unlimited
    std::string rawHighlight;
    bool gray = false;
    float grayGamma = 2.2f;
    int64_t width = 0, height = 0; // 0 = command default
};

Args parseArgs(int argc, char** argv) {
    Args a;
    if (argc < 2) throw std::runtime_error("no command given");
    a.cmd = argv[1];
    for (int i = 2; i < argc; ++i) {
        std::string k = argv[i];
        auto need = [&](const char* name) -> std::string {
            if (i + 1 >= argc)
                throw std::runtime_error(std::string("missing value for ") + name);
            return argv[++i];
        };
        if (k == "-i" || k == "--input") a.input = need(k.c_str());
        else if (k == "-o" || k == "--output") a.output = need(k.c_str());
        else if (k == "-p" || k == "--preset") a.preset = need(k.c_str());
        else if (k == "--bit-depth") a.bitDepth = parseStrictInt(need(k.c_str()), "--bit-depth");
        else if (k == "--dpi") a.dpi = parseStrictFloat(need(k.c_str()), "--dpi");
        else if (k == "--compression") a.compression = need(k.c_str());
        else if (k == "--opacity-scale")
            a.opacityScale = parseStrictFloat(need(k.c_str()), "--opacity-scale");
        else if (k == "--grain-plate") a.grainPlate = need(k.c_str());
        else if (k == "--tile") a.tile = parseStrictInt(need(k.c_str()), "--tile");
        else if (k == "--threads") a.threads = parseStrictInt(need(k.c_str()), "--threads");
        else if (k == "--memory-budget")
            a.memoryBudgetMb = parseMegabytes(need(k.c_str()), "--memory-budget");
        else if (k == "--scratch-budget") {
            a.scratchBudgetMb = parseMegabytes(need(k.c_str()), "--scratch-budget");
            // Refusing a flag someone asked for is worse than admitting it
            // does nothing. The RasterStore backends take a scratch limit
            // per store and nothing on this path can reach it yet.
            std::fprintf(stderr,
                         "note: --scratch-budget is accepted but not yet "
                         "enforced; scratch files use the pipeline default\n");
        }
        else if (k == "--raw-highlight") a.rawHighlight = need(k.c_str());
        else if (k == "--gray" || k == "--grayscale") a.gray = true;
        else if (k == "--gray-gamma")
            a.grayGamma = parseStrictFloat(need(k.c_str()), "--gray-gamma");
        else if (k == "--width") a.width = parseStrictInt64(need(k.c_str()), "--width");
        else if (k == "--height") a.height = parseStrictInt64(need(k.c_str()), "--height");
        else throw std::runtime_error("unknown option: " + k);
    }
    // 0 is each option's documented "use the default/match input" sentinel;
    // a negative value is never meaningful and must be rejected here rather
    // than silently falling through to a `> 0 ? explicit : default` check
    // downstream, which would otherwise absorb it into the default.
    if (a.width < 0) throw std::invalid_argument("--width must not be negative");
    if (a.height < 0) throw std::invalid_argument("--height must not be negative");
    return a;
}

// The context-memory cap applyGrain honours; 0 keeps the pipeline default.
uint64_t maxContextBytes(const Args& a) {
    return a.memoryBudgetMb ? a.memoryBudgetMb << 20 : kDefaultMaxContextBytes;
}

PipelineOptions pipelineOptions(const Args& a) {
    PipelineOptions opt;
    opt.tileSize = a.tile;
    opt.threads = a.threads;
    opt.progress = [](int64_t done, int64_t total) {
        std::fprintf(stderr, "\r  %lld / %lld rows (%.0f%%)",
                     static_cast<long long>(done), static_cast<long long>(total),
                     100.0 * static_cast<double>(done) / static_cast<double>(total));
        if (done >= total) std::fprintf(stderr, "\n");
    };
    return opt;
}

GrainStack loadStack(const Args& a) {
    if (a.preset.empty()) throw std::runtime_error("a preset is required (-p)");
    GrainStack stack = loadStackFromFile(a.preset);
    for (auto& layer : stack.layers) layer.opacity *= a.opacityScale;
    return stack;
}

int cmdApply(const Args& a) {
    if (a.input.empty() || a.output.empty())
        throw std::runtime_error("apply needs -i and -o");
    GrainStack stack = loadStack(a);

    ReaderOptions readerOptions;
    if (!a.rawHighlight.empty()) {
        if (a.rawHighlight == "clip") readerOptions.raw.highlightMode = 0;
        else if (a.rawHighlight == "blend") readerOptions.raw.highlightMode = 2;
        else if (a.rawHighlight == "rebuild") readerOptions.raw.highlightMode = 3;
        else
            throw std::invalid_argument(
                "--raw-highlight must be clip, blend, or rebuild");
    }
    auto reader = openReader(a.input, readerOptions);
    const ImageInfo& info = reader->info();
    std::fprintf(stderr,
                 "input: %lld x %lld, %d channel(s), %d-bit%s | stack \"%s\" "
                 "(%zu layer%s)\n",
                 static_cast<long long>(info.width),
                 static_cast<long long>(info.height), info.channels,
                 info.bitDepth, info.icc.empty() ? "" : ", ICC",
                 stack.name.c_str(), stack.layers.size(),
                 stack.layers.size() == 1 ? "" : "s");
    if (info.width * info.height > 50LL * 1000 * 1000)
        std::fprintf(stderr, "note: >50MP image on CPU; this may take a while\n");

    // Refuse a plan whose declared context cannot fit BEFORE the output file
    // is created or truncated.
    preflightApplyGrain(stack, info, pipelineOptions(a), maxContextBytes(a));

    WriterOptions wopt;
    wopt.bitDepth = a.bitDepth ? a.bitDepth : info.bitDepth;
    wopt.dpi = a.dpi;
    wopt.icc = info.icc; // pass the source profile through
    wopt.compression = a.compression;
    wopt.grayscale = a.gray;
    wopt.grayGamma = a.grayGamma;

    auto writer = openWriter(a.output, info.width, info.height, info.channels, wopt);
    ColorManager cm(info.icc, info.channels);

    auto t0 = std::chrono::steady_clock::now();
    applyGrain(*reader, *writer, stack, cm, pipelineOptions(a),
               maxContextBytes(a));
    writer->finish();
    auto dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0);
    std::fprintf(stderr, "wrote %s (%d-bit) in %.1fs\n", a.output.c_str(),
                 wopt.bitDepth, dt.count());

    if (!a.grainPlate.empty()) {
        WriterOptions popt;
        popt.bitDepth = 16;
        popt.compression = a.compression;
        auto pw = openWriter(a.grainPlate, info.width, info.height, 3, popt);
        renderGrainPlate(info.width, info.height, *pw, stack, pipelineOptions(a));
        pw->finish();
        std::fprintf(stderr, "wrote grain plate %s\n", a.grainPlate.c_str());
    }
    return 0;
}

int cmdPlate(const Args& a) {
    if (a.output.empty()) throw std::runtime_error("plate needs -o");
    int64_t w = a.width > 0 ? a.width : 1024;
    int64_t h = a.height > 0 ? a.height : 1024;
    GrainStack stack = loadStack(a);
    WriterOptions wopt;
    wopt.bitDepth = a.bitDepth ? a.bitDepth : 16;
    wopt.dpi = a.dpi;
    wopt.compression = a.compression;
    auto writer = openWriter(a.output, w, h, 3, wopt);
    renderGrainPlate(w, h, *writer, stack, pipelineOptions(a));
    writer->finish();
    std::fprintf(stderr, "wrote %s\n", a.output.c_str());
    return 0;
}

int cmdDemo(const Args& a) {
    if (a.output.empty()) throw std::runtime_error("demo needs -o");
    // Default: ~101MP with single-pixel resolution targets.
    int64_t w = a.width > 0 ? a.width : 12000;
    int64_t h = a.height > 0 ? a.height : 8400;
    writeTestChart(a.output, w, h);
    std::fprintf(stderr, "wrote test chart %s\n", a.output.c_str());
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    try {
        Args a = parseArgs(argc, argv);
        if (a.cmd == "apply") return cmdApply(a);
        if (a.cmd == "plate") return cmdPlate(a);
        if (a.cmd == "demo") return cmdDemo(a);
        if (a.cmd == "help" || a.cmd == "--help" || a.cmd == "-h") {
            std::fputs(kUsage, stdout);
            return 0;
        }
        throw std::runtime_error("unknown command: " + a.cmd);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n\n%s", e.what(), kUsage);
        return 1;
    }
}
