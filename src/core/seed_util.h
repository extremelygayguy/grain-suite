// Exact uint64 seed handling shared by the engine loader and the seed editor:
// no double / int narrowing anywhere on the path. Header-only, Qt-free.
#pragma once
#include <charconv>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

namespace grain {

// The seed a layer's "parameters" object yields, read through nlohmann's
// unsigned accessor exactly as the engine does (default 1). The engine
// (core/stack.cpp) and the editor both call this, so what the editor shows
// is by construction what renders.
inline uint64_t paramsSeed(const nlohmann::json& params) {
    return params.value("seed", 1ull);
}

// Strict decimal parse of a whole token in [0, 2^64 - 1]. Rejects empty
// text, signs, fractions, exponents, "nan"/"inf", any trailing junk and
// values above uint64 max; the caller keeps its old seed on nullopt.
inline std::optional<uint64_t> parseSeedText(std::string_view text) {
    while (!text.empty() && text.front() == ' ') text.remove_prefix(1);
    while (!text.empty() && text.back() == ' ') text.remove_suffix(1);
    if (text.empty()) return std::nullopt;
    uint64_t v = 0;
    const char* end = text.data() + text.size();
    auto res = std::from_chars(text.data(), end, v, 10);
    if (res.ec != std::errc{} || res.ptr != end) return std::nullopt;
    return v;
}

inline std::string seedToText(uint64_t seed) { return std::to_string(seed); }

// Saturating step by a signed delta (Up/Down = 1, Shift = 10).
inline uint64_t stepSeed(uint64_t v, int64_t delta) {
    if (delta >= 0) {
        const uint64_t d = static_cast<uint64_t>(delta);
        return d > std::numeric_limits<uint64_t>::max() - v
                   ? std::numeric_limits<uint64_t>::max()
                   : v + d;
    }
    const uint64_t d = static_cast<uint64_t>(-(delta + 1)) + 1; // |delta|, no overflow
    return d > v ? 0 : v - d;
}

// Which layer types actually consume "parameters.seed" (mirrors the models
// core/stack.cpp builds with seedFromJson). Editors must not offer a seed
// for a model that ignores it.
inline bool layerTypeUsesSeed(std::string_view type) {
    return type == "filmGrain" || type == "stochastic" || type == "spectral" ||
           type == "crystal" || type == "pointillist" || type == "inkStipple" ||
           type == "voronoiStipple" || type == "saltPepper";
}

} // namespace grain
