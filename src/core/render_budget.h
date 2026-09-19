// Checked resource arithmetic for render preflight. Pure functions over
// numbers: nothing here allocates image-sized memory or touches a file.
//
// (Named render_budget.h rather than resource_limits.h: that name belongs to
// the option-validation task on another track and its contents differ.)
#pragma once
#include <cstdint>
#include <limits>
#include <stdexcept>

namespace grain {

inline uint64_t budgetMul(uint64_t a, uint64_t b) {
    if (a != 0 && b > std::numeric_limits<uint64_t>::max() / a)
        throw std::overflow_error("render budget arithmetic overflow");
    return a * b;
}

inline uint64_t budgetAdd(uint64_t a, uint64_t b) {
    if (a > std::numeric_limits<uint64_t>::max() - b)
        throw std::overflow_error("render budget arithmetic overflow");
    return a + b;
}

// Cache each scratch RasterStore may keep resident (see raster_store.h).
constexpr uint64_t kScratchStoreCacheBytes = 128ull << 20;

struct StageBudgetShape {
    int64_t width = 0;
    int channels = 3;
    int margin = 0;           // luma/colour context padding per side, px
    int tile = 64;            // band rows == tile width
    int workers = 1;          // concurrent tile workers
    int lumaSlots = 0;        // distinct context planes built per band (0..2)
    int colorSlots = 0;       // of those, planes that also carry RGB
    int scratchStores = 2;    // stores with a resident page cache
    uint64_t modelWorkspacePerWorker = 0;
    uint64_t extraFixedBytes = 0; // e.g. resident state of a global solve
};

// Peak working memory of one stage: band buffer, padded context planes, the
// per-row context read buffer, per-worker tile buffers and model workspace,
// and scratch-store caches. Bytes.
inline uint64_t estimateStageWorkingBytes(const StageBudgetShape& s) {
    const uint64_t f = sizeof(float);
    const uint64_t padW = budgetAdd(static_cast<uint64_t>(s.width), 2ull * s.margin);
    const uint64_t padH = budgetAdd(static_cast<uint64_t>(s.tile), 2ull * s.margin);
    const uint64_t band = budgetMul(budgetMul(static_cast<uint64_t>(s.width), s.tile),
                                    budgetMul(s.channels, f));
    const uint64_t plane = budgetMul(budgetMul(padW, padH), f);
    uint64_t total = band;
    total = budgetAdd(total, budgetMul(plane, static_cast<uint64_t>(s.lumaSlots)));
    total = budgetAdd(total, budgetMul(budgetMul(plane, 3), static_cast<uint64_t>(s.colorSlots)));
    total = budgetAdd(total, budgetMul(budgetMul(padW, s.channels), f));
    const uint64_t tileSq = budgetMul(static_cast<uint64_t>(s.tile), s.tile);
    const uint64_t perWorker = budgetAdd(budgetMul(tileSq, 4 * f), s.modelWorkspacePerWorker);
    total = budgetAdd(total, budgetMul(perWorker, static_cast<uint64_t>(s.workers)));
    total = budgetAdd(total, budgetMul(kScratchStoreCacheBytes,
                                        static_cast<uint64_t>(s.scratchStores)));
    return budgetAdd(total, s.extraFixedBytes);
}

// Bytes of one Float32 scratch store of the given shape.
inline uint64_t scratchStoreBytes(int64_t width, int64_t height, int channels) {
    return budgetMul(budgetMul(static_cast<uint64_t>(width), static_cast<uint64_t>(height)),
                     budgetMul(static_cast<uint64_t>(channels), sizeof(float)));
}

} // namespace grain
