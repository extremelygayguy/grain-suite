// Minimal blocked parallel-for over an index range, used by the RIP
// stages (resample, screening, gray conversion) whose rows are
// independent. 0 threads = hardware concurrency.
#pragma once
#include <algorithm>
#include <cstdint>
#include <functional>
#include <thread>
#include <vector>

namespace grain {

inline void parallelFor(int64_t n, int threads,
                        const std::function<void(int64_t, int64_t)>& fn) {
    if (n <= 0) return;
    int64_t t = threads > 0
                    ? threads
                    : static_cast<int64_t>(std::thread::hardware_concurrency());
    t = std::clamp<int64_t>(t, 1, n);
    if (t == 1) {
        fn(0, n);
        return;
    }
    const int64_t chunk = (n + t - 1) / t;
    std::vector<std::thread> pool;
    pool.reserve(static_cast<size_t>(t));
    for (int64_t i = 0; i < t; ++i) {
        const int64_t b = i * chunk, e = std::min(n, b + chunk);
        if (b >= e) break;
        pool.emplace_back(fn, b, e);
    }
    for (std::thread& th : pool) th.join();
}

} // namespace grain
