// Minimal blocked parallel-for over an index range, used by the RIP
// stages (resample, screening, gray conversion) whose rows are
// independent. 0 threads = hardware concurrency.
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <exception>
#include <functional>
#include <mutex>
#include <stop_token>
#include <thread>
#include <vector>

namespace grain {

// The step that constructs and appends one worker jthread to `pool`,
// running `threadFn`. Broken out from runWorkers() below purely as a
// testing seam: a test can pass a launcher that throws on a chosen call
// index to exercise the "std::thread construction itself failed" path
// deterministically, without requiring real OS thread-resource exhaustion.
using WorkerLauncher =
    std::function<void(std::vector<std::jthread>&, std::function<void()>)>;

inline void defaultWorkerLauncher(std::vector<std::jthread>& pool,
                                  std::function<void()> threadFn) {
    pool.emplace_back(std::move(threadFn));
}

// Launches `requested` worker threads all running `worker` (via `launch`,
// defaulted to actually constructing a std::jthread per call), joins every
// started thread — including ones started after a sibling has already
// thrown, or after `launch` itself has failed — and then rethrows the first
// captured exception on the calling thread. There is no partial-success
// path: either every worker completes and this returns normally, or the
// caller gets the original exception, never a silently truncated result.
//
// `worker` receives a std::stop_token so it may check stop_requested() to
// unwind early once a sibling has failed; checking it is optional — join
// and rethrow happen either way.
inline void runWorkersWithLauncher(int requested,
                                   const std::function<void(std::stop_token)>& worker,
                                   const WorkerLauncher& launch) {
    if (requested <= 1) {
        std::stop_source soloSource;
        worker(soloSource.get_token());
        return;
    }

    std::stop_source stopSource;
    std::mutex errMutex;
    std::exception_ptr firstError;
    auto recordError = [&](std::exception_ptr eptr) {
        std::lock_guard<std::mutex> lock(errMutex);
        if (!firstError) {
            firstError = eptr;
            stopSource.request_stop();
        }
    };

    std::vector<std::jthread> pool;
    pool.reserve(static_cast<size_t>(requested));
    for (int i = 0; i < requested; ++i) {
        try {
            launch(pool, [&worker, &recordError, token = stopSource.get_token()] {
                try {
                    worker(token);
                } catch (...) {
                    recordError(std::current_exception());
                }
            });
        } catch (...) {
            // Launching this worker failed (e.g. std::thread construction
            // throwing under real resource exhaustion). Record it and stop
            // launching more; every thread already in `pool` is still
            // joined below via its destructor.
            recordError(std::current_exception());
            break;
        }
    }
    pool.clear(); // joins every started jthread (RAII) before the rethrow.

    if (firstError) std::rethrow_exception(firstError);
}

inline void runWorkers(int requested,
                       const std::function<void(std::stop_token)>& worker) {
    runWorkersWithLauncher(requested, worker, defaultWorkerLauncher);
}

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
    // Chunk boundaries are precomputed exactly as before (thread i gets
    // [i*chunk, min(n, (i+1)*chunk))); only which physical thread ends up
    // running a given chunk is now decided by a shared counter instead of a
    // fixed 1:1 thread-index mapping — that was never an observable
    // guarantee, and every chunk is still processed exactly once when no
    // exception occurs.
    std::atomic<int64_t> nextChunk{0};
    int64_t numChunks = t;
    runWorkers(static_cast<int>(t), [&](std::stop_token st) {
        for (int64_t c = nextChunk.fetch_add(1); c < numChunks;
             c = nextChunk.fetch_add(1)) {
            if (st.stop_requested()) return;
            const int64_t b = c * chunk, e = std::min(n, b + chunk);
            if (b >= e) continue;
            fn(b, e);
        }
    });
}

} // namespace grain
