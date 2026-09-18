// Checked arithmetic and option validation shared by the CLI and the I/O
// boundary. Nothing here builds or launches anything: these are pure
// predicates over already-parsed numbers, meant to run *before* a
// destination file is created or a size derived from user input is used to
// size an allocation.
#pragma once
#include <cerrno>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <stdexcept>
#include <string>

#include "core/pipeline.h"
#include "io/image_io.h"

namespace grain {

// ---- Checked arithmetic ---------------------------------------------------
// std::vector::resize()/reserve() takes size_t; multiplying user-derived
// dimensions in size_t/uint64_t can silently wrap on overflow instead of
// throwing bad_alloc. These make the overflow an explicit, early error.

inline uint64_t checkedAdd(uint64_t a, uint64_t b) {
    uint64_t r = a + b;
    if (r < a) throw std::overflow_error("checkedAdd: overflow");
    return r;
}

inline uint64_t checkedMul(uint64_t a, uint64_t b) {
    if (a != 0 && b > std::numeric_limits<uint64_t>::max() / a)
        throw std::overflow_error("checkedMul: overflow");
    return a * b;
}

inline size_t checkedAdd(size_t a, size_t b) {
    return static_cast<size_t>(
        checkedAdd(static_cast<uint64_t>(a), static_cast<uint64_t>(b)));
}

inline size_t checkedMul(size_t a, size_t b) {
    return static_cast<size_t>(
        checkedMul(static_cast<uint64_t>(a), static_cast<uint64_t>(b)));
}

// ---- Strict numeric parsing ------------------------------------------------
// std::stoi/stof/stoll accept trailing garbage ("16junk" -> 16 silently) and
// std::stof happily parses "nan"/"inf" as valid finite-looking floats. CLI
// options must consume the whole token and reject non-finite results
// instead.

inline long long parseStrictInt64(const std::string& s, const char* optName) {
    if (s.empty())
        throw std::invalid_argument(std::string(optName) + ": empty value");
    errno = 0;
    char* end = nullptr;
    long long v = std::strtoll(s.c_str(), &end, 10);
    if (end != s.c_str() + s.size())
        throw std::invalid_argument(std::string(optName) +
                                     ": invalid integer '" + s + "'");
    if (errno == ERANGE)
        throw std::invalid_argument(std::string(optName) +
                                     ": integer out of range '" + s + "'");
    return v;
}

inline int parseStrictInt(const std::string& s, const char* optName) {
    long long v = parseStrictInt64(s, optName);
    if (v < std::numeric_limits<int>::min() || v > std::numeric_limits<int>::max())
        throw std::invalid_argument(std::string(optName) +
                                     ": integer out of range '" + s + "'");
    return static_cast<int>(v);
}

inline float parseStrictFloat(const std::string& s, const char* optName) {
    if (s.empty())
        throw std::invalid_argument(std::string(optName) + ": empty value");
    errno = 0;
    char* end = nullptr;
    double v = std::strtod(s.c_str(), &end);
    if (end != s.c_str() + s.size())
        throw std::invalid_argument(std::string(optName) +
                                     ": invalid number '" + s + "'");
    if (errno == ERANGE)
        throw std::invalid_argument(std::string(optName) +
                                     ": number out of range '" + s + "'");
    if (!std::isfinite(v))
        throw std::invalid_argument(std::string(optName) +
                                     ": must be finite, got '" + s + "'");
    return static_cast<float>(v);
}

// ---- Semantic validation ---------------------------------------------------
// Reject invalid/out-of-domain values outright. None of these silently
// substitute a "close enough" value: a rejected option must never reach an
// allocation or a std::clamp() call whose bounds it could invert.

inline void validateImageShape(int64_t width, int64_t height, int channels) {
    if (width <= 0 || height <= 0)
        throw std::invalid_argument(
            "image dimensions must be positive (got " + std::to_string(width) +
            "x" + std::to_string(height) + ")");
    if (channels != 1 && channels != 3 && channels != 4)
        throw std::invalid_argument("channels must be 1, 3, or 4 (got " +
                                     std::to_string(channels) + ")");
    // Overflow-check the row/plane byte count a writer will need to size a
    // buffer from (width * height * channels * up to 2 bytes/sample), using
    // the same checked arithmetic a caller should use for the allocation
    // itself. This does not allocate anything.
    checkedMul(checkedMul(checkedMul(static_cast<uint64_t>(width),
                                      static_cast<uint64_t>(height)),
                          static_cast<uint64_t>(channels)),
               2u);
}

inline void validateWriterOptions(const WriterOptions& opt) {
    if (opt.bitDepth != 8 && opt.bitDepth != 16)
        throw std::invalid_argument("bit depth must be 8 or 16 (got " +
                                     std::to_string(opt.bitDepth) + ")");
    if (!std::isfinite(opt.dpi) || opt.dpi < 0.0f)
        throw std::invalid_argument("dpi must be finite and non-negative");
    if (opt.compression != "zip" && opt.compression != "lzw" &&
        opt.compression != "none")
        throw std::invalid_argument(
            "compression must be one of zip, lzw, none (got '" +
            opt.compression + "')");
}

// threads==0 means "hardware concurrency" (documented pipeline default);
// anything else must be a positive count under a safe cap. The cap exists
// only to keep a malformed --threads value from being handed to the
// std::vector<std::thread> pool construction in core/parallel.h unchecked;
// it is not a claim about how many threads are actually useful.
inline constexpr int kMaxPipelineThreads = 1024;
inline constexpr int kMinPipelineTileSize = 64;
inline constexpr int kMaxPipelineTileSize = 1024;

inline void validatePipelineOptions(const PipelineOptions& opt) {
    if (opt.threads < 0 || opt.threads > kMaxPipelineThreads)
        throw std::invalid_argument(
            "threads must be 0 (auto) or in [1, " +
            std::to_string(kMaxPipelineThreads) + "] (got " +
            std::to_string(opt.threads) + ")");
    if (opt.tileSize < kMinPipelineTileSize || opt.tileSize > kMaxPipelineTileSize)
        throw std::invalid_argument(
            "tileSize must be in [" + std::to_string(kMinPipelineTileSize) +
            ", " + std::to_string(kMaxPipelineTileSize) + "] (got " +
            std::to_string(opt.tileSize) + ")");
}

} // namespace grain
