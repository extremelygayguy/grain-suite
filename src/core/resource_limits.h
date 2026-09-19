// Checked arithmetic and option validation shared by the CLI and the I/O
// boundary. Nothing here builds or launches anything: these are pure
// predicates over already-parsed numbers, meant to run *before* a
// destination file is created or a size derived from user input is used to
// size an allocation.
#pragma once
#include <algorithm>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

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

// ---- Context (halo) budgeting -------------------------------------------------
// A model that declares N pixels of context must receive N pixels of context,
// or the render must fail *before* it starts. Nothing below ever shrinks a
// requested halo: when memory is short the only things that may change are
// the band height and the worker count, neither of which affects output.

// Thrown when the context a plan requires cannot be provided: it exceeds the
// configured budget, overflows 64-bit arithmetic, or cannot be represented in
// the models' int plane geometry.
class ContextBudgetError : public std::runtime_error {
public:
    ContextBudgetError(const std::string& message, uint64_t requestedBytes_,
                       uint64_t limitBytes_, int margin_)
        : std::runtime_error(message), requestedBytes(requestedBytes_),
          limitBytes(limitBytes_), margin(margin_) {}
    // Bytes the smallest legal configuration would need; UINT64_MAX when the
    // requirement itself overflows 64 bits or is unrepresentable.
    uint64_t requestedBytes;
    uint64_t limitBytes;
    int margin; // per-side context requested, in pixels
};

// Largest per-side context a model may declare (2^28 px). Far beyond any
// real model; it exists so sums and padded widths of declared margins can
// never overflow the int fields they are stored in.
inline constexpr int kMaxContextMargin = 1 << 28;

// A declared margin must be non-negative (zero is valid: no neighborhood)
// and at most kMaxContextMargin. `what` names the layer for the error.
inline void validateModelMargin(int margin, const std::string& what) {
    if (margin < 0)
        throw std::invalid_argument(what + " declares a negative context margin (" +
                                     std::to_string(margin) + ")");
    if (margin > kMaxContextMargin)
        throw ContextBudgetError(
            what + " declares a context margin of " + std::to_string(margin) +
                " px, beyond the supported maximum " +
                std::to_string(kMaxContextMargin),
            UINT64_MAX, 0, margin);
}

struct ContextPlanRequest {
    int64_t width = 0;
    int channels = 3;
    int margin = 0;        // pass-wide per-side context, pixels
    bool wantColor = false; // a model in the pass reads the padded RGB plane
    int contexts = 1;       // distinct context images alive at once (1 or 2)
    int tile = 64;          // band height == tile width
    int workers = 1;
    bool streamsSource = false;   // pass 0: rolling window over the reader
    bool writesCheckpoint = false; // non-final pass: UNorm16 band buffer
    bool readsCheckpoint = false;  // pass > 0: UNorm16 band read buffer
};

struct ContextPlanBytes {
    uint64_t planes = 0;   // padded luma (+ colour) planes, all contexts
    uint64_t band = 0;     // the running-composite band
    uint64_t window = 0;   // pass-0 rolling source window
    uint64_t transfer = 0; // UNorm16 band buffers and the per-row scratch
    uint64_t workers = 0;  // per-worker grain + luma tile buffers
    uint64_t total = 0;
};

// Checked estimate of one pass's working memory. Throws std::overflow_error
// if any term overflows 64 bits; ContextBudgetError if a dimension cannot be
// held in the int fields of RenderRegion / the pixel-count int the
// colour-boundary helpers take.
inline ContextPlanBytes estimateContextBytes(const ContextPlanRequest& r) {
    const uint64_t W = static_cast<uint64_t>(r.width);
    const uint64_t m = static_cast<uint64_t>(r.margin);
    const uint64_t C = static_cast<uint64_t>(r.channels);
    const uint64_t T = static_cast<uint64_t>(r.tile);

    const uint64_t ps = checkedAdd(W, checkedMul(2, m));    // padded plane width
    const uint64_t prow = checkedAdd(T, checkedMul(2, m));  // padded plane rows
    const uint64_t rowsRead = checkedAdd(T, m);             // first window fill
    if (ps > static_cast<uint64_t>(INT_MAX) ||
        checkedMul(W, rowsRead) > static_cast<uint64_t>(INT_MAX) ||
        checkedMul(W, T) > static_cast<uint64_t>(INT_MAX))
        throw ContextBudgetError(
            "context margin " + std::to_string(r.margin) + " px on a " +
                std::to_string(r.width) +
                " px wide image cannot be represented in the plane geometry",
            UINT64_MAX, 0, r.margin);

    ContextPlanBytes b;
    const uint64_t planeFloatsPerPixel = r.wantColor ? 4 : 1; // luma + RGB
    b.planes = checkedMul(checkedMul(checkedMul(ps, prow), planeFloatsPerPixel * 4),
                          static_cast<uint64_t>(r.contexts));
    b.band = checkedMul(checkedMul(checkedMul(W, T), C), 4);
    if (r.streamsSource)
        b.window = checkedMul(checkedMul(checkedMul(W, rowsRead), C), 4);
    const uint64_t bandU16 = checkedMul(checkedMul(checkedMul(W, T), C), 2);
    if (r.writesCheckpoint) b.transfer = checkedAdd(b.transfer, bandU16);
    if (r.readsCheckpoint) b.transfer = checkedAdd(b.transfer, bandU16);
    b.transfer = checkedAdd(b.transfer, checkedMul(checkedMul(ps, C), 4)); // row scratch
    // grain (RGB) + compact luma tile, per worker.
    b.workers = checkedMul(checkedMul(checkedMul(T, T), 16),
                           static_cast<uint64_t>(r.workers));

    uint64_t t = b.planes;
    t = checkedAdd(t, b.band);
    t = checkedAdd(t, b.window);
    t = checkedAdd(t, b.transfer);
    t = checkedAdd(t, b.workers);
    b.total = t;
    return b;
}

struct ContextGeometry {
    int tile = 64;
    int workers = 1;
    ContextPlanBytes bytes;
};

// Picks the largest band height (then worker count) that fits `limitBytes`,
// never touching the margin. If even the smallest legal band with one worker
// cannot hold the full requested context, throws ContextBudgetError naming
// the bytes that minimum configuration would need.
inline ContextGeometry chooseContextGeometry(ContextPlanRequest req,
                                             int desiredTile, int desiredWorkers,
                                             uint64_t limitBytes) {
    desiredWorkers = std::max(1, desiredWorkers);
    std::vector<int> tiles;
    for (int t = desiredTile; t > kMinPipelineTileSize; t = std::max(kMinPipelineTileSize, t / 2))
        tiles.push_back(t);
    tiles.push_back(kMinPipelineTileSize);
    bool minOverflowed = false;
    ContextPlanBytes minBytes;
    for (size_t i = 0; i < tiles.size(); ++i) {
        for (int workers : {desiredWorkers, 1}) {
            req.tile = tiles[i];
            req.workers = workers;
            try {
                ContextPlanBytes b = estimateContextBytes(req);
                if (b.total <= limitBytes) return ContextGeometry{req.tile, req.workers, b};
                if (i + 1 == tiles.size() && workers == 1) minBytes = b;
            } catch (const std::overflow_error&) {
                if (i + 1 == tiles.size() && workers == 1) minOverflowed = true;
            } catch (const ContextBudgetError&) {
                // Not representable at this band height; a smaller band may be.
                if (i + 1 == tiles.size() && workers == 1) minOverflowed = true;
            }
            if (workers == 1) break;
        }
    }
    const uint64_t requested = minOverflowed ? UINT64_MAX : minBytes.total;
    throw ContextBudgetError(
        "render plan needs " +
            (minOverflowed ? std::string("more than 2^64 (or an unrepresentable number of)") : std::to_string(requested)) +
            " bytes of context at its smallest legal band (context margin " +
            std::to_string(req.margin) + " px, " + std::to_string(req.width) +
            " px wide, " + std::to_string(req.channels) + " channel(s)); the limit is " +
            std::to_string(limitBytes) +
            " bytes. The requested context is never reduced to fit.",
        requested, limitBytes, req.margin);
}

// Peak scratch-file bytes of the render plan's RasterStores: the post-base
// source (Float32) while any later pass still reads it, plus the checkpoint
// being read and the one being written (UNorm16). Estimate only: no limit is
// enforced on it here.
inline uint64_t estimateScratchDiskBytes(int64_t width, int64_t height, int channels,
                                         size_t passes, bool needSourceStore,
                                         size_t lastSourcePass) {
    const uint64_t px = checkedMul(static_cast<uint64_t>(width),
                                   static_cast<uint64_t>(height));
    const uint64_t samples = checkedMul(px, static_cast<uint64_t>(channels));
    const uint64_t f32 = checkedMul(samples, 4), u16 = checkedMul(samples, 2);
    uint64_t peak = 0;
    for (size_t p = 0; p < passes; ++p) {
        uint64_t live = 0;
        if (needSourceStore && p <= lastSourcePass) live = checkedAdd(live, f32);
        if (p > 0) live = checkedAdd(live, u16);          // checkpoint being read
        if (p + 1 < passes) live = checkedAdd(live, u16); // checkpoint being written
        peak = std::max(peak, live);
    }
    return peak;
}

} // namespace grain
