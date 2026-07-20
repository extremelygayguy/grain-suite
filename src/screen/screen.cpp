#include "screen/screen.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <stdexcept>

#include "core/color.h"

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

std::vector<float> buildBlueNoise() {
    VacState st;
    // ~10% initial minority dots, deterministic.
    const int initial = kN * kN / 10;
    uint64_t seed = 0x5eed1234abcdull;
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

} // namespace

const std::vector<float>& blueNoiseMask() {
    static std::vector<float> mask;
    static std::once_flag once;
    std::call_once(once, [] { mask = buildBlueNoise(); });
    return mask;
}

PlaneScreener::PlaneScreener(int64_t w, int64_t h, const ScreenParams& p,
                             BitPlane& out)
    : w_(w), h_(h), p_(p), out_(out) {
    out_.reset(w, h);
    if (p_.type == ScreenType::ErrorDiffusion) {
        errCur_.assign(static_cast<size_t>(w) + 2, 0.0f);
        errNext_.assign(static_cast<size_t>(w) + 2, 0.0f);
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
    if (p_.type == ScreenType::BlueNoise)
        blueNoiseMask(); // build outside the hot loop
}

float PlaneScreener::coverage(float encodedGray) const {
    float c = 1.0f - srgbToLinear(std::clamp(encodedGray, 0.0f, 1.0f));
    if (!p_.lut.empty()) {
        const float f = c * 255.0f;
        const int i = std::clamp(static_cast<int>(f), 0, 254);
        const float t = f - static_cast<float>(i);
        c = p_.lut[static_cast<size_t>(i)] * (1.0f - t) +
            p_.lut[static_cast<size_t>(i) + 1] * t;
    }
    if (p_.highlightCutoff > 0.0f && c < p_.highlightCutoff) c = 0.0f;
    return c;
}

float PlaneScreener::maskThreshold(int64_t x, int64_t y) const {
    switch (p_.type) {
    case ScreenType::Threshold:
        return p_.threshold;
    case ScreenType::BlueNoise: {
        const std::vector<float>& m = blueNoiseMask();
        return m[static_cast<size_t>(y % kBlueNoiseSize) * kBlueNoiseSize +
                 (x % kBlueNoiseSize)];
    }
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
    case ScreenType::ErrorDiffusion:
        return 0.5f; // unused
    }
    return 0.5f;
}

void PlaneScreener::pushRows(const float* gray, int64_t count) {
    if (y_ + count > h_)
        throw std::runtime_error("PlaneScreener: more rows than the plane");
    for (int64_t r = 0; r < count; ++r, ++y_) {
        const float* row = gray + r * w_;
        if (p_.type == ScreenType::ErrorDiffusion) {
            // Serpentine Floyd–Steinberg on coverage.
            const bool ltr = (y_ % 2) == 0;
            std::fill(errNext_.begin(), errNext_.end(), 0.0f);
            const int64_t x0 = ltr ? 0 : w_ - 1;
            const int64_t dx = ltr ? 1 : -1;
            for (int64_t i = 0, x = x0; i < w_; ++i, x += dx) {
                const float want =
                    coverage(row[x]) + errCur_[static_cast<size_t>(x) + 1];
                const bool inkDot = want >= 0.5f;
                if (inkDot) out_.setInk(x, y_);
                const float e = want - (inkDot ? 1.0f : 0.0f);
                errCur_[static_cast<size_t>(x + dx) + 1] += e * (7.0f / 16.0f);
                errNext_[static_cast<size_t>(x - dx) + 1] += e * (3.0f / 16.0f);
                errNext_[static_cast<size_t>(x) + 1] += e * (5.0f / 16.0f);
                errNext_[static_cast<size_t>(x + dx) + 1] += e * (1.0f / 16.0f);
            }
            std::swap(errCur_, errNext_);
        } else {
            for (int64_t x = 0; x < w_; ++x) {
                if (coverage(row[x]) > maskThreshold(x, y_))
                    out_.setInk(x, y_);
            }
        }
    }
}

} // namespace grain::screen
