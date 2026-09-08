#include "tile/layout_optimizer.h"
#include <algorithm>
#include <cmath>

namespace grain::tile {

std::vector<LayoutOption> optimizeLayouts(const PosterSpec& spec,
                                          int64_t srcW, int64_t srcH) {
    const PosterLayout baseline = solveLayout(spec, srcW, srcH);
    const int budget = static_cast<int>(baseline.sheets.size());
    std::vector<LayoutOption> options;
    const auto add = [&](const PosterSpec& candidate, bool current) {
        PosterLayout lo;
        try {
            lo = solveLayout(candidate, srcW, srcH);
        } catch (const std::runtime_error&) {
            return; // e.g. a narrow grid leaves no room for the user's margins
        }
        if (lo.sheets.size() > baseline.sheets.size() ||
            lo.artRect.w < baseline.artRect.w || lo.artRect.h < baseline.artRect.h)
            return;
        for (const auto& option : options)
            if (option.layout.cols == lo.cols && option.layout.rows == lo.rows &&
                option.spec.sheet.landscape == candidate.sheet.landscape)
                return;
        const double paperArea = lo.paperWmm * lo.paperHmm * lo.sheets.size();
        const double use = lo.artWmm * lo.artHmm / paperArea;
        const double scale = std::min(lo.artWmm / baseline.artWmm,
                                       lo.artHmm / baseline.artHmm);
        options.push_back({candidate, std::move(lo), use, scale, current});
    };
    add(spec, true);
    for (bool landscape : {false, true}) {
        PosterSpec candidate = spec;
        candidate.sheet.landscape = landscape;
        if (spec.mode != SizeMode::Grid) {
            add(candidate, false);
            continue;
        }
        for (int cols = 1; cols <= std::min(20, budget); ++cols) {
            for (int rows = 1; rows <= std::min(20, budget / cols); ++rows) {
                candidate.gridCols = cols;
                candidate.gridRows = rows;
                add(candidate, false);
            }
        }
    }
    std::stable_sort(options.begin(), options.end(),
                     [](const LayoutOption& a, const LayoutOption& b) {
        // Quantization gives stable ties without a non-transitive epsilon
        // comparator. Differences below 0.0001 percentage points are ignored.
        const auto ua = std::llround(a.paperUse * 1000000);
        const auto ub = std::llround(b.paperUse * 1000000);
        if (ua != ub) return ua > ub;
        if (a.layout.sheets.size() != b.layout.sheets.size())
            return a.layout.sheets.size() < b.layout.sheets.size();
        return a.current && !b.current;
    });
    return options;
}

} // namespace grain::tile
