// Deterministic coordinate-hash RNG.
//
// Every grain model derives its randomness from hashes of (seed, global pixel
// or cell coordinates, stream id). This makes noise fields pure functions of
// position, so output is identical for any processing tile size — seamless
// out-of-core rendering by construction.
#pragma once
#include <bit>
#include <cstdint>
#include <cmath>

namespace grain {

inline uint64_t splitmix64(uint64_t x) {
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}

inline uint64_t hashCoords(uint64_t seed, int64_t a, int64_t b,
                           uint64_t stream = 0) {
    uint64_t h = splitmix64(seed ^ 0xA0761D6478BD642Full);
    h = splitmix64(h ^ static_cast<uint64_t>(a));
    h = splitmix64(h ^ static_cast<uint64_t>(b));
    h = splitmix64(h ^ stream);
    return h;
}

// Uniform in [0, 1)
inline float u01(uint64_t h) {
    return static_cast<float>(h >> 40) * (1.0f / 16777216.0f);
}

// Inline replacements for the libm calls in Box-Muller, which dominated
// film-grain render time. Both are within ~1e-7 of std::log / std::cos over
// the inputs Box-Muller uses, so grain keeps its statistics and, per seed,
// its look; values are not bit-identical to the libm versions.

// Natural log for a positive, normal float (Box-Muller's u1 is in (0, 1)).
inline float fastLog(float u) {
    uint32_t bits = std::bit_cast<uint32_t>(u);
    int e = static_cast<int>((bits >> 23) & 0xFF) - 127;
    float m = std::bit_cast<float>((bits & 0x007FFFFFu) | 0x3F800000u); // [1, 2)
    if (m > 1.41421356f) {
        m *= 0.5f;
        ++e;
    }
    // log(m) = 2 atanh(s), s = (m-1)/(m+1), |s| <= 0.172 on [sqrt(.5), sqrt(2)].
    const float s = (m - 1.0f) / (m + 1.0f);
    const float s2 = s * s;
    const float p = s2 * (1.0f / 3.0f +
                    s2 * (1.0f / 5.0f + s2 * (1.0f / 7.0f + s2 * (1.0f / 9.0f))));
    return static_cast<float>(e) * 0.693147180559945f + 2.0f * (s + s * p);
}

// cos(2*pi*u) for any finite u.
inline float cos2Pi(float u) {
    float a = std::fabs(u - std::floor(u + 0.5f)); // [0, 0.5]
    float sign = 1.0f;
    if (a > 0.25f) { // cos(2pi a) = -cos(2pi (0.5 - a))
        a = 0.5f - a;
        sign = -1.0f;
    }
    const float x = 6.28318530717958647692f * a; // [0, pi/2]
    const float x2 = x * x;
    const float c =
        1.0f + x2 * (-1.0f / 2.0f + x2 * (1.0f / 24.0f + x2 * (-1.0f / 720.0f +
        x2 * (1.0f / 40320.0f + x2 * (-1.0f / 3628800.0f +
        x2 * (1.0f / 479001600.0f + x2 * (-1.0f / 87178291200.0f)))))));
    return sign * c;
}

// Box-Muller: u1 in (0, 1), u2 in [0, 1).
inline float boxMuller(float u1, float u2) {
    return std::sqrt(-2.0f * fastLog(u1)) * cos2Pi(u2);
}

// Standard normal from a single 64-bit hash (Box-Muller on the two halves).
inline float gauss(uint64_t h) {
    float u1 = static_cast<float>((h >> 40) + 1) * (1.0f / 16777217.0f);
    float u2 = static_cast<float>((h >> 16) & 0xFFFFFF) * (1.0f / 16777216.0f);
    return boxMuller(u1, u2);
}

// Small sequential PRNG for per-cell streams (disc placement etc.).
struct Pcg32 {
    uint64_t state;
    explicit Pcg32(uint64_t seed) : state(splitmix64(seed)) {}
    uint32_t next() {
        state = state * 6364136223846793005ull + 1442695040888963407ull;
        uint32_t xorshifted =
            static_cast<uint32_t>(((state >> 18) ^ state) >> 27);
        uint32_t rot = static_cast<uint32_t>(state >> 59);
        return (xorshifted >> rot) | (xorshifted << ((32u - rot) & 31u));
    }
    float u01() { return static_cast<float>(next() >> 8) * (1.0f / 16777216.0f); }
    float range(float lo, float hi) { return lo + (hi - lo) * u01(); }
    float gauss() {
        float u1 = (static_cast<float>(next() >> 8) + 1.0f) * (1.0f / 16777217.0f);
        float u2 = static_cast<float>(next() >> 8) * (1.0f / 16777216.0f);
        return boxMuller(u1, u2);
    }
};

// Poisson sample (Knuth for small lambda, normal approximation for large).
inline int poisson(Pcg32& rng, float lambda) {
    if (lambda <= 0.0f) return 0;
    if (lambda > 30.0f) {
        float v = lambda + std::sqrt(lambda) * rng.gauss();
        return v < 0.0f ? 0 : static_cast<int>(v + 0.5f);
    }
    float l = std::exp(-lambda);
    int k = 0;
    float p = 1.0f;
    do {
        ++k;
        p *= rng.u01();
    } while (p > l);
    return k - 1;
}

} // namespace grain
