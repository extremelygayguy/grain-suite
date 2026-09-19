#include "core/pipeline.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <memory>
#include <numeric>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "core/parallel.h"
#include "core/resource_limits.h"
#include "core/source_document.h"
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

// One adjustment layer applied to tile [x0, x0+tw) of a band: a per-pixel
// transform of the running composite (colour images only), opacity-mixed.
// Shared by the legacy per-band path (processBand) and the plan executor so
// the arithmetic exists once.
void applyAdjustmentToTile(const GrainLayer& layer, float* band, int64_t width,
                           int bandH, int64_t x0, int tw, int channels) {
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
}

// Blends one model layer's tile of grain (tw*bandH*3 signed RGB values)
// into the band: per-layer tone weight, channel gains, Blend If, blend mode
// and opacity. Shared with the plan executor for the same reason.
void blendGrainIntoTile(const GrainLayer& layer, float* band, int64_t width,
                        int bandH, int64_t x0, int tw, int channels,
                        const float* grainBuf) {
    const int colorCh = std::min(channels, 3);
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
        const float* g = grainBuf + static_cast<size_t>(yy) * tw * 3;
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
                    applyAdjustmentToTile(layer, band, width, bandH, x0, tw,
                                          channels);
                    continue;
                }
                if (!layer.model) continue;
                // A model must never be handed less context than it declared.
                if (layer.model->lumaMarginFor(imgW) > margin)
                    throw std::logic_error(
                        "processBand: layer '" + layer.type + "' declares " +
                        std::to_string(layer.model->lumaMarginFor(imgW)) +
                        " px of context but was supplied " +
                        std::to_string(margin));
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

                blendGrainIntoTile(layer, band, width, bandH, x0, tw, channels,
                                   grainBuf.data());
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

} // namespace

int stackLumaMargin(const GrainStack& stack, int64_t imageWidth) {
    // The largest context any active model declares — exactly. There is no
    // ceiling here: a model receives the context it asked for or the render
    // is refused by the budget checks (core/resource_limits.h).
    int m = 0;
    for (size_t i = 0; i < stack.layers.size(); ++i) {
        const GrainLayer& layer = stack.layers[i];
        if (!layer.enabled || !layer.model || layer.opacity <= 0.0f) continue;
        const int mm = layer.model->lumaMarginFor(imageWidth);
        validateModelMargin(mm, "layer " + std::to_string(i) + " (" + layer.type + ")");
        m = std::max(m, mm);
    }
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
    int64_t total = 0;
    for (const GrainStack& pass : splitIntoPasses(stack))
        total += stackLumaMargin(pass, imageWidth);
    if (total > kMaxContextMargin)
        throw ContextBudgetError(
            "the stack's passes together need " + std::to_string(total) +
                " px of context, more than the supported " +
                std::to_string(kMaxContextMargin),
            UINT64_MAX, 0, static_cast<int>(std::min<int64_t>(total, INT_MAX)));
    return static_cast<int>(total);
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
            const bool wantColor = stackWantsColor(passes[i]);
            // The context plane is allocated at its full declared size or
            // refused explicitly; it is never clipped.
            const uint64_t pwU = checkedAdd(static_cast<uint64_t>(ext.width),
                                            2ull * static_cast<uint64_t>(m));
            const uint64_t phU = checkedAdd(static_cast<uint64_t>(ext.height),
                                            2ull * static_cast<uint64_t>(m));
            const uint64_t planeBytes =
                checkedMul(checkedMul(pwU, phU), wantColor ? 16 : 4);
            if (pwU > static_cast<uint64_t>(INT_MAX) || phU > static_cast<uint64_t>(INT_MAX) ||
                planeBytes > kDefaultMaxContextBytes)
                throw ContextBudgetError(
                    "crop render needs " + std::to_string(planeBytes) +
                        " bytes of context (margin " + std::to_string(m) +
                        " px around a " + std::to_string(ext.width) + "x" +
                        std::to_string(ext.height) + " region); the limit is " +
                        std::to_string(kDefaultMaxContextBytes) + " bytes",
                    planeBytes, kDefaultMaxContextBytes, m);
            int pw = static_cast<int>(pwU), ph = static_cast<int>(phU);
            lumaPlane.resize(static_cast<size_t>(pw) * ph);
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
        if (i + 1 < passes.size()) legacyWorkingCheckpoint(tmp);
        for (int y = 0; y < ext.height; ++y)
            std::copy_n(tmp.data() + static_cast<size_t>(y) * ext.width * channels,
                        static_cast<size_t>(ext.width) * channels,
                        pixels + ((static_cast<size_t>(ext.y0 - bufY0 + y)) * bufW +
                                  static_cast<size_t>(ext.x0 - bufX0)) * channels);
    }
}

namespace {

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

// ---- plan executor ---------------------------------------------------------

// A float view of an image that pass inputs and model contexts are read
// from. `rect` may extend past the image on any side; out-of-range pixels
// are edge-clamped, exactly as the legacy padded planes were.
class PlaneSource {
public:
    virtual ~PlaneSource() = default;
    virtual void readRect(const Rect64& rect, float* dst) = 0;
};

// A completely written RasterStore as a float plane. UNorm16 stores are
// dequantized through Task 9's row helper; Float32 stores are read as-is.
class StorePlane final : public PlaneSource {
public:
    explicit StorePlane(const RasterStore& s) : s_(s) {}
    void readRect(const Rect64& rect, float* dst) override {
        if (rect.width <= 0 || rect.height <= 0) return;
        if (s_.format() == SampleFormat::Float32) {
            s_.readRect(rect, EdgePolicy::Clamp, dst);
            return;
        }
        const size_t n = static_cast<size_t>(rect.width) * rect.height *
                         s_.channels();
        tmp_.resize(n);
        s_.readRect(rect, EdgePolicy::Clamp, tmp_.data());
        dequantizeWorkingRow(tmp_.data(), dst, n);
    }

private:
    const RasterStore& s_;
    std::vector<uint16_t> tmp_;
};

// The post-base source, produced ONCE from the caller's sequential reader:
// each row is read, taken through the input colour boundary
// (toWorkingEncoded with the real profile) and BasePointOps, and retained
// in a rolling window. When later passes need the original again, every
// new row is also appended to `mirror` (a Float32 store, so "original"
// never depends on which pass reads it).
class StreamPlane final : public PlaneSource {
public:
    StreamPlane(ImageReader& rd, const ColorManager& cm, const BasePointOps& ops,
                RasterStore* mirror)
        : rd_(rd), cm_(cm), ops_(ops), mirror_(mirror),
          w_(rd.info().width), h_(rd.info().height), ch_(rd.info().channels),
          rowVals_(static_cast<size_t>(w_) * static_cast<size_t>(ch_)) {}

    // Reads and converts rows up to `target` (exclusive), capped at the image.
    void extendTo(int64_t target) {
        target = std::min(target, h_);
        if (target <= winEnd_) return;
        const size_t add = static_cast<size_t>(target - winEnd_);
        const size_t old = window_.size();
        window_.resize(old + add * rowVals_);
        float* dst = window_.data() + old;
        rd_.readRows(static_cast<int>(add), dst);
        toWorkingEncoded(cm_, dst, static_cast<int>(add * static_cast<size_t>(w_)), ch_);
        ops_.apply(dst, static_cast<int>(add * static_cast<size_t>(w_)), ch_);
        if (mirror_) mirror_->writeRows(static_cast<int>(add), dst);
        winEnd_ = target;
    }
    void discardBefore(int64_t row) {
        if (row <= winStart_) return;
        row = std::min(row, winEnd_);
        window_.erase(window_.begin(),
                      window_.begin() + static_cast<int64_t>(
                                            static_cast<size_t>(row - winStart_) * rowVals_));
        winStart_ = row;
    }
    void readRect(const Rect64& r, float* dst) override {
        for (int64_t dy = 0; dy < r.height; ++dy) {
            const int64_t sy = std::clamp<int64_t>(r.y + dy, 0, h_ - 1);
            if (sy < winStart_ || sy >= winEnd_)
                throw std::logic_error(
                    "executeRenderPlan: source row is outside the retained window");
            const float* srow =
                window_.data() + static_cast<size_t>(sy - winStart_) * rowVals_;
            float* drow = dst + static_cast<size_t>(dy) * r.width * ch_;
            for (int64_t dx = 0; dx < r.width; ++dx) {
                const int64_t sx = std::clamp<int64_t>(r.x + dx, 0, w_ - 1);
                std::memcpy(drow + static_cast<size_t>(dx) * ch_,
                            srow + static_cast<size_t>(sx) * ch_,
                            static_cast<size_t>(ch_) * sizeof(float));
            }
        }
    }

private:
    ImageReader& rd_;
    const ColorManager& cm_;
    const BasePointOps& ops_;
    RasterStore* mirror_;
    int64_t w_, h_;
    int ch_;
    size_t rowVals_;
    std::vector<float> window_;
    int64_t winStart_ = 0, winEnd_ = 0;
};

// Padded luma (and optionally RGB) planes of one context image for one
// band: rows y0-m .. y1+m, columns -m .. W+m, edge-clamped. Column 0 of the
// plane is global column -m, so a tile's padded origin is plane column x0.
struct ContextPlanes {
    PlaneSource* plane = nullptr;
    bool built = false;
    std::vector<float> luma, color;
};

// Random-access adapter so whole-image solves can read a PlaneSource
// through the public ImagePlaneSource interface (edge-clamping included
// in the plane itself).
class PlaneAdapter final : public ImagePlaneSource {
public:
    PlaneAdapter(PlaneSource* p, int64_t w, int64_t h, int c)
        : p_(p), w_(w), h_(h), c_(c) {}
    int64_t width() const override { return w_; }
    int64_t height() const override { return h_; }
    int channels() const override { return c_; }
    void readRect(int64_t x, int64_t y, int64_t w, int64_t h,
                  float* dst) override {
        p_->readRect(Rect64{x, y, w, h}, dst);
    }

private:
    PlaneSource* p_;
    int64_t w_, h_;
    int c_;
};

void buildContextPlanes(ContextPlanes& cp, int m, bool wantColor, int64_t y0,
                        int bh, int64_t W, int C) {
    const size_t ps = static_cast<size_t>(W) + 2 * static_cast<size_t>(m);
    const size_t rows = static_cast<size_t>(bh) + 2 * static_cast<size_t>(m);
    cp.luma.resize(ps * rows);
    if (wantColor) cp.color.resize(ps * rows * 3);
    std::vector<float> rowbuf(ps * static_cast<size_t>(C));
    for (size_t r = 0; r < rows; ++r) {
        cp.plane->readRect(Rect64{-m, y0 - m + static_cast<int64_t>(r),
                                  static_cast<int64_t>(ps), 1},
                           rowbuf.data());
        float* ld = cp.luma.data() + r * ps;
        for (size_t x = 0; x < ps; ++x)
            ld[x] = encodedLuma(rowbuf.data() + x * static_cast<size_t>(C), C);
        if (wantColor) {
            float* cd = cp.color.data() + r * ps * 3;
            for (size_t x = 0; x < ps; ++x) {
                const float* px = rowbuf.data() + x * static_cast<size_t>(C);
                float* o = cd + x * 3;
                o[0] = px[0];
                o[1] = C >= 3 ? px[1] : px[0];
                o[2] = C >= 3 ? px[2] : px[0];
            }
        }
    }
    cp.built = true;
}

} // namespace

RenderPreflight preflightRenderPlan(const RenderPlan& plan, const GrainStack& stack,
                                    int64_t width, int64_t height, int channels,
                                    const RenderExecutionOptions& ro) {
    const PipelineOptions& opt = ro.pipeline;
    validatePipelineOptions(opt);
    validateImageShape(width, height, channels);
    if (ro.scratchPageRows <= 0)
        throw std::invalid_argument("executeRenderPlan: scratchPageRows must be positive");

    for (const RenderPlanStage& st : plan.stages) {
        if (st.layerIndex >= stack.layers.size())
            throw std::invalid_argument("executeRenderPlan: plan does not match the stack");
        const GrainLayer& l = stack.layers[st.layerIndex];
        if ((st.kind == PlanStageKind::Model && !l.model) ||
            (st.kind == PlanStageKind::Adjustment && !l.adjustment))
            throw std::invalid_argument("executeRenderPlan: plan does not match the stack");
    }

    RenderPreflight pre;
    const size_t nPasses = std::max<size_t>(1, plan.passes.size());
    // The original is needed after pass 0 only if some later pass reads it;
    // pass 0 always has it in its own rolling window.
    for (const RenderPlanStage& st : plan.stages)
        if (st.pass > 0 && st.kind == PlanStageKind::Model &&
            st.modelContextId == plan.sourceId) {
            pre.needsSourceStore = true;
            pre.lastSourcePass = std::max<size_t>(pre.lastSourcePass, st.pass);
        }

    // Whole-image solves (Task 18): a pass-0 global stage is solved before
    // any band from the fully decoded post-base image, so the original
    // must be materialised even when no later pass reads it. (Source
    // context in later passes is already covered above; composite context
    // in later passes reads the complete pass-input store.)
    for (const RenderPlanStage& st : plan.stages) {
        if (st.kind != PlanStageKind::Model || st.pass != 0) continue;
        const GrainLayer& l = stack.layers[st.layerIndex];
        if (l.model && l.model->needsGlobalSolve()) pre.needsSourceStore = true;
    }

    const int hw = static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));
    const int desiredWorkers = opt.threads > 0 ? opt.threads : hw;

    for (size_t pass = 0; pass < nPasses; ++pass) {
        const uint32_t firstStage = plan.passes.empty() ? 0 : plan.passes[pass].firstStage;
        const uint32_t stageCount = plan.passes.empty() ? 0 : plan.passes[pass].stageCount;

        PassPreflight pp;
        pp.stageMargins.assign(stageCount, 0);
        bool anySourceCtx = false, anyCompositeCtx = false;
        for (uint32_t k = 0; k < stageCount; ++k) {
            const RenderPlanStage& st = plan.stages[firstStage + k];
            if (st.kind != PlanStageKind::Model) continue;
            const GrainLayer& layer = stack.layers[st.layerIndex];
            const int mm = layer.model->lumaMarginFor(width);
            validateModelMargin(mm, "layer " + std::to_string(st.layerIndex) + " (" +
                                        layer.type + ")");
            pp.stageMargins[k] = mm;
            pp.margin = std::max(pp.margin, mm);
            if (mm > 0 && layer.model->wantsColorContext()) pp.wantColor = true;
            (st.modelContextId == plan.sourceId ? anySourceCtx : anyCompositeCtx) = true;
        }

        ContextPlanRequest req;
        req.width = width;
        req.channels = channels;
        req.margin = pp.margin;
        req.wantColor = pp.wantColor;
        req.contexts = (anySourceCtx ? 1 : 0) + (anyCompositeCtx ? 1 : 0);
        // In pass 0 the source and the pass input are the same plane.
        if (pass == 0 && req.contexts > 1) req.contexts = 1;
        req.streamsSource = pass == 0;
        req.writesCheckpoint = pass + 1 < nPasses;
        req.readsCheckpoint = pass > 0;
        const int desiredTile = std::clamp(2 * pp.margin, std::max(64, opt.tileSize), 1024);
        try {
            const ContextGeometry g = chooseContextGeometry(
                req, desiredTile, desiredWorkers, ro.maxContextBytes);
            pp.tile = g.tile;
            pp.workers = g.workers;
            pp.bytes = g.bytes.total;
        } catch (const ContextBudgetError& e) {
            throw ContextBudgetError("pass " + std::to_string(pass) + ": " + e.what(),
                                     e.requestedBytes, e.limitBytes, e.margin);
        }
        pre.passes.push_back(std::move(pp));
    }
    pre.scratchDiskBytes = estimateScratchDiskBytes(width, height, channels, nPasses,
                                                    pre.needsSourceStore, pre.lastSourcePass);
    // Whole-image solve budgets: estimated per global stage and refused
    // here — before any pixel is read or written — when the bounded cost
    // exceeds the execution budget. Margins are never reduced to fit.
    uint64_t solveScratch = 0;
    for (const RenderPlanStage& st : plan.stages) {
        if (st.kind != PlanStageKind::Model) continue;
        const GrainLayer& l = stack.layers[st.layerIndex];
        if (!l.model || !l.model->needsGlobalSolve()) continue;
        const GlobalSolveEstimate ge =
            l.model->estimateGlobalSolve(width, height, ro.globalSolve);
        solveScratch = std::max(solveScratch, ge.scratchBytes);
        if (ge.residentBytes > ro.maxContextBytes)
            throw ContextBudgetError(
                "global solve for layer " + std::to_string(st.layerIndex) +
                    " (" + l.type + ") needs " +
                    std::to_string(ge.residentBytes) +
                    " resident bytes, over the execution budget",
                ge.residentBytes, ro.maxContextBytes,
                l.model->lumaMarginFor(width));
    }
    pre.scratchDiskBytes = std::max(pre.scratchDiskBytes, solveScratch);
    return pre;
}

void preflightApplyGrain(const GrainStack& stack, const ImageInfo& info,
                         const PipelineOptions& options) {
    validatePipelineOptions(options);
    if (isEffectiveIdentity(stack)) return; // streams straight through: no context
    RenderExecutionOptions ro;
    ro.pipeline = options;
    preflightRenderPlan(makeRenderPlan(stack), stack, info.width, info.height,
                        info.channels, ro);
}

void executeRenderPlan(const RenderPlan& plan, const GrainStack& stack,
                       ImageReader& source, ImageWriter& dest,
                       const ColorManager& cm, const RenderExecutionOptions& ro,
                       RenderExecutionStats* stats) {
    const PipelineOptions& opt = ro.pipeline;
    const ImageInfo& info = source.info();
    const int64_t W = info.width, H = info.height;
    const int C = info.channels;
    // Everything that can fail for lack of context or memory fails HERE,
    // before the source is read or the destination written.
    const RenderPreflight pre = preflightRenderPlan(plan, stack, W, H, C, ro);

    RenderExecutionStats local;
    RenderExecutionStats& S = stats ? *stats : local;
    S = RenderExecutionStats{};
    int liveStores = 0;
    auto newStore = [&](SampleFormat fmt) {
        std::unique_ptr<RasterStoreBackend> backend =
            ro.scratchBackend ? ro.scratchBackend()
                              : std::make_unique<TempFileBackend>();
        auto store = std::make_unique<RasterStore>(
            W, H, C, fmt, std::move(backend), ro.scratchPageRows,
            ro.scratchCacheBudgetBytes);
        ++S.storesCreated;
        S.peakLiveStores = std::max(S.peakLiveStores, ++liveStores);
        return store;
    };
    auto release = [&](std::unique_ptr<RasterStore>& p) {
        if (p) {
            p.reset();
            --liveStores;
        }
    };
    auto noteResident = [&](const RasterStore* st) {
        if (st)
            S.peakResidentCacheBytes =
                std::max(S.peakResidentCacheBytes, st->residentCacheBytes());
    };

    const size_t nPasses = pre.passes.size();
    const bool needSourceStore = pre.needsSourceStore;
    const size_t lastSourcePass = pre.lastSourcePass;

    std::unique_ptr<RasterStore> sourceStore, inputStore;
    if (needSourceStore) {
        sourceStore = newStore(SampleFormat::Float32);
        S.sourceMaterialised = true;
    }
    StreamPlane stream(source, cm, stack.pointOps, sourceStore.get());

    for (size_t pass = 0; pass < nPasses; ++pass) {
        const bool last = pass + 1 == nPasses;
        const uint32_t firstStage =
            plan.passes.empty() ? 0 : plan.passes[pass].firstStage;
        const uint32_t stageCount =
            plan.passes.empty() ? 0 : plan.passes[pass].stageCount;

        // Geometry decided by the preflight: the pass-wide context margin is
        // exactly the largest any model declares (never clipped); only the
        // band height and worker count may have been reduced to fit.
        const PassPreflight& pp = pre.passes[pass];
        const std::vector<int>& stageMargin = pp.stageMargins;
        const int m = pp.margin;
        const bool wantColor = pp.wantColor;
        const int tile = pp.tile;

        std::unique_ptr<StorePlane> inStore, srcStore;
        PlaneSource* inPlane = &stream;
        PlaneSource* srcPlane = &stream;
        if (pass > 0) {
            inStore = std::make_unique<StorePlane>(*inputStore);
            inPlane = inStore.get();
            if (sourceStore) {
                srcStore = std::make_unique<StorePlane>(*sourceStore);
                srcPlane = srcStore.get();
            }
        }

        // Whole-image solves run once per pass, before any band, over the
        // complete context image. In pass 0 the stream is drained into the
        // materialised mirror in band-sized chunks (bounded peak), the
        // window is released, and bands then read from the mirror —
        // identical pixels, no transient full-frame buffer. Later passes
        // read the already-complete pass-input store. Preflight forces the
        // mirror whenever a pass-0 global stage exists.
        GlobalSolveOptions gopts = ro.globalSolve;
        gopts.scratchBackend = ro.scratchBackend;
        if (gopts.threads == 0) gopts.threads = opt.threads;
        std::vector<std::shared_ptr<GlobalSolution>> globalSols(stageCount);
        bool passHasGlobal = false;
        for (uint32_t k = 0; k < stageCount; ++k) {
            const RenderPlanStage& gst = plan.stages[firstStage + k];
            if (gst.kind != PlanStageKind::Model) continue;
            if (stack.layers[gst.layerIndex].model->needsGlobalSolve()) {
                passHasGlobal = true;
                break;
            }
        }
        std::unique_ptr<StorePlane> passStore;
        if (passHasGlobal && pass == 0) {
            if (!sourceStore)
                throw std::logic_error(
                    "executeRenderPlan: pass-0 global solve without a "
                    "materialised source");
            for (int64_t y = 0; y < H;) {
                const int64_t yn = std::min<int64_t>(y + tile, H);
                stream.extendTo(yn);
                stream.discardBefore(yn);
                y = yn;
            }
            passStore = std::make_unique<StorePlane>(*sourceStore);
            inPlane = passStore.get();
            srcPlane = passStore.get();
        }
        for (uint32_t k = 0; k < stageCount; ++k) {
            const RenderPlanStage& gst = plan.stages[firstStage + k];
            if (gst.kind != PlanStageKind::Model) continue;
            const GrainLayer& glayer = stack.layers[gst.layerIndex];
            if (!glayer.model->needsGlobalSolve()) continue;
            PlaneSource* gplane =
                (gst.modelContextId == plan.sourceId) ? srcPlane : inPlane;
            PlaneAdapter adapter(gplane, W, H, C);
            globalSols[k] =
                glayer.model->solveGlobal(adapter, W, H, C, gopts);
            if (!globalSols[k])
                throw std::logic_error(
                    "executeRenderPlan: global solve returned nothing");
            ++S.globalSolvesExecuted;
        }
        std::unique_ptr<RasterStore> outStore;
        if (!last) outStore = newStore(SampleFormat::UNorm16);
        ++S.passesExecuted;

        std::vector<float> band(static_cast<size_t>(W) * tile * C);
        std::vector<uint16_t> qrows;
        ContextPlanes ctx[2];

        for (int64_t y0 = 0; y0 < H; y0 += tile) {
            const int64_t y1 = std::min<int64_t>(y0 + tile, H);
            const int bh = static_cast<int>(y1 - y0);
            if (pass == 0) stream.extendTo(y1 + m);
            inPlane->readRect(Rect64{0, y0, W, bh}, band.data());
            ctx[0].built = ctx[1].built = false;

            auto planesFor = [&](PlaneSource* plane) -> ContextPlanes& {
                ContextPlanes* slot = nullptr;
                for (ContextPlanes& c : ctx)
                    if (c.plane == plane) { slot = &c; break; }
                if (!slot) {
                    for (ContextPlanes& c : ctx)
                        if (!c.plane) { slot = &c; break; }
                    slot->plane = plane;
                }
                if (!slot->built)
                    buildContextPlanes(*slot, m, wantColor, y0, bh, W, C);
                return *slot;
            };

            auto runTiles = [&](auto&& body) {
                const int tilesX = static_cast<int>((W + tile - 1) / tile);
                std::atomic<int> next{0};
                const int n = std::min(pp.workers, tilesX);
                runWorkers(n, [&](std::stop_token stoken) {
                    std::vector<float> grainBuf, lumaBuf;
                    for (int t = next.fetch_add(1); t < tilesX; t = next.fetch_add(1)) {
                        if (stoken.stop_requested()) return;
                        const int64_t x0 = static_cast<int64_t>(t) * tile;
                        const int tw = static_cast<int>(std::min<int64_t>(tile, W - x0));
                        body(x0, tw, grainBuf, lumaBuf);
                    }
                });
            };

            for (uint32_t k = 0; k < stageCount; ++k) {
                const RenderPlanStage& st = plan.stages[firstStage + k];
                const GrainLayer& layer = stack.layers[st.layerIndex];
                if (st.kind == PlanStageKind::Inert) continue;
                if (st.kind == PlanStageKind::Adjustment) {
                    if (C < 3) continue; // colour adjustments skip gray images
                    runTiles([&](int64_t x0, int tw, std::vector<float>&, std::vector<float>&) {
                        applyAdjustmentToTile(layer, band.data(), W, bh, x0, tw, C);
                    });
                    continue;
                }

                // Model stage: the context comes strictly from modelContextId.
                const bool ctxIsSource = st.modelContextId == plan.sourceId;
                if (!ctxIsSource && k != 0)
                    throw std::logic_error(
                        "executeRenderPlan: a composite-context stage must open its pass");
                ContextPlanes& cp = planesFor(ctxIsSource ? srcPlane : inPlane);
                const int mm = stageMargin[k];
                const bool wantsColor = mm > 0 && layer.model->wantsColorContext() &&
                                        !cp.color.empty();
                const int ps = static_cast<int>(W) + 2 * m;
                runTiles([&](int64_t x0, int tw, std::vector<float>& grainBuf,
                             std::vector<float>& lumaBuf) {
                    grainBuf.resize(static_cast<size_t>(tw) * bh * 3);
                    RenderRegion region{x0, y0, tw, bh, W, H};
                    const float* lumaPtr;
                    if (mm > 0) {
                        region.lumaMargin = m;
                        region.lumaStride = ps;
                        lumaPtr = cp.luma.data() + x0;
                        if (wantsColor) region.colorCtx = cp.color.data() + x0 * 3;
                    } else {
                        // Zero-margin model: an unpadded luma tile of the
                        // SELECTED context — never the running composite
                        // unless the plan says the composite is the context.
                        lumaBuf.resize(static_cast<size_t>(tw) * bh);
                        region.lumaMargin = 0;
                        region.lumaStride = tw;
                        for (int yy = 0; yy < bh; ++yy)
                            for (int xx = 0; xx < tw; ++xx)
                                lumaBuf[static_cast<size_t>(yy) * tw + xx] =
                                    cp.luma[static_cast<size_t>(yy + m) * ps +
                                            static_cast<size_t>(x0 + xx + m)];
                        lumaPtr = lumaBuf.data();
                    }
                    // The adapter contract: never less context than declared.
                    if (mm > 0 && region.lumaMargin < mm)
                        throw std::logic_error("executeRenderPlan: supplied context is smaller than the model declared");
                    // Whole-image models rasterise their tile from the
                    // once-per-pass solution; every other model renders
                    // from its tile context as before.
                    const std::shared_ptr<GlobalSolution>& gs = globalSols[k];
                    if (gs)
                        layer.model->renderFromSolution(*gs, region, lumaPtr,
                                                        grainBuf.data());
                    else
                        layer.model->render(region, lumaPtr, grainBuf.data());
                    blendGrainIntoTile(layer, band.data(), W, bh, x0, tw, C,
                                       grainBuf.data());
                });
            }

            const size_t nSamples = static_cast<size_t>(W) * bh * C;
            if (last) {
                // The output colour boundary: once, on the final composite.
                fromWorkingEncoded(cm, band.data(), static_cast<int>(W * bh), C);
                dest.writeRows(bh, band.data());
            } else {
                // The checkpoint: quantize on write, dequantize on read
                // (Task 9's rule) — no profile transform, alpha included.
                qrows.resize(nSamples);
                quantizeWorkingRow(band.data(), qrows.data(), nSamples);
                outStore->writeRows(bh, qrows.data());
            }
            noteResident(inputStore.get());
            noteResident(sourceStore.get());
            noteResident(outStore.get());
            if (pass == 0) stream.discardBefore(std::max<int64_t>(0, y1 - m));
            if (opt.progress) opt.progress(y1, H);
        }

        // Discard what the plan proves is no longer needed.
        release(inputStore);
        inputStore = std::move(outStore);
        if (pass >= lastSourcePass) release(sourceStore);
        if (!last) ++S.checkpointsApplied;
    }
}

std::vector<float>
renderSnapshotRegion(std::shared_ptr<const SourceImage> snapshot,
                     const RenderPlan& plan, const GrainStack& stack,
                     const Rect64& region, const RenderExecutionOptions& ro,
                     RenderExecutionStats* stats,
                     const ColorManager* colorManager) {
    if (!snapshot || !snapshot->store)
        throw std::invalid_argument("renderSnapshotRegion: no snapshot");
    const ImageInfo& info = snapshot->info;
    if (region.width <= 0 || region.height <= 0 || region.x < 0 ||
        region.y < 0 || region.x + region.width > info.width ||
        region.y + region.height > info.height)
        throw std::invalid_argument(
            "renderSnapshotRegion: region is outside the snapshot");

    const size_t samples =
        static_cast<size_t>(region.width) * region.height * info.channels;
    std::vector<float> result(samples);

    // The export identity contract bypasses both ICC boundaries. Preserve it
    // here too, including exact native UNORM16 sample values.
    if (isEffectiveIdentity(stack)) {
        std::vector<uint16_t> encoded(samples);
        snapshot->store->readRect(region, EdgePolicy::Clamp, encoded.data());
        dequantizeWorkingRow(encoded.data(), result.data(), encoded.size());
        if (stats) *stats = RenderExecutionStats{};
        return result;
    }

    class RegionWriter final : public ImageWriter {
    public:
        RegionWriter(const ImageInfo& info, Rect64 region,
                     std::vector<float>& result)
            : info_(info), region_(region), result_(result) {}

        void writeRows(int count, const float* src) override {
            const int C = info_.channels;
            for (int r = 0; r < count; ++r) {
                const int64_t y = row_ + r;
                if (y < region_.y || y >= region_.y + region_.height) continue;
                const float* s =
                    src + (static_cast<size_t>(r) * info_.width + region_.x) * C;
                float* d = result_.data() +
                           static_cast<size_t>(y - region_.y) * region_.width * C;
                std::copy_n(s, static_cast<size_t>(region_.width) * C, d);
            }
            row_ += count;
        }
        void finish() override {}
        int64_t rowsWritten() const { return row_; }

    private:
        ImageInfo info_;
        Rect64 region_;
        std::vector<float>& result_;
        int64_t row_ = 0;
    } writer(info, region, result);

    auto reader = openSnapshotReader(std::move(snapshot));
    std::unique_ptr<ColorManager> owned;
    if (!colorManager) {
        owned = std::make_unique<ColorManager>(info.icc, info.channels);
        colorManager = owned.get();
    }
    executeRenderPlan(plan, stack, *reader, writer, *colorManager, ro, stats);
    if (writer.rowsWritten() != info.height)
        throw std::logic_error(
            "renderSnapshotRegion: executor did not write the full image");
    return result;
}

void applyGrain(ImageReader& reader, ImageWriter& writer,
                const GrainStack& stack, const ColorManager& cm,
                const PipelineOptions& opt) {
    // Reject an out-of-domain tileSize/threads before it reaches the
    // std::clamp() bound computation in the executor, whose lower bound is
    // derived from opt.tileSize and can exceed its upper bound.
    validatePipelineOptions(opt);
    // A stack that cannot change any sample must not take the working-
    // space round trip: for an ICC source that round trip clamps
    // out-of-sRGB-gamut colours even when nothing was edited.
    if (isEffectiveIdentity(stack)) {
        streamIdentity(reader, writer, opt);
        return;
    }
    // Everything else — one pass or many — runs the plan: original and
    // running-composite inputs are separate, checkpoints are the plan's,
    // and intermediates live in bounded RasterStores.
    RenderExecutionOptions ro;
    ro.pipeline = opt;
    executeRenderPlan(makeRenderPlan(stack), stack, reader, writer, cm, ro);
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
    validateImageShape(width, height, 3);
    validatePipelineOptions(opt);
    const int ch = 3;
    // Same adaptive tiling as applyGrain: fewer, larger tiles when the
    // stack's context margins are deep. Output is tile-size invariant.
    const int growAll = stackTotalGrow(stack, width);
    const int m = stackLumaMargin(stack, width);
    // Same budget as the plan executor (kDefaultMaxContextBytes): the
    // plate's context planes are allocated at their full declared size or
    // the render is refused up front; only the band height and worker count
    // may shrink to fit.
    ContextPlanRequest req;
    req.width = width;
    req.channels = ch;
    req.margin = m;
    req.wantColor = m > 0 && stackWantsColor(stack);
    req.contexts = m > 0 ? 1 : 0;
    const int desiredWorkers =
        opt.threads > 0 ? opt.threads
                        : static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));
    const ContextGeometry geo = chooseContextGeometry(
        req, std::clamp(2 * growAll, std::max(64, opt.tileSize), 1024),
        desiredWorkers, kDefaultMaxContextBytes);
    const int tileSize = geo.tile;
    const int plateThreads = geo.workers;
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
                    tileSize, plateThreads,
                    m > 0 ? lumaPlane.data() : nullptr, m,
                    colorPlane.empty() ? nullptr : colorPlane.data());
        writer.writeRows(bh, band.data());
        if (opt.progress) opt.progress(std::min(y0 + tileSize, height), height);
    }
}

} // namespace grain
