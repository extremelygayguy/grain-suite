// Deterministic coordinate-hash RNG.
//
// Every grain model derives its randomness from hashes of (seed, global pixel
// or cell coordinates, stream id). This makes noise fields pure functions of
// position, so output is identical for any processing tile size — seamless
// out-of-core rendering by construction.
#pragma once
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

// Standard normal from a single 64-bit hash (Box-Muller on the two halves).
inline float gauss(uint64_t h) {
    float u1 = static_cast<float>((h >> 40) + 1) * (1.0f / 16777217.0f);
    float u2 = static_cast<float>((h >> 16) & 0xFFFFFF) * (1.0f / 16777216.0f);
    return std::sqrt(-2.0f * std::log(u1)) *
           std::cos(6.28318530717958647692f * u2);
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
        return std::sqrt(-2.0f * std::log(u1)) *
               std::cos(6.28318530717958647692f * u2);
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
