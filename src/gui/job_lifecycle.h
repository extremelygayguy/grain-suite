#pragma once

#include <atomic>
#include <exception>
#include <string>
#include <utility>

namespace grain {

class ScopedJobToken {
public:
    explicit ScopedJobToken(std::atomic<int>& count) : count_(&count) {
        count_->fetch_add(1, std::memory_order_relaxed);
    }
    ScopedJobToken(const ScopedJobToken&) = delete;
    ScopedJobToken& operator=(const ScopedJobToken&) = delete;
    ~ScopedJobToken() {
        if (count_) count_->fetch_sub(1, std::memory_order_relaxed);
    }

private:
    std::atomic<int>* count_;
};

// The outermost boundary of every owned GUI worker.  Neither allocation nor
// render exceptions may escape a std::thread and terminate the process; the
// token is released before any queued UI callback needs to run.
template <class Work, class Error>
void runGuardedGuiJob(std::atomic<int>& count, Work&& work,
                      Error&& reportError) noexcept {
    ScopedJobToken token(count);
    try {
        std::forward<Work>(work)();
    } catch (const std::exception& e) {
        std::forward<Error>(reportError)(std::string(e.what()));
    } catch (...) {
        std::forward<Error>(reportError)(std::string("unknown worker error"));
    }
}

} // namespace grain
