#include "core/pipeline.h"

#include <algorithm>
#include <atomic>
#include <numeric>
#include <thread>
#include <vector>

#include "core/parallel.h"
#include "core/resource_limits.h"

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
                 float renderScale = 1.0f) {
    int tilesX = static_cast<int>((width + tileSize - 1) / tileSize);
    std::atomic<int> nextTile{0};
    int colorCh = std::min(channels, 3);
    int paddedStride = static_cast<int>(width) + 2 * margin;

    auto worker = [&](std::stop_token st) {
        std::vector<float> grainBuf(static_cast<size_t>(tileSize) * tileSize * 3);
        std::vector<float> lumaBuf(static_cast<size_t>(tileSize) * tileSize);
        for (int t = nextTile.fetch_add(1); t < tilesX; t = nextTile.fetch_add(1)) {
            // A sibling worker already threw: stop taking new tiles rather
            // than doing more work whose result will be discarded anyway.
            // This only skips whole not-yet-started tiles, so it cannot
            // change the summation/order of work within any tile already in
            // progress or already completed.
            if (st.stop_requested()) return;
            int64_t x0 = static_cast<int64_t>(t) * tileSize;
            int tw = static_cast<int>(std::min<int64_t>(tileSize, width - x0));

            for (const GrainLayer& layer : stack.layers) {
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
                if (margin > 0 && paddedLuma &&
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
    // runWorkers joins every started thread (even ones launched after a
    // sibling has already thrown, or after thread construction itself
    // fails) and rethrows the first captured exception here; it never
    // returns a partially-rendered band as if it had succeeded.
    runWorkers(n, worker);
}

// Converts a freshly-read chunk of rows to the encoded working domain
// (only needed for ICC sources; profile-free input is already sRGB-encoded).
//
// Known limitation: linearToSrgb() clamps to [0,1], so any source colour
// outside the sRGB gamut (negative or >1 linear components from a
// wide-gamut profile) is clipped here. applyGrain() sidesteps this round
// trip entirely for a genuinely identity stack (isEffectiveIdentity), but
// an enabled edit still uses this legacy bounded working gamut — extending
// it is a separate design decision.
void toWorking(const ColorManager& cm, float* rows, int pixels, int channels) {
    if (!cm.usingIcc()) return;
    cm.toLinear(rows, pixels);
    size_t n = static_cast<size_t>(pixels) * channels;
    for (size_t i = 0; i < n; ++i) {
        if (channels == 4 && (i & 3) == 3) continue;
        rows[i] = linearToSrgb(rows[i]);
    }
}

void fromWorking(const ColorManager& cm, float* rows, int pixels, int channels) {
    if (!cm.usingIcc()) return;
    size_t n = static_cast<size_t>(pixels) * channels;
    for (size_t i = 0; i < n; ++i) {
        if (channels == 4 && (i & 3) == 3) continue;
        rows[i] = srgbToLinear(rows[i]);
    }
    cm.fromLinear(rows, pixels);
}

} // namespace

int stackLumaMargin(const GrainStack& stack, int64_t imageWidth) {
    int m = 0;
    for (const GrainLayer& layer : stack.layers)
        if (layer.enabled && layer.model && layer.opacity > 0.0f)
            m = std::max(m, layer.model->lumaMarginFor(imageWidth));
    return std::min(m, 512);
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
        if (i + 1 < passes.size())
            for (float& vpx : tmp)
                vpx = std::floor(std::clamp(vpx, 0.0f, 1.0f) * 65535.0f +
                                 0.5f) *
                      (1.0f / 65535.0f);
        for (int y = 0; y < ext.height; ++y)
            std::copy_n(tmp.data() + static_cast<size_t>(y) * ext.width * channels,
                        static_cast<size_t>(ext.width) * channels,
                        pixels + ((static_cast<size_t>(ext.y0 - bufY0 + y)) * bufW +
                                  static_cast<size_t>(ext.x0 - bufX0)) * channels);
    }
}

namespace {

// In-memory intermediate store for multi-pass rendering (encoded working
// domain, uint16). Bounded by one frame; RAW/scan sources are sensor-sized.
struct MemStore {
    int64_t width = 0, height = 0;
    int channels = 0;
    std::vector<uint16_t> px;
};

class MemStoreWriter final : public ImageWriter {
public:
    explicit MemStoreWriter(MemStore& s) : s_(s) {}
    void writeRows(int count, const float* src) override {
        size_t n = static_cast<size_t>(count) * s_.width * s_.channels;
        for (size_t i = 0; i < n; ++i)
            s_.px[pos_ + i] = static_cast<uint16_t>(
                std::clamp(src[i], 0.0f, 1.0f) * 65535.0f + 0.5f);
        pos_ += n;
    }
    void finish() override {}

private:
    MemStore& s_;
    size_t pos_ = 0;
};

class MemStoreReader final : public ImageReader {
public:
    explicit MemStoreReader(const MemStore& s) : s_(s) {
        info_.width = s.width;
        info_.height = s.height;
        info_.channels = s.channels;
        info_.bitDepth = 16;
    }
    const ImageInfo& info() const override { return info_; }
    void readRows(int count, float* dst) override {
        size_t n = static_cast<size_t>(count) * s_.width * s_.channels;
        for (size_t i = 0; i < n; ++i)
            dst[i] = s_.px[pos_ + i] * (1.0f / 65535.0f);
        pos_ += n;
    }

private:
    const MemStore& s_;
    ImageInfo info_;
    size_t pos_ = 0;
};

void applyGrainPass(ImageReader& reader, ImageWriter& writer,
                    const GrainStack& stack, const ColorManager& cmIn,
                    const ColorManager& cmOut, const PipelineOptions& opt);

// Streams source rows straight to the writer with no colour-management
// round trip and no processing: the writer still owns depth quantization,
// and ICC bytes/alpha are the caller's and the source's, untouched here.
// Bands are opt.tileSize rows, so memory stays O(width * tileSize).
void streamIdentity(ImageReader& reader, ImageWriter& writer,
                    const PipelineOptions& opt) {
    const ImageInfo& info = reader.info();
    const int64_t height = info.height;
    const int tileSize = opt.tileSize; // validated to [64, 1024] by the caller
    std::vector<float> band(static_cast<size_t>(info.width) * tileSize *
                            info.channels);
    for (int64_t y0 = 0; y0 < height; y0 += tileSize) {
        int bh = static_cast<int>(std::min<int64_t>(tileSize, height - y0));
        reader.readRows(bh, band.data());
        writer.writeRows(bh, band.data());
        if (opt.progress) opt.progress(std::min(y0 + tileSize, height), height);
    }
}

} // namespace

void applyGrain(ImageReader& reader, ImageWriter& writer,
                const GrainStack& stack, const ColorManager& cm,
                const PipelineOptions& opt) {
    // Reject an out-of-domain tileSize/threads before it reaches the
    // std::clamp() bound computation below, whose lower bound is derived
    // from opt.tileSize and can exceed its upper bound for large values.
    validatePipelineOptions(opt);
    // A stack that cannot change any sample must not take the working-
    // space round trip: for an ICC source that round trip clamps
    // out-of-sRGB-gamut colours even when nothing was edited.
    if (isEffectiveIdentity(stack)) {
        streamIdentity(reader, writer, opt);
        return;
    }
    std::vector<GrainStack> passes = splitIntoPasses(stack);
    if (passes.size() == 1) {
        applyGrainPass(reader, writer, stack, cm, cm, opt);
        return;
    }
    // Chain passes through in-memory stores; ICC transforms only touch the
    // real input (first read) and the real output (last write).
    const ImageInfo& info = reader.info();
    ColorManager identity({}, info.channels);
    MemStore a, b;
    for (size_t i = 0; i < passes.size(); ++i) {
        bool first = i == 0, last = i + 1 == passes.size();
        MemStore& dst = (i % 2 == 0) ? a : b;
        MemStore& src = (i % 2 == 0) ? b : a;
        std::unique_ptr<MemStoreReader> midReader;
        if (!first) midReader = std::make_unique<MemStoreReader>(src);
        std::unique_ptr<MemStoreWriter> midWriter;
        if (!last) {
            dst.width = info.width;
            dst.height = info.height;
            dst.channels = info.channels;
            dst.px.resize(static_cast<size_t>(info.width) * info.height *
                          info.channels);
            midWriter = std::make_unique<MemStoreWriter>(dst);
        }
        applyGrainPass(first ? reader : *midReader,
                       last ? writer : *midWriter, passes[i],
                       first ? cm : identity, last ? cm : identity, opt);
    }
}

namespace {

void applyGrainPass(ImageReader& reader, ImageWriter& writer,
                    const GrainStack& stack, const ColorManager& cmIn,
                    const ColorManager& cmOut, const PipelineOptions& opt) {
    const ImageInfo& info = reader.info();
    const int64_t width = info.width, height = info.height;
    const int ch = info.channels;
    // Margin-heavy stacks (voronoi especially) waste most of their work
    // re-rendering overlapping context windows when tiles are small: the
    // per-tile cost scales with (tile + 2*grow)^2 / tile^2. Growing the
    // tile toward 2*grow slashes that overlap; tile invariance guarantees
    // the output is bit-identical for any tile size.
    const int growAll = stackTotalGrow(stack, reader.info().width);
    const int tileSize =
        std::clamp(2 * growAll, std::max(64, opt.tileSize), 1024);
    const int m = stackLumaMargin(stack, width);

    std::vector<float> band(static_cast<size_t>(width) * tileSize * ch);

    if (m == 0) {
        for (int64_t y0 = 0; y0 < height; y0 += tileSize) {
            int bh = static_cast<int>(std::min<int64_t>(tileSize, height - y0));
            reader.readRows(bh, band.data());
            toWorking(cmIn, band.data(), static_cast<int>(width * bh), ch);
            stack.pointOps.apply(band.data(), static_cast<int>(width * bh), ch);
            processBand(band.data(), width, bh, ch, 0, y0, width, height,
                        stack, tileSize, opt.threads);
            fromWorking(cmOut, band.data(), static_cast<int>(width * bh), ch);
            writer.writeRows(bh, band.data());
            if (opt.progress) opt.progress(std::min(y0 + tileSize, height), height);
        }
        return;
    }

    // Neighborhood path: keep a rolling window of input rows so each band
    // can hand models edge-clamped luma reaching `m` rows beyond the band.
    // Memory stays O(width * (tileSize + 2m)) — still out-of-core.
    const int paddedStride = static_cast<int>(width) + 2 * m;
    std::vector<float> window; // encoded pixel rows [winStart, winEnd)
    int64_t winStart = 0, winEnd = 0;
    const size_t rowVals = static_cast<size_t>(width) * ch;

    auto extendTo = [&](int64_t target) {
        target = std::min(target, height);
        if (target <= winEnd) return;
        size_t add = static_cast<size_t>(target - winEnd);
        size_t old = window.size();
        window.resize(old + add * rowVals);
        reader.readRows(static_cast<int>(add), window.data() + old);
        toWorking(cmIn, window.data() + old,
                  static_cast<int>(add * width), ch);
        // Base point ops run before any layer (including neighborhood
        // layers, whose padded luma is built from these adjusted rows).
        stack.pointOps.apply(window.data() + old,
                             static_cast<int>(add * width), ch);
        winEnd = target;
    };

    std::vector<float> lumaPlane(static_cast<size_t>(paddedStride) *
                                 (tileSize + 2 * m));
    const bool wantColor = stackWantsColor(stack);
    std::vector<float> colorPlane;
    if (wantColor)
        colorPlane.resize(static_cast<size_t>(paddedStride) *
                          (tileSize + 2 * m) * 3);

    for (int64_t y0 = 0; y0 < height; y0 += tileSize) {
        int64_t y1 = std::min<int64_t>(y0 + tileSize, height);
        int bh = static_cast<int>(y1 - y0);
        extendTo(y1 + m);

        // Build the padded luma (and optionally RGB) planes for rows
        // y0-m .. y1+m, edge-clamped.
        for (int64_t r = y0 - m; r < y1 + m; ++r) {
            int64_t rc = std::clamp<int64_t>(r, 0, height - 1);
            const float* src = window.data() + (rc - winStart) * rowVals;
            size_t prow = static_cast<size_t>(r - (y0 - m)) * paddedStride;
            float* dst = lumaPlane.data() + prow;
            for (int64_t x = 0; x < width; ++x)
                dst[m + x] = encodedLuma(src + x * ch, ch);
            std::fill(dst, dst + m, dst[m]);
            std::fill(dst + m + width, dst + paddedStride, dst[m + width - 1]);
            if (wantColor) {
                float* cdst = colorPlane.data() + prow * 3;
                for (int64_t x = 0; x < width; ++x) {
                    const float* px = src + x * ch;
                    float* o = cdst + (m + x) * 3;
                    o[0] = px[0];
                    o[1] = ch >= 3 ? px[1] : px[0];
                    o[2] = ch >= 3 ? px[2] : px[0];
                }
                for (int x = 0; x < m; ++x)
                    for (int c = 0; c < 3; ++c) {
                        cdst[x * 3 + c] = cdst[m * 3 + c];
                        cdst[(m + width + x) * 3 + c] =
                            cdst[(m + width - 1) * 3 + c];
                    }
            }
        }

        std::copy(window.data() + (y0 - winStart) * rowVals,
                  window.data() + (y1 - winStart) * rowVals, band.data());
        processBand(band.data(), width, bh, ch, 0, y0, width, height, stack,
                    tileSize, opt.threads, lumaPlane.data(), m,
                    wantColor ? colorPlane.data() : nullptr);
        fromWorking(cmOut, band.data(), static_cast<int>(width * bh), ch);
        writer.writeRows(bh, band.data());

        // Next band needs rows from y1 - m onward.
        int64_t keepFrom = std::max<int64_t>(0, y1 - m);
        if (keepFrom > winStart) {
            window.erase(window.begin(),
                         window.begin() +
                             static_cast<int64_t>((keepFrom - winStart) * rowVals));
            winStart = keepFrom;
        }
        if (opt.progress) opt.progress(y1, height);
    }
}

} // namespace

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
    validateImageShape(width, height, 3);
    validatePipelineOptions(opt);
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
