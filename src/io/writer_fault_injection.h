#pragma once

#include <atomic>
#include <cstdint>

namespace grain::testing {

enum class WriterFaultPoint : uint32_t {
    TiffFlush = 1u << 0,
    PngFlush = 1u << 1,
    PngClose = 1u << 2,
};

inline std::atomic<uint32_t> writerFaultMask{0};

inline void failNextWriterOperation(WriterFaultPoint point) {
    writerFaultMask.fetch_or(static_cast<uint32_t>(point),
                             std::memory_order_relaxed);
}

inline bool consumeWriterFault(WriterFaultPoint point) {
    const uint32_t bit = static_cast<uint32_t>(point);
    return (writerFaultMask.fetch_and(~bit, std::memory_order_relaxed) & bit) != 0;
}

} // namespace grain::testing
