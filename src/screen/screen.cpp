#include "screen/screen.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <stdexcept>

#include "core/parallel.h"
#include "screen/transfer.h"

namespace grain::screen {

namespace {

constexpr double kPi = 3.14159265358979323846;

// --- void-and-cluster blue-noise mask (Ulichney 1993) ------------------
//
// Energy model: toroidal Gaussian (sigma 1.5) truncated at +-6. The mask
// is built once: a relaxed prototype pattern, then three ranking phases
// (drain the minority dots, fill to the prototype level, fill the rest).

constexpr int kN = kBlueNoiseSize;
constexpr int kKernelR = 6;

struct VacState {
    std::vector<uint8_t> on;     // current binary pattern
    std::vector<double> energy;  // Gaussian-filtered pattern
    std::vector<double> kernel;  // (2R+1)^2

    VacState() : on(kN * kN, 0), energy(kN * kN, 0.0) {
        kernel.resize((2 * kKernelR + 1) * (2 * kKernelR + 1));
        const double sigma = 1.5;
        for (int dy = -kKernelR; dy <= kKernelR; ++dy)
            for (int dx = -kKernelR; dx <= kKernelR; ++dx)
                kernel[static_cast<size_t>(dy + kKernelR) * (2 * kKernelR + 1) +
                       (dx + kKernelR)] =
                    std::exp(-(dx * dx + dy * dy) / (2.0 * sigma * sigma));
    }
    void splat(int x, int y, double sign) {
        for (int dy = -kKernelR; dy <= kKernelR; ++dy) {
            const int yy = (y + dy + kN) % kN;
            for (int dx = -kKernelR; dx <= kKernelR; ++dx) {
                const int xx = (x + dx + kN) % kN;
                energy[static_cast<size_t>(yy) * kN + xx] +=
                    sign *
                    kernel[static_cast<size_t>(dy + kKernelR) *
                               (2 * kKernelR + 1) +
                           (dx + kKernelR)];
            }
        }
    }
    void set(int i, bool v) {
        if (on[static_cast<size_t>(i)] == static_cast<uint8_t>(v)) return;
        on[static_cast<size_t>(i)] = static_cast<uint8_t>(v);
        splat(i % kN, i / kN, v ? 1.0 : -1.0);
    }
    // Index of the extreme site: for tightest cluster the ON pixel with max
    // energy; for largest void the OFF pixel with min energy.
    int tightestCluster() const {
        int best = -1;
        double bestE = -1.0;
        for (int i = 0; i < kN * kN; ++i)
            if (on[static_cast<size_t>(i)] &&
                energy[static_cast<size_t>(i)] > bestE) {
                bestE = energy[static_cast<size_t>(i)];
                best = i;
            }
        return best;
    }
    int largestVoid() const {
        int best = -1;
        double bestE = 1e300;
        for (int i = 0; i < kN * kN; ++i)
            if (!on[static_cast<size_t>(i)] &&
                energy[static_cast<size_t>(i)] < bestE) {
                bestE = energy[static_cast<size_t>(i)];
                best = i;
            }
        return best;
    }
};

// Deterministic PRNG for the initial pattern (splitmix64).
uint64_t splitmix(uint64_t& s) {
    uint64_t z = (s += 0x9e3779b97f4a7c15ull);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}

// Stateless 64-bit coordinate hash (splitmix64 finalizer).
uint64_t hashU64(uint64_t x) {
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ull;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebull;
    x ^= x >> 31;
    return x;
}

// Stateless coordinate hash (splitmix64 finalizer) -> [0,1).
float hash01(uint64_t x) {
    return static_cast<float>(hashU64(x) >> 11) *
           (1.0f / 9007199254740992.0f);
}

std::vector<float> buildBlueNoise(uint32_t seedIn) {
    VacState st;
    // ~10% initial minority dots, deterministic.
    const int initial = kN * kN / 10;
    uint64_t seed = 0x5eed1234abcdull ^ (static_cast<uint64_t>(seedIn) *
                                         0x9e3779b97f4a7c15ull);
    int placed = 0;
    while (placed < initial) {
        const int i = static_cast<int>(splitmix(seed) % (kN * kN));
        if (!st.on[static_cast<size_t>(i)]) {
            st.set(i, true);
            ++placed;
        }
    }
    // Relax: move the tightest cluster into the largest void until stable.
    for (int iter = 0; iter < kN * kN; ++iter) {
        const int c = st.tightestCluster();
        st.set(c, false);
        const int v = st.largestVoid();
        st.set(v, true);
        if (v == c) break; // removing it recreated the same site: converged
    }

    std::vector<int> rank(kN * kN, 0);
    // Phase 1: drain the prototype pattern; ranks initial-1 .. 0.
    VacState ph = st;
    for (int r = initial - 1; r >= 0; --r) {
        const int c = ph.tightestCluster();
        ph.set(c, false);
        rank[static_cast<size_t>(c)] = r;
    }
    // Phase 2 + 3: refill from the prototype upward; ranks initial .. N²-1.
    ph = st;
    for (int r = initial; r < kN * kN; ++r) {
        const int v = ph.largestVoid();
        ph.set(v, true);
        rank[static_cast<size_t>(v)] = r;
    }

    std::vector<float> mask(kN * kN);
    for (int i = 0; i < kN * kN; ++i)
        mask[static_cast<size_t>(i)] =
            (static_cast<float>(rank[static_cast<size_t>(i)]) + 0.5f) /
            static_cast<float>(kN * kN);
    return mask;
}

// --- procedural spectral noise (unbounded, coordinate-pure) -------------
//
// Lattice value noise evaluated at arbitrary plane coordinates: hashed
// nodes, smoothstep bilinear blend. No tile, no repeat — the lattice is
// infinite. Pink/brown are fractal sums of octaves of it.

float smoothstep01(float t) { return t * t * (3.0f - 2.0f * t); }

float latticeNode(uint32_t seed, int oct, int64_t lx, int64_t ly) {
    uint64_t h = static_cast<uint64_t>(seed) * 0x9e3779b97f4a7c15ull;
    h ^= static_cast<uint64_t>(lx) * 0xc2b2ae3d27d4eb4full;
    h ^= static_cast<uint64_t>(ly) * 0x165667b19e3779f9ull;
    h ^= static_cast<uint64_t>(oct) * 0x27d4eb2f165667c5ull;
    return hash01(h);
}

float valueNoiseAt(uint32_t seed, int oct, int64_t x, int64_t y,
                   double cell) {
    const double gx = static_cast<double>(x) / cell;
    const double gy = static_cast<double>(y) / cell;
    const int64_t lx = static_cast<int64_t>(std::floor(gx));
    const int64_t ly = static_cast<int64_t>(std::floor(gy));
    const float tx = smoothstep01(static_cast<float>(gx - lx));
    const float ty = smoothstep01(static_cast<float>(gy - ly));
    const float a = latticeNode(seed, oct, lx, ly);
    const float b = latticeNode(seed, oct, lx + 1, ly);
    const float c = latticeNode(seed, oct, lx, ly + 1);
    const float d = latticeNode(seed, oct, lx + 1, ly + 1);
    return (a * (1 - tx) + b * tx) * (1 - ty) +
           (c * (1 - tx) + d * tx) * ty;
}

// Fractal sum from basePx down to 4px cells. Equal octave amplitudes =
// equal energy per octave = 1/f^2 per-bin 2D power ("pink"); halving
// amplitudes toward high frequencies = brown. Result normalized to [0,1].
float fbmAt(uint32_t seed, int64_t x, int64_t y, int basePx, bool brown) {
    float acc = 0.0f, wsum = 0.0f, w = 1.0f;
    int oct = 0;
    for (int cell = basePx; cell >= 4; cell /= 2, ++oct) {
        acc += w * valueNoiseAt(seed, oct, x, y, cell);
        wsum += w;
        if (brown) w *= 0.5f;
    }
    return acc / wsum;
}

// Tone CDF for a procedural noise: its value distribution is not uniform
// (sums of blended uniforms), so thresholding it directly would bend
// tone. Sampling the construction once and using the empirical CDF as
// the threshold equalizes it — same trick as the clustered-dot spot
// function. The distribution is seed-independent (the blue-noise blend
// component is itself uniform, so a plain uniform stands in for it), so
// the table is cached per (type, scale, mix).
std::shared_ptr<const std::vector<float>> noiseCdf(ScreenType type,
                                                   int cellPx, int basePx,
                                                   float blueMix) {
    static std::mutex mu;
    static std::map<uint64_t,
                    std::shared_ptr<const std::vector<float>>> cache;
    const int mixQ = std::clamp(static_cast<int>(blueMix * 64.0f + 0.5f),
                                0, 64);
    const uint64_t key = (static_cast<uint64_t>(type) << 48) |
                         (static_cast<uint64_t>(mixQ) << 40) |
                         (static_cast<uint64_t>(cellPx) << 20) |
                         static_cast<uint64_t>(basePx);
    std::lock_guard<std::mutex> lock(mu);
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;

    constexpr int kBins = 4096;
    constexpr int kSamples = 1 << 20;
    const float mix = static_cast<float>(mixQ) / 64.0f;
    std::vector<int64_t> hist(kBins, 0);
    uint64_t rng = 0xdecaf15c0ffeeull;
    const int64_t range = 1LL << 40; // far larger than any plane
    for (int s = 0; s < kSamples; ++s) {
        const int64_t x = static_cast<int64_t>(splitmix(rng) % range);
        const int64_t y = static_cast<int64_t>(splitmix(rng) % range);
        float v = 0.0f;
        switch (type) {
        case ScreenType::ValueNoise: v = valueNoiseAt(99, 0, x, y, cellPx); break;
        case ScreenType::PinkNoise: v = fbmAt(99, x, y, basePx, false); break;
        case ScreenType::BrownNoise: v = fbmAt(99, x, y, basePx, true); break;
        default: v = 0.5f; break;
        }
        if (mix > 0.0f)
            v = (1.0f - mix) * v +
                mix * hash01(splitmix(rng));
        ++hist[std::clamp(static_cast<int>(v * kBins), 0, kBins - 1)];
    }
    auto cdf = std::make_shared<std::vector<float>>(kBins);
    int64_t acc = 0;
    for (int b = 0; b < kBins; ++b) {
        acc += hist[static_cast<size_t>(b)];
        (*cdf)[static_cast<size_t>(b)] = static_cast<float>(
            (acc - hist[static_cast<size_t>(b)] * 0.5) / kSamples);
    }
    cache[key] = cdf;
    return cdf;
}

} // namespace

std::shared_ptr<const std::vector<float>> blueNoiseMask(uint32_t seed) {
    static std::mutex mu;
    static std::map<uint32_t,
                    std::shared_ptr<const std::vector<float>>> cache;
    std::lock_guard<std::mutex> lock(mu);
    auto it = cache.find(seed);
    if (it != cache.end()) return it->second;
    auto sp = std::make_shared<const std::vector<float>>(
        buildBlueNoise(seed));
    cache[seed] = sp;
    return sp;
}

const std::vector<float>& blueNoiseMask() {
    static std::shared_ptr<const std::vector<float>> mask =
        blueNoiseMask(1);
    return *mask;
}

PlaneScreener::PlaneScreener(int64_t w, int64_t h, const ScreenParams& p,
                             BitPlane& out, int threads)
    : w_(w), h_(h), threads_(threads), p_(p), out_(out) {
    out_.reset(w, h);
    p_.dotSize = std::clamp(p_.dotSize, 1, 16);
    if (p_.type == ScreenType::ErrorDiffusion) {
        // Cell-based: error buffers span cells, not pixels.
        const int64_t cells = (w + p_.dotSize - 1) / p_.dotSize;
        errCur_.assign(static_cast<size_t>(cells) + 2, 0.0f);
        errNext_.assign(static_cast<size_t>(cells) + 2, 0.0f);
        if (p_.dotSize > 1)
            cellRows_.resize(static_cast<size_t>(p_.dotSize) * w);
    }
    if (p_.type == ScreenType::ClusteredDot) {
        const double a = p_.angleDeg * kPi / 180.0;
        cosA_ = std::cos(a);
        sinA_ = std::sin(a);
        cellPx_ = std::max(2.0, static_cast<double>(p_.dpi) /
                                    std::max(1.0f, p_.lpi));
        // Equalize the spot function: histogram it over one cell and use
        // its CDF as the threshold, so coverage c inks exactly fraction c.
        constexpr int kBins = 1024, kSamples = 512;
        std::vector<int64_t> hist(kBins, 0);
        for (int y = 0; y < kSamples; ++y)
            for (int x = 0; x < kSamples; ++x) {
                const double u = (x + 0.5) / kSamples;
                const double v = (y + 0.5) / kSamples;
                const double s = 0.5 + 0.25 * (std::cos(2.0 * kPi * u) +
                                               std::cos(2.0 * kPi * v));
                const int b = std::clamp(static_cast<int>(s * kBins), 0,
                                         kBins - 1);
                ++hist[static_cast<size_t>(b)];
            }
        spotCdf_.resize(kBins);
        int64_t acc = 0;
        const double total = static_cast<double>(kSamples) * kSamples;
        for (int b = 0; b < kBins; ++b) {
            acc += hist[static_cast<size_t>(b)];
            // Mid-bin rank keeps black and white reachable.
            spotCdf_[static_cast<size_t>(b)] = static_cast<float>(
                (acc - hist[static_cast<size_t>(b)] * 0.5) / total);
        }
    }
    if (p_.type == ScreenType::BlueNoise) {
        mask_ = blueNoiseMask(p_.seed); // outside the hot loop
        maskSize_ = kBlueNoiseSize;
    } else if (isMaskScreen(p_.type)) {
        // Procedural spectral noise: dpi-scaled feature sizes so the
        // physical character matches across resolutions.
        // Quantized to the CDF grid so blend and table agree exactly.
        p_.blueMix =
            std::clamp(std::round(p_.blueMix * 64.0f), 0.0f, 64.0f) / 64.0f;
        noiseCellPx_ = std::max(4, 16 * p_.dpi / 600);
        fbmBasePx_ = std::max(16, 256 * p_.dpi / 600);
        if (p_.type != ScreenType::WhiteNoise) {
            noiseCdf_ =
                noiseCdf(p_.type, noiseCellPx_, fbmBasePx_, p_.blueMix);
            if (p_.blueMix > 0.0f) {
                mask_ = blueNoiseMask(p_.seed); // the blend component
                maskSize_ = kBlueNoiseSize;
            }
        }
    }

    // Fold gamma decode + calibration + highlight cutoff into one table:
    // screening reads coverage_[grayByte], nothing else.
    //
    // The size guard is not decoration: the interpolation below reads
    // lut[i+1] with i clamped to 254, so any non-empty LUT shorter than 256
    // entries is a read past the end with no other check anywhere in the
    // tree. See screen/transfer.h for the domain this table lives in.
    validateTransfer(p_.lut);
    for (int v = 0; v < 256; ++v) {
        float c = 1.0f - static_cast<float>(
                             std::pow(v / 255.0, p_.grayGamma));
        if (!p_.lut.empty()) {
            const float f = c * 255.0f;
            const int i = std::clamp(static_cast<int>(f), 0, 254);
            const float t = f - static_cast<float>(i);
            c = p_.lut[static_cast<size_t>(i)] * (1.0f - t) +
                p_.lut[static_cast<size_t>(i) + 1] * t;
        }
        if (p_.highlightCutoff > 0.0f && c < p_.highlightCutoff) c = 0.0f;
        coverage_[v] = c;
    }
}

float PlaneScreener::proceduralThreshold(int64_t x, int64_t y) const {
    float v = 0.5f;
    switch (p_.type) {
    case ScreenType::WhiteNoise:
        // Hash is already uniform: it IS its own threshold.
        return hash01(static_cast<uint64_t>(p_.seed) *
                          0x9e3779b97f4a7c15ull ^
                      static_cast<uint64_t>(x) * 0xc2b2ae3d27d4eb4full ^
                      static_cast<uint64_t>(y) * 0x165667b19e3779f9ull);
    case ScreenType::ValueNoise:
        v = valueNoiseAt(p_.seed, 0, x, y, noiseCellPx_);
        break;
    case ScreenType::PinkNoise:
        v = fbmAt(p_.seed, x, y, fbmBasePx_, false);
        break;
    case ScreenType::BrownNoise:
        v = fbmAt(p_.seed, x, y, fbmBasePx_, true);
        break;
    default:
        break;
    }
    if (p_.blueMix > 0.0f) {
        const float b = sampleMask(x, y);
        v = (1.0f - p_.blueMix) * v + p_.blueMix * b;
    }
    const int bin = std::clamp(static_cast<int>(v * 4096.0f), 0, 4095);
    return (*noiseCdf_)[static_cast<size_t>(bin)];
}

float PlaneScreener::sampleMask(int64_t xs, int64_t ys) const {
    // Compile-time constant (the mask is always kBlueNoiseSize when this
    // runs), so the per-pixel modulos and divisions below strength-reduce to
    // bit ops instead of hardware integer division.
    constexpr int N = kBlueNoiseSize;
    static_assert((N & (N - 1)) == 0, "blue-noise mask size must be 2^k");
    // Tile-local coordinate (floor-mod so negative plane coords tile too).
    auto modN = [](int64_t v) {   // N is constexpr; capturing it is a warning
        int r = static_cast<int>(v % N);
        return r < 0 ? r + N : r;
    };
    int lx = modN(xs), ly = modN(ys);
    const int64_t tx = (xs - lx) / N, ty = (ys - ly) / N;

    // One hash per tile drives a dihedral symmetry + a toroidal offset.
    // Every such transform is a bijection of the tile's cells, so the tile
    // still holds the full threshold permutation (coverage stays exact) and,
    // because the mask is toroidal, each transformed tile is itself valid
    // blue noise; only the global 128-cell periodicity is broken.
    const uint64_t r =
        hashU64(static_cast<uint64_t>(p_.seed) * 0x9e3779b97f4a7c15ull ^
                static_cast<uint64_t>(tx) * 0xc2b2ae3d27d4eb4full ^
                static_cast<uint64_t>(ty) * 0x165667b19e3779f9ull);
    const int sym = static_cast<int>(r & 7u);
    const int M = N - 1;
    if (sym & 1) std::swap(lx, ly);
    if (sym & 2) lx = M - lx;
    if (sym & 4) ly = M - ly;
    lx = (lx + static_cast<int>((r >> 8) % static_cast<uint64_t>(N))) % N;
    ly = (ly + static_cast<int>((r >> 24) % static_cast<uint64_t>(N))) % N;
    return (*mask_)[static_cast<size_t>(ly) * N + lx];
}

float PlaneScreener::maskThreshold(int64_t x, int64_t y) const {
    if (isMaskScreen(p_.type)) {
        const int64_t xs = x / p_.dotSize, ys = y / p_.dotSize;
        if (p_.type == ScreenType::BlueNoise) return sampleMask(xs, ys);
        return proceduralThreshold(xs, ys);
    }
    switch (p_.type) {
    case ScreenType::Threshold:
        return p_.threshold;
    case ScreenType::ClusteredDot: {
        // Continuous spot function on rotated coordinates: round dots
        // growing from cell centers, no threshold matrix needed — a pure
        // function of plane coordinates.
        const double xr = (x * cosA_ + y * sinA_) / cellPx_;
        const double yr = (-x * sinA_ + y * cosA_) / cellPx_;
        const double s =
            0.5 + 0.25 * (std::cos(2.0 * kPi * xr) + std::cos(2.0 * kPi * yr));
        const int b = std::clamp(static_cast<int>(s * 1024.0), 0, 1023);
        return spotCdf_[static_cast<size_t>(b)];
    }
    default:
        return 0.5f; // ED never calls this; mask types handled above
    }
}

void PlaneScreener::edRow(const uint8_t* row) {
    // Serpentine Floyd–Steinberg on coverage, one plane row.
    const bool ltr = (y_ % 2) == 0;
    std::fill(errNext_.begin(), errNext_.end(), 0.0f);
    const int64_t x0 = ltr ? 0 : w_ - 1;
    const int64_t dx = ltr ? 1 : -1;
    for (int64_t i = 0, x = x0; i < w_; ++i, x += dx) {
        const float want =
            coverage_[row[x]] + errCur_[static_cast<size_t>(x) + 1];
        const bool inkDot = want >= 0.5f;
        if (inkDot) out_.setInk(x, y_);
        const float e = want - (inkDot ? 1.0f : 0.0f);
        errCur_[static_cast<size_t>(x + dx) + 1] += e * (7.0f / 16.0f);
        errNext_[static_cast<size_t>(x - dx) + 1] += e * (3.0f / 16.0f);
        errNext_[static_cast<size_t>(x) + 1] += e * (5.0f / 16.0f);
        errNext_[static_cast<size_t>(x + dx) + 1] += e * (1.0f / 16.0f);
    }
    std::swap(errCur_, errNext_);
}

void PlaneScreener::edCellRow(int64_t cellTopY, int rowsInCell) {
    // Same serpentine FS, on dotSize x dotSize superpixel cells: the cell
    // inks all-or-nothing, so the smallest printed cluster is dotSize px.
    const int dot = p_.dotSize;
    const int64_t cells = (w_ + dot - 1) / dot;
    const bool ltr = ((cellTopY / dot) % 2) == 0;
    std::fill(errNext_.begin(), errNext_.end(), 0.0f);
    const int64_t c0 = ltr ? 0 : cells - 1;
    const int64_t dc = ltr ? 1 : -1;
    for (int64_t i = 0, c = c0; i < cells; ++i, c += dc) {
        const int64_t xs = c * dot;
        const int64_t xe = std::min<int64_t>(xs + dot, w_);
        double sum = 0.0;
        int64_t n = 0;
        for (int r = 0; r < rowsInCell; ++r)
            for (int64_t x = xs; x < xe; ++x, ++n)
                sum += coverage_[cellRows_[static_cast<size_t>(r) * w_ + x]];
        const float want = static_cast<float>(sum / static_cast<double>(n)) +
                           errCur_[static_cast<size_t>(c) + 1];
        const bool inkDot = want >= 0.5f;
        if (inkDot)
            for (int r = 0; r < rowsInCell; ++r)
                for (int64_t x = xs; x < xe; ++x)
                    out_.setInk(x, cellTopY + r);
        const float e = want - (inkDot ? 1.0f : 0.0f);
        errCur_[static_cast<size_t>(c + dc) + 1] += e * (7.0f / 16.0f);
        errNext_[static_cast<size_t>(c - dc) + 1] += e * (3.0f / 16.0f);
        errNext_[static_cast<size_t>(c) + 1] += e * (5.0f / 16.0f);
        errNext_[static_cast<size_t>(c + dc) + 1] += e * (1.0f / 16.0f);
    }
    std::swap(errCur_, errNext_);
}

void PlaneScreener::pushRows(const uint8_t* gray, int64_t count) {
    if (y_ + count > h_)
        throw std::runtime_error("PlaneScreener: more rows than the plane");
    if (p_.type == ScreenType::ErrorDiffusion) {
        if (p_.dotSize == 1) {
            for (int64_t r = 0; r < count; ++r, ++y_) edRow(gray + r * w_);
            return;
        }
        for (int64_t r = 0; r < count; ++r, ++y_) {
            std::memcpy(cellRows_.data() + static_cast<size_t>(cellFill_) * w_,
                        gray + r * w_, static_cast<size_t>(w_));
            ++cellFill_;
            if (cellFill_ == p_.dotSize || y_ == h_ - 1) {
                edCellRow(y_ - cellFill_ + 1, cellFill_);
                cellFill_ = 0;
            }
        }
        return;
    }
    // Mask screens are pure functions of plane coordinates: rows are
    // independent and each row owns its bytes in the packed plane.
    const int64_t yBase = y_;
    parallelFor(count, threads_, [this, gray, yBase](int64_t b, int64_t e) {
        for (int64_t r = b; r < e; ++r) {
            const uint8_t* row = gray + r * w_;
            const int64_t y = yBase + r;
            for (int64_t x = 0; x < w_; ++x) {
                if (coverage_[row[x]] > maskThreshold(x, y))
                    out_.setInk(x, y);
            }
        }
    });
    y_ += count;
}

} // namespace grain::screen
