#include "core/pipeline.h"

#include <algorithm>
#include <atomic>
#include <thread>
#include <vector>

namespace grain {

namespace {

// Encoded-domain luma (Rec.709 weights on display-gamma values), the
// standard domain for perceptually uniform grain response.
inline float encodedLuma(const float* px, int channels) {
    if (channels < 3) return px[0];
    return 0.2126f * px[0] + 0.7152f * px[1] + 0.0722f * px[2];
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
                 const float* paddedColor = nullptr) {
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

            for (const GrainLayer& layer : stack.layers) {
                if (!layer.enabled || layer.opacity <= 0.0f) continue;
                if (layer.adjustment) {
                    // Adjustment layer: per-pixel transform of the running
                    // composite (color images only), opacity-mixed.
                    if (channels < 3) continue;
                    for (int yy = 0; yy < bandH; ++yy) {
                        float* row = band +
                                     (static_cast<int64_t>(yy) * width + x0) * channels;
                        for (int xx = 0; xx < tw; ++xx) {
                            float* px = row + static_cast<int64_t>(xx) * channels;
                            float adj[3] = {px[0], px[1], px[2]};
                            layer.adjustment->apply(adj);
                            for (int c = 0; c < 3; ++c)
                                px[c] = std::clamp(
                                    px[c] + (adj[c] - px[c]) * layer.opacity,
                                    0.0f, 1.0f);
                        }
                    }
                    continue;
                }
                if (!layer.model) continue;
                RenderRegion region{bandX0 + x0, y0, tw, bandH, imgW, imgH};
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

// Converts a freshly-read chunk of rows to the encoded working domain
// (only needed for ICC sources; profile-free input is already sRGB-encoded).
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

void applyGrain(ImageReader& reader, ImageWriter& writer,
                const GrainStack& stack, const ColorManager& cm,
                const PipelineOptions& opt) {
    const ImageInfo& info = reader.info();
    const int64_t width = info.width, height = info.height;
    const int ch = info.channels;
    const int tileSize = std::max(64, opt.tileSize);
    const int m = stackLumaMargin(stack, width);

    std::vector<float> band(static_cast<size_t>(width) * tileSize * ch);

    if (m == 0) {
        for (int64_t y0 = 0; y0 < height; y0 += tileSize) {
            int bh = static_cast<int>(std::min<int64_t>(tileSize, height - y0));
            reader.readRows(bh, band.data());
            toWorking(cm, band.data(), static_cast<int>(width * bh), ch);
            stack.pointOps.apply(band.data(), static_cast<int>(width * bh), ch);
            processBand(band.data(), width, bh, ch, 0, y0, width, height,
                        stack, tileSize, opt.threads);
            fromWorking(cm, band.data(), static_cast<int>(width * bh), ch);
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
        toWorking(cm, window.data() + old,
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
        fromWorking(cm, band.data(), static_cast<int>(width * bh), ch);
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
                    paddedColor ? paddedColor + off * 3 : nullptr);
    }
}

void renderGrainPlate(int64_t width, int64_t height, ImageWriter& writer,
                      const GrainStack& stack, const PipelineOptions& opt) {
    const int ch = 3;
    const int tileSize = std::max(64, opt.tileSize);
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
