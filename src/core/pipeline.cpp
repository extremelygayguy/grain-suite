#include "core/pipeline.h"

#include <algorithm>
#include <atomic>
#include <numeric>
#include <span>
#include <thread>
#include <vector>

#include <memory>
#include <stdexcept>
#include <string>

#include <cassert>

#include "core/render_budget.h"
#include "grain/voronoi_global.h"
#include "core/working_pixels.h"

namespace grain {

namespace {

// Encoded-domain luma (Rec.709 weights on display-gamma values), the
// standard domain for perceptually uniform grain response.
inline float encodedLuma(const float* px, int channels) {
    if (channels < 3) return px[0];
    return 0.2126f * px[0] + 0.7152f * px[1] + 0.0722f * px[2];
}

// Photoshop-style Blend If ramp: 0 below blackLo, linear feather to 1 at
// blackHi, 1 through whiteLo, linear feather to 0 at whiteHi.
inline float blendIfRamp(const float* r4, float v) {
    if (v < r4[0]) return 0.0f;
    if (v < r4[1]) return (v - r4[0]) / std::max(r4[1] - r4[0], 1e-6f);
    if (v <= r4[2]) return 1.0f;
    if (v < r4[3]) return (r4[3] - v) / std::max(r4[3] - r4[2], 1e-6f);
    return 0.0f;
}

// Per-layer image-context selection for render-plan execution. Slot 0 is
// the immutable post-base source, slot 1 the stage's input composite (the
// same plane as slot 0 for the first stage). Planes are padded by `margin`
// on every side, row stride width + 2*margin; a null plane means no layer
// in the stage taps that slot.
struct StageBandContext {
    std::vector<int> slotOfLayer; // parallel to the stage stack's layers
    const float* paddedLuma[2] = {nullptr, nullptr};
    const float* paddedColor[2] = {nullptr, nullptr};
    // Parallel to slotOfLayer: solved global state for models that rasterise
    // from one (Voronoi); null for every other layer.
    std::vector<const GlobalSolution*> globalOfLayer;
};

// Applies the grain stack to one band of encoded working-space pixels.
// Tiles across x are rendered in parallel; grain models are pure functions
// of global coordinates so tile boundaries are seamless.
//
// paddedLuma (optional): encoded *input image* luma for the band grown by
// `margin` on every side (edge-clamped), row stride width + 2*margin, row 0
// corresponding to y0 - margin. Layers whose model requests a luma margin
// read from it; all other layers read the running composite's luma.
void processBand(float* band, int64_t width, int bandH, int channels,
                 int64_t bandX0, int64_t y0, int64_t imgW, int64_t imgH,
                 const GrainStack& stack, int tileSize, int threads,
                 const float* paddedLuma = nullptr, int margin = 0,
                 const float* paddedColor = nullptr, bool draft = false,
                 float renderScale = 1.0f,
                 const StageBandContext* stageCtx = nullptr) {
    int tilesX = static_cast<int>((width + tileSize - 1) / tileSize);
    std::atomic<int> nextTile{0};
    int colorCh = std::min(channels, 3);
    int paddedStride = static_cast<int>(width) + 2 * margin;

    auto worker = [&] {
        std::vector<float> grainBuf(static_cast<size_t>(tileSize) * tileSize * 3);
        std::vector<float> lumaBuf(static_cast<size_t>(tileSize) * tileSize);
        for (int t = nextTile.fetch_add(1); t < tilesX; t = nextTile.fetch_add(1)) {
            int64_t x0 = static_cast<int64_t>(t) * tileSize;
            int tw = static_cast<int>(std::min<int64_t>(tileSize, width - x0));

            for (size_t layerIdx = 0; layerIdx < stack.layers.size(); ++layerIdx) {
                const GrainLayer& layer = stack.layers[layerIdx];
                if (!layer.enabled || layer.opacity <= 0.0f) continue;
                if (layer.adjustment) {
                    // Adjustment layer: per-pixel transform of the running
                    // composite (color images only), opacity-mixed.
                    if (channels < 3) continue;
                    const bool gated = layer.blendIfActive();
                    for (int yy = 0; yy < bandH; ++yy) {
                        float* row = band +
                                     (static_cast<int64_t>(yy) * width + x0) * channels;
                        for (int xx = 0; xx < tw; ++xx) {
                            float* px = row + static_cast<int64_t>(xx) * channels;
                            float adj[3] = {px[0], px[1], px[2]};
                            layer.adjustment->apply(adj);
                            float wAll = layer.opacity;
                            if (gated) {
                                wAll *= blendIfRamp(layer.blendIfUnder,
                                                    encodedLuma(px, channels)) *
                                        blendIfRamp(layer.blendIfThis,
                                                    encodedLuma(adj, 3));
                            }
                            for (int c = 0; c < 3; ++c)
                                px[c] = std::clamp(
                                    px[c] + (adj[c] - px[c]) * wAll,
                                    0.0f, 1.0f);
                        }
                    }
                    continue;
                }
                if (!layer.model) continue;
                RenderRegion region{bandX0 + x0, y0, tw, bandH, imgW, imgH};
                region.draft = draft;
                region.renderScale = renderScale;
                const float* lumaPtr;
                if (stageCtx) {
                    // Render-plan execution: the planner named this layer's
                    // context (original or stage input); the running
                    // composite is never used as a model's image context.
                    const int slot = stageCtx->slotOfLayer[layerIdx];
                    const float* plane = stageCtx->paddedLuma[slot];
                    const GlobalSolution* solved = stageCtx->globalOfLayer[layerIdx];
                    assert(margin >= (solved ? layer.model->rasterMarginFor(imgW)
                                             : layer.model->lumaMarginFor(imgW)) &&
                           "supplied context margin below the model's declared support");
                    if (solved) {
                        // Rasterise this tile from the globally solved state;
                        // no per-tile solve, nothing depends on the tile origin.
                        region.lumaMargin = margin;
                        region.lumaStride = paddedStride;
                        lumaPtr = plane + x0; // unused by renderFromSolution
                        const float* color = stageCtx->paddedColor[slot];
                        if (color) region.colorCtx = color + x0 * 3;
                        layer.model->renderFromSolution(region, *solved, grainBuf.data());
                    } else if (margin > 0 && layer.model->lumaMarginFor(imgW) > 0) {
                        region.lumaMargin = margin;
                        region.lumaStride = paddedStride;
                        lumaPtr = plane + x0;
                        const float* color = stageCtx->paddedColor[slot];
                        if (color && layer.model->wantsColorContext())
                            region.colorCtx = color + x0 * 3;
                    } else {
                        region.lumaMargin = 0;
                        region.lumaStride = tw;
                        for (int yy = 0; yy < bandH; ++yy) {
                            const float* src =
                                plane + static_cast<size_t>(yy + margin) * paddedStride +
                                margin + x0;
                            std::copy_n(src, tw,
                                        lumaBuf.data() + static_cast<size_t>(yy) * tw);
                        }
                        lumaPtr = lumaBuf.data();
                    }
                } else if (margin > 0 && paddedLuma &&
                    layer.model->lumaMarginFor(imgW) > 0) {
                    // Neighborhood layer: padded input-image luma. Column 0
                    // of the plane is global column bandX0 - margin, so the
                    // tile's padded origin (x0 - margin) is plane column x0.
                    region.lumaMargin = margin;
                    region.lumaStride = paddedStride;
                    lumaPtr = paddedLuma + x0;
                    if (paddedColor && layer.model->wantsColorContext())
                        region.colorCtx = paddedColor + x0 * 3;
                } else {
                    // Tone modulation sees the running composite, so stacked
                    // layers respond to the grain beneath them.
                    region.lumaMargin = 0;
                    region.lumaStride = tw;
                    for (int yy = 0; yy < bandH; ++yy) {
                        const float* row =
                            band + (static_cast<int64_t>(yy) * width + x0) * channels;
                        for (int xx = 0; xx < tw; ++xx)
                            lumaBuf[static_cast<size_t>(yy) * tw + xx] =
                                encodedLuma(row + static_cast<int64_t>(xx) * channels,
                                            channels);
                    }
                    lumaPtr = lumaBuf.data();
                }
                if (!(stageCtx && stageCtx->globalOfLayer[layerIdx]))
                    layer.model->render(region, lumaPtr, grainBuf.data());

                // Per-layer grain response: tone weight ramps between the
                // shadows and highlights settings; channel gains rebalance
                // R/G/B grain.
                const bool toneWeighted = layer.shadowGrain != 1.0f ||
                                          layer.highlightGrain != 1.0f;
                const bool channelWeighted = layer.channelGain[0] != 1.0f ||
                                             layer.channelGain[1] != 1.0f ||
                                             layer.channelGain[2] != 1.0f;
                const bool gated = layer.blendIfActive();
                for (int yy = 0; yy < bandH; ++yy) {
                    float* row = band + (static_cast<int64_t>(yy) * width + x0) * channels;
                    const float* g = grainBuf.data() + static_cast<size_t>(yy) * tw * 3;
                    for (int xx = 0; xx < tw; ++xx) {
                        float* px = row + static_cast<int64_t>(xx) * channels;
                        const float* gp = g + static_cast<size_t>(xx) * 3;
                        float w = 1.0f;
                        if (toneWeighted) {
                            float l = encodedLuma(px, channels);
                            w = layer.shadowGrain +
                                (layer.highlightGrain - layer.shadowGrain) * l;
                        }
                        if (!gated) {
                            for (int c = 0; c < colorCh; ++c) {
                                float gc = channels >= 3
                                               ? gp[c]
                                               : (gp[0] + gp[1] + gp[2]) * (1.0f / 3.0f);
                                if (toneWeighted) gc *= w;
                                if (channelWeighted && channels >= 3)
                                    gc *= layer.channelGain[c];
                                float blended = blend(layer.blendMode, px[c], gc);
                                px[c] = std::clamp(
                                    px[c] + (blended - px[c]) * layer.opacity, 0.0f, 1.0f);
                            }
                        } else {
                            float target[3];
                            for (int c = 0; c < colorCh; ++c) {
                                float gc = channels >= 3
                                               ? gp[c]
                                               : (gp[0] + gp[1] + gp[2]) * (1.0f / 3.0f);
                                if (toneWeighted) gc *= w;
                                if (channelWeighted && channels >= 3)
                                    gc *= layer.channelGain[c];
                                target[c] = std::clamp(
                                    blend(layer.blendMode, px[c], gc), 0.0f,
                                    1.0f);
                            }
                            for (int c = colorCh; c < 3; ++c)
                                target[c] = target[0];
                            float wAll =
                                layer.opacity *
                                blendIfRamp(layer.blendIfUnder,
                                            encodedLuma(px, channels)) *
                                blendIfRamp(layer.blendIfThis,
                                            encodedLuma(target, 3));
                            for (int c = 0; c < colorCh; ++c)
                                px[c] = std::clamp(
                                    px[c] + (target[c] - px[c]) * wAll, 0.0f,
                                    1.0f);
                        }
                    }
                }
            }
        }
    };

    int n = threads > 0 ? threads
                        : std::max(1u, std::thread::hardware_concurrency());
    n = std::min<int>(n, tilesX);
    if (n <= 1) {
        worker();
        return;
    }
    std::vector<std::thread> pool;
    pool.reserve(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) pool.emplace_back(worker);
    for (auto& th : pool) th.join();
}

} // namespace

int stackLumaMargin(const GrainStack& stack, int64_t imageWidth) {
    int m = 0;
    for (const GrainLayer& layer : stack.layers)
        if (layer.enabled && layer.model && layer.opacity > 0.0f)
            m = std::max(m, layer.model->lumaMarginFor(imageWidth));
    return m;
}

bool stackWantsColor(const GrainStack& stack) {
    for (const GrainLayer& layer : stack.layers)
        if (layer.enabled && layer.model && layer.opacity > 0.0f &&
            layer.model->wantsColorContext())
            return true;
    return false;
}

std::vector<GrainStack> splitIntoPasses(const GrainStack& stack) {
    std::vector<GrainStack> passes;
    GrainStack current;
    current.name = stack.name;
    current.pointOps = stack.pointOps;
    for (const GrainLayer& layer : stack.layers) {
        if (layer.fromComposite && layer.enabled && !current.layers.empty()) {
            passes.push_back(std::move(current));
            current = GrainStack{};       // later passes: no point ops
            current.name = stack.name;
        }
        current.layers.push_back(layer);
    }
    passes.push_back(std::move(current));
    return passes;
}

int stackTotalGrow(const GrainStack& stack, int64_t imageWidth) {
    int total = 0;
    for (const GrainStack& pass : splitIntoPasses(stack))
        total += stackLumaMargin(pass, imageWidth);
    return total;
}

void renderStackOnCrop(float* pixels, const RenderRegion& coreRegion,
                       int channels, const GrainStack& stack, int tileSize,
                       int threads) {
    std::vector<GrainStack> passes = splitIntoPasses(stack);
    std::vector<int> margins;
    margins.reserve(passes.size());
    for (const GrainStack& pass : passes)
        margins.push_back(stackLumaMargin(pass, coreRegion.imageWidth));

    const int totalGrow = std::accumulate(margins.begin(), margins.end(), 0);
    const int bufW = coreRegion.width + 2 * totalGrow;

    // Suffix margins: pass i renders the core grown by the margins of every
    // LATER pass, so each subsequent pass finds real context around its own
    // extent.
    std::vector<int> suffix(passes.size(), 0);
    for (int i = static_cast<int>(passes.size()) - 2; i >= 0; --i)
        suffix[static_cast<size_t>(i)] =
            suffix[static_cast<size_t>(i) + 1] + margins[static_cast<size_t>(i) + 1];

    std::vector<float> tmp, lumaPlane, colorPlane;
    const int64_t bufX0 = coreRegion.x0 - totalGrow;
    const int64_t bufY0 = coreRegion.y0 - totalGrow;
    for (size_t i = 0; i < passes.size(); ++i) {
        int grow = suffix[i];
        // Pass extent, clipped to the real image: the streaming pipeline
        // never renders virtual out-of-image rows, and later passes'
        // context planes must clamp INTO the image (not into rendered
        // copies of clamped originals) to match it bit-for-bit.
        int64_t ex0 = std::max<int64_t>(coreRegion.x0 - grow, 0);
        int64_t ey0 = std::max<int64_t>(coreRegion.y0 - grow, 0);
        int64_t ex1 = std::min<int64_t>(coreRegion.x0 + coreRegion.width + grow,
                                        coreRegion.imageWidth);
        int64_t ey1 = std::min<int64_t>(
            coreRegion.y0 + coreRegion.height + grow, coreRegion.imageHeight);
        RenderRegion ext = coreRegion;
        ext.x0 = ex0;
        ext.y0 = ey0;
        ext.width = static_cast<int>(ex1 - ex0);
        ext.height = static_cast<int>(ey1 - ey0);
        int m = margins[i];

        const float* lumaPtr = nullptr;
        const float* colorPtr = nullptr;
        if (m > 0) {
            int pw = ext.width + 2 * m, ph = ext.height + 2 * m;
            lumaPlane.resize(static_cast<size_t>(pw) * ph);
            bool wantColor = stackWantsColor(passes[i]);
            if (wantColor) colorPlane.resize(lumaPlane.size() * 3);
            for (int y = 0; y < ph; ++y) {
                int64_t gy = std::clamp<int64_t>(ext.y0 - m + y, 0,
                                                 coreRegion.imageHeight - 1);
                for (int x = 0; x < pw; ++x) {
                    int64_t gx = std::clamp<int64_t>(ext.x0 - m + x, 0,
                                                     coreRegion.imageWidth - 1);
                    const float* px =
                        pixels + ((static_cast<size_t>(gy - bufY0)) * bufW +
                                  static_cast<size_t>(gx - bufX0)) * channels;
                    lumaPlane[static_cast<size_t>(y) * pw + x] =
                        encodedLuma(px, channels);
                    if (wantColor) {
                        float* o = colorPlane.data() +
                                   (static_cast<size_t>(y) * pw + x) * 3;
                        o[0] = px[0];
                        o[1] = channels >= 3 ? px[1] : px[0];
                        o[2] = channels >= 3 ? px[2] : px[0];
                    }
                }
            }
            lumaPtr = lumaPlane.data();
            if (wantColor) colorPtr = colorPlane.data();
        }

        // Contiguous copy of the (clipped) extent, render, copy back.
        tmp.resize(static_cast<size_t>(ext.width) * ext.height * channels);
        for (int y = 0; y < ext.height; ++y)
            std::copy_n(pixels + ((static_cast<size_t>(ext.y0 - bufY0 + y)) * bufW +
                                  static_cast<size_t>(ext.x0 - bufX0)) * channels,
                        static_cast<size_t>(ext.width) * channels,
                        tmp.data() + static_cast<size_t>(y) * ext.width * channels);
        applyGrainToRegion(tmp.data(), ext, channels, passes[i], tileSize,
                           threads, lumaPtr, m, colorPtr);
        // Non-final passes: quantize to 16-bit with the exact same
        // arithmetic as the streaming pipeline's intermediate stores.
        if (i + 1 < passes.size()) legacyWorkingCheckpoint(std::span<float>(tmp));
        for (int y = 0; y < ext.height; ++y)
            std::copy_n(tmp.data() + static_cast<size_t>(y) * ext.width * channels,
                        static_cast<size_t>(ext.width) * channels,
                        pixels + ((static_cast<size_t>(ext.y0 - bufY0 + y)) * bufW +
                                  static_cast<size_t>(ext.x0 - bufX0)) * channels);
    }
}

namespace {

constexpr uint64_t kScratchCacheBytes = kScratchStoreCacheBytes;
constexpr int kMinTile = 64, kMaxTile = 1024;

int resolveThreads(int requested) {
    return requested > 0 ? requested
                         : static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));
}

// What one stage of a plan needs, derived only from the plan, the stack and
// the image width: the same numbers drive preflight and execution.
struct StageAnalysis {
    int margin = 0;
    bool useSlot[2] = {false, false};
    bool colorSlot[2] = {false, false};
    std::vector<const GrainModel*> models;
    std::vector<const GrainModel*> globalModels; // rasterise from a global solve
    std::string widestType;
};

StageAnalysis analyseStage(const RenderStage& stage, const GrainStack& stack,
                           int64_t width, bool inputIsSource) {
    StageAnalysis a;
    for (const PlannedLayer& pl : stage.layers) {
        if (pl.layerIndex < 0 || static_cast<size_t>(pl.layerIndex) >= stack.layers.size())
            throw std::invalid_argument("render plan references a missing layer");
        const GrainLayer& layer = stack.layers[static_cast<size_t>(pl.layerIndex)];
        if (!layer.model) continue;
        a.models.push_back(layer.model.get());
        const bool global = layer.model->hasGlobalSolve();
        if (global) a.globalModels.push_back(layer.model.get());
        // A global-solve model only needs colour context around each tile;
        // the solve itself reads the whole image through LumaSource.
        const int m = global ? layer.model->rasterMarginFor(width)
                             : layer.model->lumaMarginFor(width);
        if (m < 0)
            throw std::invalid_argument("layer '" + layer.type +
                                        "' declares a negative context margin (" +
                                        std::to_string(m) + ")");
        if (m > a.margin) {
            a.margin = m;
            a.widestType = layer.type;
        }
        const int slot = (pl.modelContextId == kPostBaseSourceId || inputIsSource) ? 0 : 1;
        a.useSlot[slot] = true;
        if (m > 0 && layer.model->wantsColorContext()) a.colorSlot[slot] = true;
    }
    return a;
}

std::unique_ptr<RasterStore> makeScratchStore(int64_t w, int64_t h, int ch) {
    const uint64_t rowBytes = static_cast<uint64_t>(w) * ch * sizeof(float);
    const uint64_t rows = (16ull << 20) / std::max<uint64_t>(rowBytes, 1);
    const int pageRows = static_cast<int>(std::clamp<uint64_t>(rows, 1, 256));
    return std::make_unique<RasterStore>(w, h, ch, SampleFormat::Float32,
                                         std::make_unique<TempFileBackend>(),
                                         pageRows, kScratchCacheBytes);
}

// Padded (edge-clamped) encoded luma, and optionally RGB, of `store` for
// rows [y0, y0+bh) grown by m on every side; row stride width + 2m.
void buildContextPlanes(const RasterStore& store, int64_t y0, int bh, int m,
                        bool wantColor, std::vector<float>& luma,
                        std::vector<float>& color) {
    const int64_t W = store.width();
    const int ch = store.channels();
    const int pw = static_cast<int>(W) + 2 * m, ph = bh + 2 * m;
    luma.resize(static_cast<size_t>(pw) * ph);
    if (wantColor) color.resize(luma.size() * 3);
    std::vector<float> row(static_cast<size_t>(pw) * ch);
    for (int r = 0; r < ph; ++r) {
        store.readRect(Rect64{-m, y0 - m + r, pw, 1}, EdgePolicy::Clamp, row.data());
        for (int x = 0; x < pw; ++x) {
            const float* px = row.data() + static_cast<size_t>(x) * ch;
            const size_t i = static_cast<size_t>(r) * pw + x;
            luma[i] = encodedLuma(px, ch);
            if (wantColor) {
                float* o = color.data() + i * 3;
                o[0] = px[0];
                o[1] = ch >= 3 ? px[1] : px[0];
                o[2] = ch >= 3 ? px[2] : px[0];
            }
        }
    }
}

} // namespace

void materializePostBaseSource(ImageReader& reader, const GrainStack& stack,
                               const ColorManager& cm, RasterStore& out,
                               int rowsPerBand) {
    const ImageInfo& info = reader.info();
    if (out.width() != info.width || out.height() != info.height ||
        out.channels() != info.channels || out.format() != SampleFormat::Float32)
        throw std::invalid_argument(
            "materializePostBaseSource: store shape does not match the reader");
    const int ch = info.channels;
    std::vector<float> buf(static_cast<size_t>(info.width) * rowsPerBand * ch);
    for (int64_t y0 = 0; y0 < info.height; y0 += rowsPerBand) {
        const int bh = static_cast<int>(std::min<int64_t>(rowsPerBand, info.height - y0));
        reader.readRows(bh, buf.data());
        toWorkingEncoded(cm, buf.data(), static_cast<int>(info.width * bh), ch);
        stack.pointOps.apply(buf.data(), static_cast<int>(info.width * bh), ch);
        out.writeRows(bh, buf.data());
    }
}

namespace {

struct StageConfig {
    int tile = kMinTile;
    int threads = 1;
    uint64_t bytes = 0;
};

// Picks the largest tile/worker count that fits the memory budget. Tile and
// worker count never change the output (models are pure functions of global
// coordinates and context comes from global stores), so shrinking them is
// the only thing allowed to give way; iterations, radii and image size are
// never reduced. Throws with the requested bytes when even one minimum tile
// with its full context cannot fit.
StageConfig chooseStageConfig(const StageAnalysis& a, int64_t width, int ch,
                              const PipelineOptions& opt, int scratchStores,
                              size_t stageIndex, uint64_t extraFixedBytes) {
    StageConfig c;
    c.tile = std::min(std::max(2 * a.margin, std::max(kMinTile, opt.tileSize)), kMaxTile);
    c.threads = resolveThreads(opt.threads);
    for (;;) {
        StageBudgetShape shape;
        shape.width = width;
        shape.channels = ch;
        shape.margin = a.margin;
        shape.tile = c.tile;
        const int64_t tilesX = (width + c.tile - 1) / c.tile;
        shape.workers = static_cast<int>(std::min<int64_t>(c.threads, tilesX));
        shape.lumaSlots = (a.useSlot[0] ? 1 : 0) + (a.useSlot[1] ? 1 : 0);
        shape.colorSlots = (a.colorSlot[0] ? 1 : 0) + (a.colorSlot[1] ? 1 : 0);
        shape.scratchStores = scratchStores;
        shape.extraFixedBytes = extraFixedBytes;
        for (const GrainModel* m : a.models)
            shape.modelWorkspacePerWorker = std::max(
                shape.modelWorkspacePerWorker, m->workspaceBytes(c.tile, c.tile));
        c.bytes = estimateStageWorkingBytes(shape);
        if (c.bytes <= opt.memoryBudgetBytes) return c;
        if (c.threads > 1) {
            c.threads = std::max(1, c.threads / 2);
        } else if (c.tile > kMinTile) {
            c.tile = std::max(kMinTile, c.tile / 2);
        } else {
            throw std::runtime_error(
                "render stage " + std::to_string(stageIndex) + " needs at least " +
                std::to_string(c.bytes) + " bytes of working memory (" +
                std::to_string(a.margin) + " px of image context" +
                (a.widestType.empty() ? "" : " for layer '" + a.widestType + "'") +
                ", minimum tile " + std::to_string(kMinTile) + ", 1 worker), over the " +
                std::to_string(opt.memoryBudgetBytes) + " byte memory budget");
        }
    }
}

} // namespace

RenderPreflight preflightRenderPlan(const RenderPlan& plan, const GrainStack& stack,
                                    int64_t width, int64_t height, int channels,
                                    const PipelineOptions& opt) {
    RenderPreflight pf;
    uint64_t maxGlobalScratch = 0;
    const size_t S = plan.stages.size();
    for (size_t si = 0; si < S; ++si) {
        const RenderStage& stage = plan.stages[si];
        const StageAnalysis a =
            analyseStage(stage, stack, width, stage.runningCompositeId == kPostBaseSourceId);
        const int scratchStores = 1 + (si > 0 ? 1 : 0) + (si + 1 < S ? 1 : 0);
        // Global solves (Voronoi) hold bounded resident state and scratch
        // disk while their stage runs; the requested iteration count is
        // never reduced to fit -- an over-budget solve is refused here.
        uint64_t globalResident = 0, globalScratch = 0;
        for (const GrainModel* gm : a.globalModels) {
            const GlobalSolveEstimate e =
                gm->estimateGlobalSolve(width, height, opt.globalSolve);
            globalResident = budgetAdd(globalResident, e.residentBytes);
            globalScratch = budgetAdd(globalScratch, e.scratchBytes);
        }
        maxGlobalScratch = std::max(maxGlobalScratch, globalScratch);
        const StageConfig c =
            chooseStageConfig(a, width, channels, opt, scratchStores, si, globalResident);
        pf.stages.push_back({c.tile, c.threads, a.margin, c.bytes});
        pf.peakWorkingBytes = std::max(pf.peakWorkingBytes, c.bytes);
    }
    const uint64_t one = scratchStoreBytes(width, height, channels);
    pf.scratchBytes = budgetAdd(
        budgetMul(one, 1 + std::min<uint64_t>(2, S > 0 ? S - 1 : 0)), maxGlobalScratch);
    if (opt.scratchBudgetBytes != 0 && pf.scratchBytes > opt.scratchBudgetBytes)
        throw std::runtime_error("render needs " + std::to_string(pf.scratchBytes) +
                                 " bytes of scratch disk, over the " +
                                 std::to_string(opt.scratchBudgetBytes) + " byte budget");
    return pf;
}

void executeRenderPlan(const RenderPlan& plan, const GrainStack& stack,
                       const RasterStore& source, ImageWriter& destination,
                       const ColorManager& outputCm, const PipelineOptions& opt) {
    const int64_t W = source.width(), H = source.height();
    const int ch = source.channels();
    // Refuse before any scratch store is created or any destination row written.
    const RenderPreflight pf = preflightRenderPlan(plan, stack, W, H, ch, opt);

    if (plan.stages.empty()) {
        const int rows = 256;
        std::vector<float> band(static_cast<size_t>(W) * rows * ch);
        for (int64_t y0 = 0; y0 < H; y0 += rows) {
            const int bh = static_cast<int>(std::min<int64_t>(rows, H - y0));
            source.readRect(Rect64{0, y0, W, bh}, EdgePolicy::Clamp, band.data());
            fromWorkingEncoded(outputCm, band.data(), static_cast<int>(W * bh), ch);
            destination.writeRows(bh, band.data());
            if (opt.progress) opt.progress(std::min(y0 + rows, H), H);
        }
        return;
    }

    std::unique_ptr<RasterStore> previous; // output of the previous stage
    for (size_t si = 0; si < plan.stages.size(); ++si) {
        const RenderStage& stage = plan.stages[si];
        const bool last = si + 1 == plan.stages.size();
        const RasterStore& input = previous ? *previous : source;
        const bool inputIsSource = stage.runningCompositeId == kPostBaseSourceId;

        const StageAnalysis a = analyseStage(stage, stack, W, inputIsSource);
        GrainStack stageStack;
        StageBandContext ctx;
        for (const PlannedLayer& pl : stage.layers) {
            stageStack.layers.push_back(stack.layers[static_cast<size_t>(pl.layerIndex)]);
            ctx.slotOfLayer.push_back(
                (pl.modelContextId == kPostBaseSourceId || inputIsSource) ? 0 : 1);
        }
        const int margin = pf.stages[si].margin;
        const int tile = pf.stages[si].tile;
        const int threads = pf.stages[si].threads;

        // Solve every global-solve layer once, over its whole context image
        // (original or stage input), before any tile is rendered. The solved
        // state stays alive for the stage; tiles only rasterise from it.
        std::vector<std::shared_ptr<const GlobalSolution>> solutions;
        ctx.globalOfLayer.assign(stage.layers.size(), nullptr);
        for (size_t li = 0; li < stage.layers.size(); ++li) {
            const GrainLayer& layer = stageStack.layers[li];
            if (!layer.model || !layer.model->hasGlobalSolve()) continue;
            const RasterStore& ctxStore = ctx.slotOfLayer[li] == 0 ? source : input;
            const voronoi::RasterStoreLuma luma(ctxStore);
            GlobalSolveOptions gopt = opt.globalSolve;
            gopt.threads = threads;
            solutions.push_back(layer.model->solveGlobal(luma, W, H, gopt));
            ctx.globalOfLayer[li] = solutions.back().get();
        }

        std::unique_ptr<RasterStore> output;
        if (!last) output = makeScratchStore(W, H, ch);
        const bool checkpoint = !last && plan.stages[si + 1].legacyCheckpointBefore;

        std::vector<float> band(static_cast<size_t>(W) * tile * ch);
        std::vector<float> luma[2], color[2];
        for (int64_t y0 = 0; y0 < H; y0 += tile) {
            const int bh = static_cast<int>(std::min<int64_t>(tile, H - y0));
            input.readRect(Rect64{0, y0, W, bh}, EdgePolicy::Clamp, band.data());
            for (int slot = 0; slot < 2; ++slot) {
                ctx.paddedLuma[slot] = ctx.paddedColor[slot] = nullptr;
                if (!a.useSlot[slot]) continue;
                buildContextPlanes(slot == 0 ? source : input, y0, bh, margin,
                                   a.colorSlot[slot], luma[slot], color[slot]);
                ctx.paddedLuma[slot] = luma[slot].data();
                if (a.colorSlot[slot]) ctx.paddedColor[slot] = color[slot].data();
            }
            processBand(band.data(), W, bh, ch, 0, y0, W, H, stageStack, tile,
                        threads, nullptr, margin, nullptr, false, 1.0f, &ctx);
            const size_t vals = static_cast<size_t>(W) * bh * ch;
            if (last) {
                fromWorkingEncoded(outputCm, band.data(), static_cast<int>(W * bh), ch);
                destination.writeRows(bh, band.data());
            } else {
                if (checkpoint) legacyWorkingCheckpoint(std::span<float>(band.data(), vals));
                output->writeRows(bh, band.data());
            }
            if (opt.progress) opt.progress(std::min(y0 + tile, H), H);
        }
        previous = std::move(output);
    }
}

void applyGrain(ImageReader& reader, ImageWriter& writer,
                const GrainStack& stack, const ColorManager& cm,
                const PipelineOptions& opt) {
    const RenderPlan plan = makeRenderPlan(stack);
    const ImageInfo& info = reader.info();
    // Fail before creating scratch storage or touching the destination.
    preflightRenderPlan(plan, stack, info.width, info.height, info.channels, opt);
    std::unique_ptr<RasterStore> source =
        makeScratchStore(info.width, info.height, info.channels);
    materializePostBaseSource(reader, stack, cm, *source);
    executeRenderPlan(plan, stack, *source, writer, cm, opt);
}

void applyGrainToRegion(float* pixels, const RenderRegion& region,
                        int channels, const GrainStack& stack, int tileSize,
                        int threads, const float* paddedLuma, int margin,
                        const float* paddedColor) {
    // processBand's scratch buffers assume bands of at most tileSize rows,
    // so tall regions are processed in horizontal slices (seamless anyway:
    // models are pure functions of global coordinates).
    tileSize = std::max(64, tileSize);
    int paddedStride = region.width + 2 * margin;
    for (int64_t yy = 0; yy < region.height; yy += tileSize) {
        int bh = static_cast<int>(
            std::min<int64_t>(tileSize, region.height - yy));
        // Plane rows yy .. yy+bh+2m relative to its top: offset yy rows.
        int64_t off = yy * static_cast<int64_t>(paddedStride);
        processBand(pixels + yy * region.width * channels, region.width, bh,
                    channels, region.x0, region.y0 + yy, region.imageWidth,
                    region.imageHeight, stack, tileSize, threads,
                    paddedLuma ? paddedLuma + off : nullptr, margin,
                    paddedColor ? paddedColor + off * 3 : nullptr,
                    region.draft, region.renderScale);
    }
}

void renderGrainPlate(int64_t width, int64_t height, ImageWriter& writer,
                      const GrainStack& stack, const PipelineOptions& opt) {
    const int ch = 3;
    // Same adaptive tiling as applyGrain: fewer, larger tiles when the
    // stack's context margins are deep. Output is tile-size invariant.
    const int growAll = stackTotalGrow(stack, width);
    const int tileSize =
        std::clamp(2 * growAll, std::max(64, opt.tileSize), 1024);
    const int m = stackLumaMargin(stack, width);
    std::vector<float> band(static_cast<size_t>(width) * tileSize * ch);
    // The plate's underlying field is constant mid-gray, so the padded
    // luma/color context for neighborhood layers is a constant plane.
    std::vector<float> lumaPlane, colorPlane;
    if (m > 0) {
        lumaPlane.assign(static_cast<size_t>(width + 2 * m) * (tileSize + 2 * m),
                         0.5f);
        if (stackWantsColor(stack))
            colorPlane.assign(lumaPlane.size() * 3, 0.5f);
    }
    for (int64_t y0 = 0; y0 < height; y0 += tileSize) {
        int bh = static_cast<int>(std::min<int64_t>(tileSize, height - y0));
        std::fill(band.begin(),
                  band.begin() + static_cast<size_t>(width) * bh * ch, 0.5f);
        processBand(band.data(), width, bh, ch, 0, y0, width, height, stack,
                    tileSize, opt.threads,
                    m > 0 ? lumaPlane.data() : nullptr, m,
                    colorPlane.empty() ? nullptr : colorPlane.data());
        writer.writeRows(bh, band.data());
        if (opt.progress) opt.progress(std::min(y0 + tileSize, height), height);
    }
}

} // namespace grain
