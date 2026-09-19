#include "core/numeric_edit.h"

#include <algorithm>
#include <charconv>
#include <cmath>

namespace grain {

namespace {

constexpr int64_t kMax = std::numeric_limits<int64_t>::max();
constexpr int64_t kMin = std::numeric_limits<int64_t>::min();

// Portable checked arithmetic (no compiler builtins: the Windows port
// builds with MSVC too).
bool addOverflows(int64_t a, int64_t b, int64_t& out) {
    if ((b > 0 && a > kMax - b) || (b < 0 && a < kMin - b)) return true;
    out = a + b;
    return false;
}

bool mulOverflows(int64_t a, int64_t b, int64_t& out) {
    if (a == 0 || b == 0) {
        out = 0;
        return false;
    }
    if (a == kMin || b == kMin) return true;
    const int64_t aa = a < 0 ? -a : a, ab = b < 0 ? -b : b;
    if (aa > kMax / ab) return true;
    out = a * b;
    return false;
}

int64_t floorDiv(int64_t a, int64_t b) { // b > 0
    int64_t q = a / b;
    if (a % b != 0 && a < 0) --q;
    return q;
}

int64_t ceilDiv(int64_t a, int64_t b) { // b > 0
    int64_t q = a / b;
    if (a % b != 0 && a > 0) ++q;
    return q;
}

} // namespace

int64_t pow10i(int n) {
    n = std::clamp(n, 0, 15);
    int64_t v = 1;
    for (int i = 0; i < n; ++i) v *= 10;
    return v;
}

std::optional<int64_t> decimalToTicks(std::string_view text, int quantumDecimals,
                                      char decimalSep) {
    if (quantumDecimals < 0 || quantumDecimals > 15) return std::nullopt;
    while (!text.empty() && text.front() == ' ') text.remove_prefix(1);
    while (!text.empty() && text.back() == ' ') text.remove_suffix(1);
    if (text.empty()) return std::nullopt;

    bool negative = false;
    size_t i = 0;
    if (text[i] == '+' || text[i] == '-') {
        negative = text[i] == '-';
        ++i;
    }
    std::string_view intDigits, fracDigits;
    const size_t intStart = i;
    while (i < text.size() && text[i] >= '0' && text[i] <= '9') ++i;
    intDigits = text.substr(intStart, i - intStart);
    if (i < text.size() && text[i] == decimalSep) {
        ++i;
        const size_t fracStart = i;
        while (i < text.size() && text[i] >= '0' && text[i] <= '9') ++i;
        fracDigits = text.substr(fracStart, i - fracStart);
    }
    if (i != text.size()) return std::nullopt; // trailing junk / bad separator
    if (intDigits.empty() && fracDigits.empty()) return std::nullopt;

    const int64_t scale = pow10i(quantumDecimals);
    int64_t whole = 0;
    for (char c : intDigits) {
        int64_t t;
        if (mulOverflows(whole, 10, t) || addOverflows(t, c - '0', whole))
            return std::nullopt;
    }
    int64_t ticks;
    if (mulOverflows(whole, scale, ticks)) return std::nullopt;

    // First `quantumDecimals` fractional digits (zero padded); the next digit
    // alone decides rounding: >= 5 is at/above the half tick -> away from zero.
    int64_t frac = 0;
    for (int k = 0; k < quantumDecimals; ++k) {
        const int d = static_cast<size_t>(k) < fracDigits.size()
                          ? fracDigits[static_cast<size_t>(k)] - '0'
                          : 0;
        frac = frac * 10 + d;
    }
    if (static_cast<size_t>(quantumDecimals) < fracDigits.size() &&
        fracDigits[static_cast<size_t>(quantumDecimals)] >= '5')
        ++frac;
    if (addOverflows(ticks, frac, ticks)) return std::nullopt;
    return negative ? -ticks : ticks;
}

std::optional<int64_t> parseCommittedNumber(std::string_view text,
                                            const ParameterSpec& spec,
                                            char decimalSep) {
    auto t = decimalToTicks(text, spec.quantumDecimals, decimalSep);
    if (!t) return std::nullopt;
    return std::clamp(*t, spec.minTicks(), spec.maxTicks());
}

std::optional<int64_t> snapToTicks(double value, const ParameterSpec& spec) {
    if (!std::isfinite(value)) return std::nullopt;
    if (value <= spec.min) return spec.minTicks();
    if (value >= spec.max) return spec.maxTicks();
    char buf[400]; // fixed notation of a tiny double can be ~330 chars
    auto res = std::to_chars(buf, buf + sizeof(buf), value, std::chars_format::fixed);
    if (res.ec != std::errc{}) return std::nullopt;
    auto t = decimalToTicks(std::string_view(buf, static_cast<size_t>(res.ptr - buf)),
                            spec.quantumDecimals);
    if (!t) return std::nullopt;
    return std::clamp(*t, spec.minTicks(), spec.maxTicks());
}

int64_t nudgeTicks(int64_t current, int direction, bool shift, bool option,
                   const ParameterSpec& spec) {
    const int64_t lo = spec.minTicks(), hi = spec.maxTicks();
    if (direction == 0) return std::clamp(current, lo, hi);

    int64_t step = std::max<int64_t>(spec.baseStepTicks, 1);
    if (shift && !option) {
        if (mulOverflows(step, 10, step)) step = kMax;
    } else if (option && !shift && !spec.isCount()) {
        if (step % 10 == 0) step /= 10; // only when exactly integral
    }

    int64_t target;
    if (direction > 0) {
        const int64_t q = floorDiv(current, step);
        int64_t next;
        if (q == kMax || mulOverflows(q + 1, step, next)) return hi;
        target = next;
    } else {
        const int64_t q = ceilDiv(current, step);
        int64_t prev;
        if (q == kMin || mulOverflows(q - 1, step, prev)) return lo;
        target = prev;
    }
    return std::clamp(target, lo, hi);
}

std::string formatTicks(int64_t ticks, const ParameterSpec& spec, char decimalSep) {
    const bool neg = ticks < 0;
    uint64_t mag = neg ? static_cast<uint64_t>(-(ticks + 1)) + 1u
                       : static_cast<uint64_t>(ticks);
    const uint64_t scale = static_cast<uint64_t>(spec.scale());
    std::string out = std::to_string(mag / scale);
    if (spec.quantumDecimals > 0) {
        std::string frac = std::to_string(mag % scale);
        frac.insert(0, static_cast<size_t>(spec.quantumDecimals) - frac.size(), '0');
        out += decimalSep;
        out += frac;
    }
    return neg ? "-" + out : out;
}

double ticksToValue(int64_t ticks, const ParameterSpec& spec) {
    return static_cast<double>(ticks) / static_cast<double>(spec.scale());
}

bool isOnGrid(double value, const ParameterSpec& spec) {
    if (!std::isfinite(value) || value < spec.min || value > spec.max) return false;
    auto t = snapToTicks(value, spec);
    return t && ticksToValue(*t, spec) == value;
}

std::string formatValue(double value, const ParameterSpec& spec, char decimalSep) {
    if (!std::isfinite(value)) return "nan";
    if (isOnGrid(value, spec)) return formatTicks(*snapToTicks(value, spec), spec, decimalSep);
    char buf[400];
    auto res = std::to_chars(buf, buf + sizeof(buf), value, std::chars_format::fixed);
    if (res.ec != std::errc{}) return "nan";
    std::string s(buf, static_cast<size_t>(res.ptr - buf));
    if (decimalSep != '.') std::replace(s.begin(), s.end(), '.', decimalSep);
    return s;
}

} // namespace grain
