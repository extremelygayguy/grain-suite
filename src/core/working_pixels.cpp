#include "core/working_pixels.h"

#include <algorithm>
#ifdef __APPLE__
#include <dispatch/dispatch.h>
#include <exception>
#include <mutex>
#endif

namespace grain {
namespace {

// Keep the existing per-pixel math, but distribute large ICC boundaries over
// macOS's reusable worker pool. LCMS transforms use NOCACHE (see color.cpp),
// so concurrent calls share only immutable transform data. Each slice owns a
// disjoint set of complete pixels; no reduction or rounding order changes.
// dispatch_apply_f is synchronous: rows and ColorManager outlive every task.
template<class Convert>
void convertColorSlices(float* rows, int pixels, int channels, Convert convert) {
#ifdef __APPLE__
    constexpr int minPixelsPerSlice = 8192;
    constexpr int parallelThreshold = 32768;
    if (pixels >= parallelThreshold) {
        const size_t slices = static_cast<size_t>(std::min(8, pixels / minPixelsPerSlice));
        struct Work {
            float* rows;
            int pixels, channels;
            size_t slices;
            Convert& convert;
            std::mutex errorMutex;
            std::exception_ptr error;
        } work{rows, pixels, channels, slices, convert, {}, {}};
        dispatch_apply_f(slices, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0),
            &work, [](void* context, size_t index) {
                auto& w = *static_cast<Work*>(context);
                const size_t begin = static_cast<size_t>(w.pixels) * index / w.slices;
                const size_t end = static_cast<size_t>(w.pixels) * (index + 1) / w.slices;
                try {
                    w.convert(w.rows + begin * w.channels, static_cast<int>(end - begin));
                } catch (...) {
                    std::lock_guard lock(w.errorMutex);
                    if (!w.error) w.error = std::current_exception();
                }
            });
        if (work.error) std::rethrow_exception(work.error);
        return;
    }
#else
    (void)channels;
#endif
    convert(rows, pixels);
}

} // namespace

void toWorkingEncoded(const ColorManager& cm, float* rows, int pixels,
                      int channels) {
    if (!cm.usingIcc()) return;
    convertColorSlices(rows, pixels, channels, [&](float* slice, int count) {
        cm.toLinear(slice, count);
        const size_t n = static_cast<size_t>(count) * channels;
        for (size_t i = 0; i < n; ++i) {
            if (channels == 4 && (i & 3) == 3) continue;
            slice[i] = linearToSrgb(slice[i]);
        }
    });
}

void fromWorkingEncoded(const ColorManager& cm, float* rows, int pixels,
                        int channels) {
    if (!cm.usingIcc()) return;
    convertColorSlices(rows, pixels, channels, [&](float* slice, int count) {
        const size_t n = static_cast<size_t>(count) * channels;
        for (size_t i = 0; i < n; ++i) {
            if (channels == 4 && (i & 3) == 3) continue;
            slice[i] = srgbToLinear(slice[i]);
        }
        cm.fromLinear(slice, count);
    });
}

void quantizeWorkingRow(const float* src, uint16_t* dst, size_t n) {
    for (size_t i = 0; i < n; ++i) dst[i] = quantizeWorkingSample(src[i]);
}

void dequantizeWorkingRow(const uint16_t* src, float* dst, size_t n) {
    for (size_t i = 0; i < n; ++i) dst[i] = dequantizeWorkingSample(src[i]);
}

void legacyWorkingCheckpoint(std::span<float> samples) {
    for (float& s : samples)
        s = dequantizeWorkingSample(quantizeWorkingSample(s));
}

} // namespace grain
