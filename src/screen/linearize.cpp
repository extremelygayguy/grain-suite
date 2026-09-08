#include "screen/linearize.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>

namespace grain::screen {
namespace {

// ---------------------------------------------------------------- helpers

// The sRGB EOTF in double. core/color.h ships the float version the pixel
// pipeline uses; the display model divides by luminance differences that
// can be a few parts in a thousand, so it needs the same curve without the
// float rounding underneath it. Same breakpoints, same constants.
double srgbEotf(double u) {
    u = std::clamp(u, 0.0, 1.0);
    return u <= 0.04045 ? u / 12.92 : std::pow((u + 0.055) / 1.055, 2.4);
}
double srgbEotfInv(double e) {
    e = std::clamp(e, 0.0, 1.0);
    return e <= 0.0031308 ? e * 12.92 : 1.055 * std::pow(e, 1.0 / 2.4) - 0.055;
}

// Are the probe points usable as an interpolation table at all? luminance()
// must be total — it is called from the fit, which has already thrown for
// everything it means to reject — so a malformed table degrades to sRGB
// rather than trapping. valid() is what reports the fault.
bool probesUsable(const DisplayModel& m) {
    const size_t n = m.probeCode.size();
    if (n == 0 || n != m.probeY.size()) return false;
    for (size_t i = 0; i < n; ++i) {
        if (!std::isfinite(m.probeCode[i]) || !std::isfinite(m.probeY[i]))
            return false;
        if (m.probeCode[i] <= 0.0 || m.probeCode[i] >= 255.0) return false;
        if (m.probeY[i] <= 0.0 || m.probeY[i] >= 1.0) return false;
        if (i > 0 && (m.probeCode[i] <= m.probeCode[i - 1] ||
                      m.probeY[i] <= m.probeY[i - 1]))
            return false;
    }
    return true;
}

// Measured encoding, in normalized code u = code/255.
//
// Between the outermost probes the table is read by linear interpolation:
// the observer nulled those points exactly, so anything smoother would put
// the curve somewhere they did not measure. Outside them the sRGB EOTF is
// borrowed for its SHAPE and affinely re-anchored onto (0,0)/(firstProbe)
// and (lastProbe)/(255,1), which is what "sRGB outside their range" has to
// mean if the implicit endpoints are to be honoured without a kink.
double measuredEotf(const DisplayModel& m, double u) {
    const size_t n = m.probeCode.size();
    const double u0 = m.probeCode.front() / 255.0, y0 = m.probeY.front();
    const double u1 = m.probeCode.back() / 255.0, y1 = m.probeY.back();
    if (u <= u0) {
        const double s = srgbEotf(u0);
        return s > 0.0 ? y0 * srgbEotf(u) / s : y0 * (u / std::max(u0, 1e-9));
    }
    if (u >= u1) {
        const double s = srgbEotf(u1);
        const double room = 1.0 - s;
        return room > 0.0 ? y1 + (1.0 - y1) * (srgbEotf(u) - s) / room : 1.0;
    }
    for (size_t i = 1; i < n; ++i) {
        const double a = m.probeCode[i - 1] / 255.0;
        const double b = m.probeCode[i] / 255.0;
        if (u <= b) {
            const double t = (u - a) / std::max(b - a, 1e-12);
            return m.probeY[i - 1] + t * (m.probeY[i] - m.probeY[i - 1]);
        }
    }
    return y1;
}

double measuredEotfInv(const DisplayModel& m, double e) {
    const size_t n = m.probeY.size();
    const double u0 = m.probeCode.front() / 255.0, y0 = m.probeY.front();
    const double u1 = m.probeCode.back() / 255.0, y1 = m.probeY.back();
    if (e <= y0) {
        const double s = srgbEotf(u0);
        return y0 > 0.0 ? srgbEotfInv(e / y0 * s) : 0.0;
    }
    if (e >= y1) {
        const double s = srgbEotf(u1);
        const double room = 1.0 - y1;
        return room > 0.0 ? srgbEotfInv(s + (e - y1) / room * (1.0 - s)) : 1.0;
    }
    for (size_t i = 1; i < n; ++i) {
        if (e <= m.probeY[i]) {
            const double ya = m.probeY[i - 1], yb = m.probeY[i];
            const double t = (e - ya) / std::max(yb - ya, 1e-12);
            return m.probeCode[i - 1] / 255.0 +
                   t * (m.probeCode[i] - m.probeCode[i - 1]) / 255.0;
        }
    }
    return u1;
}

double eotf(const DisplayModel& m, double u) {
    switch (m.encoding) {
    case DisplayEncoding::PurePower:
        return std::pow(std::clamp(u, 0.0, 1.0),
                        std::clamp(m.gamma, 1.0, 3.0));
    case DisplayEncoding::Measured:
        if (probesUsable(m)) return measuredEotf(m, std::clamp(u, 0.0, 1.0));
        return srgbEotf(u);
    case DisplayEncoding::Srgb:
    default:
        return srgbEotf(u);
    }
}

double eotfInv(const DisplayModel& m, double e) {
    switch (m.encoding) {
    case DisplayEncoding::PurePower:
        return std::pow(std::clamp(e, 0.0, 1.0),
                        1.0 / std::clamp(m.gamma, 1.0, 3.0));
    case DisplayEncoding::Measured:
        if (probesUsable(m))
            return measuredEotfInv(m, std::clamp(e, 0.0, 1.0));
        return srgbEotfInv(e);
    case DisplayEncoding::Srgb:
    default:
        return srgbEotfInv(e);
    }
}

// d L* / d Y at a relative luminance. The shadow branch is the linear part
// of the CIE definition, where the slope is constant and steep — which is
// exactly why a shadow patch dominates sigmaLstar.
double dLstarDy(double y) {
    y = std::clamp(y, 0.0, 1.0);
    constexpr double kEps = 216.0 / 24389.0;
    constexpr double kKappa = 24389.0 / 27.0;
    if (y <= kEps) return kKappa;
    return (116.0 / 3.0) * std::pow(y, -2.0 / 3.0);
}

// "1.2%" — these strings land in Qt labels, not in the sheet's bitmap font,
// so the '%' glyph is available here (contract decision 8 is about kFont).
std::string pct(double v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.1f%%", v * 100.0);
    return std::string(buf);
}

// One patch reduced to a value and a 1-sigma, before endpoint normalization.
struct Settle {
    bool have = false;
    double v = 0.0;
    double sigma = 0.0;
};

Settle settleOf(const PatchMeasurement& p, double defaultSigma) {
    // -1 is the sentinel for "not taken"; 0 is a legal AreaMix value, so the
    // test has to be on the sentinel and not on falsiness.
    const bool haveA = p.matchAsc >= 0.0;
    const bool haveD = p.matchDesc >= 0.0;
    Settle s;
    if (!haveA && !haveD) return s;
    s.have = true;
    if (haveA && haveD) {
        s.v = 0.5 * (p.matchAsc + p.matchDesc);
        s.sigma = std::abs(p.matchAsc - p.matchDesc) * 0.5;
    } else {
        s.v = haveA ? p.matchAsc : p.matchDesc;
        s.sigma = defaultSigma;
    }
    // Never zero-divide: two identical settles are luck, not infinite
    // precision, and an infinite weight would silence every other patch.
    s.sigma = std::max(s.sigma, 1e-4);
    return s;
}

// First usable patch at an endpoint coverage. Sheets carry two paper cells
// (that is what whiteUniformityLstar measures), so "the" white patch is the
// first one the observer actually left a settle on; if none of them is
// usable the round has no scale and N0 throws.
int findEndpoint(const CalRound& r, bool white) {
    for (size_t i = 0; i < r.patches.size(); ++i) {
        const PatchMeasurement& p = r.patches[i];
        const bool atEnd = white ? (p.coverage <= 1e-9)
                                 : (p.coverage >= 1.0 - 1e-9);
        if (!atEnd || p.skipped) continue;
        if (settleOf(p, r.defaultSigma).have) return static_cast<int>(i);
    }
    return -1;
}

// The thresholds are pinned to DELIVERED ACCURACY, not to an idea of how
// steady a hand the observer ought to have. Sweeping the synthetic printer
// over observer precisions gives the relationship that actually matters —
// eye precision in, worst LUT error out:
//
//   sigmaL* ~0.5  ->  LUT error 0.004          (better than the screen can
//                                               address; nothing to gain)
//   sigmaL* ~2.2  ->  0.018 single round, 0.012 pooled over five
//   sigmaL* ~5.5  ->  0.046 single round, 0.036 pooled
//
// An uncorrected laser sits around 0.11 off linear, so even the sloppiest
// column there is a fourfold improvement — which is why the bar for USABLE
// is generous and only genuine noise earns a REDO. Two settles disagreeing
// by 2-3 dL* is ordinary human performance at this task, so the first cut's
// 1.5/3.0 split called a perfectly good round REDO; that is the same class
// of false alarm as counting chance inversions, and it teaches the user to
// distrust the verdict. whiteUniformity carries the noise of TWO
// independent matches (~1.4x sigmaL*), so it cannot be held to a tighter
// bar than the observer's own precision, and duplicate pairs likewise.
const char* verdictFor(const RoundQuality& q) {
    if (q.sigmaLstar <= 2.5 && q.duplicateLstar <= 3.5 &&
        q.whiteUniformityLstar <= 2.5 && q.inversions == 0)
        return "GOOD";
    if (q.sigmaLstar <= 5.0 && q.duplicateLstar <= 7.0 &&
        q.whiteUniformityLstar <= 5.0 && q.inversions <= 1)
        return "USABLE";
    return "REDO";
}

// The per-round half of F8. Kept here rather than inline in fitTransfer so a
// round normalized on its own (the wizard's live quality readout) carries
// the same sentences the fit would have given it.
// Thresholds track verdictFor's USABLE bar, so a note appears exactly when
// the figure it describes is what cost the round its GOOD rating — a note
// that fires on an ordinary round is noise the user learns to scroll past.
void appendRoundNotes(RoundQuality& q) {
    if (q.sigmaLstar >= 5.0)
        q.notes.push_back("Repeated matches differ. Review the matches.");
    if (q.duplicateLstar >= 7.0)
        q.notes.push_back("Repeat patches disagree.");
    if (q.whiteUniformityLstar >= 5.0)
        q.notes.push_back("The sheet is unevenly lit.");
    if (q.whiteClipped || q.blackFloored)
        q.notes.push_back("An endpoint hit the adjustment limit.");
}

} // namespace

// ---------------------------------------------------------------- matching

const char* matchModeName(MatchMode m) {
    return m == MatchMode::FlatGray ? "flatGray" : "areaMix";
}

MatchMode matchModeFromName(const std::string& s) {
    if (s == "areaMix") return MatchMode::AreaMix;
    if (s == "flatGray") return MatchMode::FlatGray;
    throw std::runtime_error("unrecognised match mode \"" + s +
                             "\"; expected \"areaMix\" or \"flatGray\"");
}

double DisplayModel::luminance(double code) const {
    const double u = std::clamp(code, 0.0, 255.0) / 255.0;
    const double e = std::clamp(eotf(*this, u), 0.0, 1.0);
    const double f = std::clamp(flare, 0.0, 1.0);
    return (e + f) / (1.0 + f);
}

double DisplayModel::codeFor(double y) const {
    const double f = std::clamp(flare, 0.0, 1.0);
    const double e = std::clamp(y * (1.0 + f) - f, 0.0, 1.0);
    return std::clamp(eotfInv(*this, e) * 255.0, 0.0, 255.0);
}

bool DisplayModel::valid(std::string* why) const {
    const auto fail = [why](const std::string& m) {
        if (why) *why = m;
        return false;
    };
    if (!std::isfinite(flare) || flare < 0.0 || flare > 0.5)
        return fail("the display flare fraction must be between 0 and 0.5");

    if (encoding == DisplayEncoding::PurePower) {
        if (!std::isfinite(gamma) || gamma < 1.6 || gamma > 2.8)
            return fail("a display gamma of " + std::to_string(gamma) +
                        " is outside the plausible range 1.6 to 2.8");
    }
    if (encoding == DisplayEncoding::Measured) {
        const size_t n = probeCode.size();
        if (n != probeY.size())
            return fail("the display probe table needs one code per "
                        "luminance");
        if (n < 1 || n > 8)
            return fail("the display probe table needs between 1 and 8 "
                        "points");
        for (size_t i = 0; i < n; ++i) {
            if (!std::isfinite(probeCode[i]) || !std::isfinite(probeY[i]))
                return fail("a display probe point is not a finite number");
            if (probeCode[i] <= 0.0 || probeCode[i] >= 255.0 ||
                probeY[i] <= 0.0 || probeY[i] >= 1.0)
                return fail("display probe points must lie strictly between "
                            "black and white; (0,0) and (255,1) are implicit");
            if (i > 0 && (probeCode[i] <= probeCode[i - 1] ||
                          probeY[i] <= probeY[i - 1]))
                return fail("display probe points must ascend in both code "
                            "and luminance");
            // The effective gamma each probe implies on its own. A panel
            // this far from a display curve means the observer nulled the
            // wrong thing, not that the panel is exotic.
            const double u = probeCode[i] / 255.0;
            const double g = std::log(probeY[i]) / std::log(u);
            if (!std::isfinite(g) || g < 1.6 || g > 2.8)
                return fail("display probe at code " +
                            std::to_string(probeCode[i]) +
                            " implies a gamma of " + std::to_string(g) +
                            ", outside the plausible range 1.6 to 2.8");
        }
    }
    if (why) why->clear();
    return true;
}

// ------------------------------------------------------------- primitives

double lstar(double y) {
    y = std::clamp(y, 0.0, 1.0);
    constexpr double kEps = 216.0 / 24389.0;
    constexpr double kKappa = 24389.0 / 27.0;
    return y > kEps ? 116.0 * std::cbrt(y) - 16.0 : kKappa * y;
}

double lstarInv(double l) {
    constexpr double kKappa = 24389.0 / 27.0;
    if (l <= 0.0) return 0.0;
    if (l <= 8.0) return l / kKappa;
    const double t = (l + 16.0) / 116.0;
    return std::clamp(t * t * t, 0.0, 1.0);
}

std::vector<double> pavaWeighted(const std::vector<double>& y,
                                 const std::vector<double>& w,
                                 std::vector<int>* blockStart) {
    if (y.size() != w.size())
        throw std::runtime_error("the isotonic fit needs one weight per "
                                 "measured value");
    const size_t n = y.size();
    std::vector<double> val, wt;
    std::vector<int> start, len;
    val.reserve(n);
    wt.reserve(n);
    start.reserve(n);
    len.reserve(n);

    for (size_t i = 0; i < n; ++i) {
        double wi = w[i];
        // A zero or non-finite weight would make the merged mean NaN and
        // poison every block below it; treat it as "present but ignorable".
        if (!std::isfinite(wi) || wi <= 0.0) wi = 1e-12;
        val.push_back(y[i]);
        wt.push_back(wi);
        start.push_back(static_cast<int>(i));
        len.push_back(1);
        // STRICT: exact ties keep their block structure. Their pooled value
        // is identical either way, so merging them would only erase the
        // block boundary a caller may want to see.
        while (val.size() >= 2 && val[val.size() - 1] < val[val.size() - 2]) {
            const size_t j = val.size() - 1;
            const double sw = wt[j - 1] + wt[j];
            val[j - 1] = (val[j - 1] * wt[j - 1] + val[j] * wt[j]) / sw;
            wt[j - 1] = sw;
            len[j - 1] += len[j];
            val.pop_back();
            wt.pop_back();
            start.pop_back();
            len.pop_back();
        }
    }

    std::vector<double> out(n);
    size_t k = 0;
    for (size_t b = 0; b < val.size(); ++b)
        for (int t = 0; t < len[b]; ++t) out[k++] = val[b];
    if (blockStart) *blockStart = start;
    return out;
}

void repairStrictIncrease(const std::vector<double>& x,
                          std::vector<double>& y, double minSlope) {
    if (x.size() != y.size())
        throw std::runtime_error("the isotonic repair needs one device "
                                 "coverage per fitted value");
    const size_t n = y.size();
    if (n < 2) return;
    for (size_t i = 1; i < n; ++i) {
        const double floorV = y[i - 1] + minSlope * (x[i] - x[i - 1]);
        if (y[i] < floorV) y[i] = floorV;
    }
    const double lo = y.front();
    const double span = y.back() - lo;
    if (!(span > 0.0))
        throw std::runtime_error(
            "the measured response is completely flat: no patch on the "
            "sheet printed differently from any other");
    for (double& v : y) v = (v - lo) / span;
    // Remove the division's dust; the two ends are invariants, not results.
    y.front() = 0.0;
    y.back() = 1.0;
}

std::vector<float> invertMonotone(const std::vector<double>& dense) {
    const long N = static_cast<long>(dense.size());
    if (N < 2)
        throw std::runtime_error("the fitted response needs at least two "
                                 "samples before it can be inverted");
    std::vector<float> lut(static_cast<size_t>(kTransferSize));
    for (int k = 0; k < kTransferSize; ++k) {
        const double t = static_cast<double>(k) / 255.0;
        // lower_bound, minus one, is the SMALLEST cell whose left edge is
        // still below the target: on a plateau that asks the printer for the
        // least device coverage reaching the tone, never a point stranded in
        // the middle of the flat where the extra ink buys nothing.
        long j = (std::lower_bound(dense.begin(), dense.end(), t) -
                  dense.begin()) -
                 1;
        j = std::clamp<long>(j, 0, N - 2);
        const double span = dense[static_cast<size_t>(j) + 1] -
                            dense[static_cast<size_t>(j)];
        const double frac =
            span > 0.0 ? (t - dense[static_cast<size_t>(j)]) / span : 0.0;
        lut[static_cast<size_t>(k)] = static_cast<float>(std::clamp(
            (static_cast<double>(j) + frac) / static_cast<double>(N - 1), 0.0,
            1.0));
    }
    // Pins [0]=0 and [255]=1 and re-runs the monotone sweep; this is what
    // makes the documented endpoints a postcondition rather than a hope.
    sanitizeTransfer(lut);
    return lut;
}

std::vector<float> composeTransfer(const std::vector<float>& tPrev,
                                   const std::vector<double>& mNewInv) {
    validateTransfer(tPrev);
    if (mNewInv.size() != static_cast<size_t>(kTransferSize))
        throw std::runtime_error("the inverse match curve must have 256 "
                                 "entries");
    std::vector<float> out(static_cast<size_t>(kTransferSize));
    for (int k = 0; k < kTransferSize; ++k)
        out[static_cast<size_t>(k)] =
            applyTransfer(tPrev, static_cast<float>(mNewInv[
                static_cast<size_t>(k)]));
    sanitizeTransfer(out);
    return out;
}

// ------------------------------------------------------------ normalizeRound

RoundSamples normalizeRound(const CalRound& r, double recencyWeight,
                            const FitOptions& opt) {
    // N0 -- VALIDATE ------------------------------------------------------
    if (r.lutBefore.size() != static_cast<size_t>(kTransferSize))
        throw std::runtime_error(
            "this calibration round did not record the 256-entry transfer "
            "LUT that was in force when its sheet printed, so its patches "
            "cannot be placed in device coverage");

    const int wIdx = findEndpoint(r, true);
    const int bIdx = findEndpoint(r, false);
    if (wIdx < 0 || bIdx < 0)
        throw std::runtime_error(
            "the paper-white and solid-black patches must both be matched: "
            "they set the scale for every other patch on the sheet");

    // N1 -- RAW VALUE AND SIGMA, PER PATCH --------------------------------
    const size_t np = r.patches.size();
    std::vector<Settle> raw(np);
    for (size_t i = 0; i < np; ++i)
        raw[i] = settleOf(r.patches[i], r.defaultSigma);

    // SHRINK EACH PATCH'S SIGMA TOWARD THE ROUND'S POOLED SIGMA.
    //
    // |asc - desc| / 2 is the right SCALE for the standard error of a
    // two-settle mean (E[(a-b)^2] = 2s^2, so var of the mean is
    // E[(a-b)^2]/4), but it is a one-degree-of-freedom estimate and its own
    // variance is enormous: two settles that happen to land on the same
    // value imply sigma ~ 0, and since the fit weight is 1/sigma^2 that one
    // lucky patch would then outvote every other patch on the sheet. That
    // is not a hypothetical — it is the dominant way observer noise reaches
    // the LUT, because the luckiest patch wins wherever it sits.
    //
    // The observer, display and lighting are shared across the sheet, so
    // the patches' true precisions are similar and the pooled estimate over
    // ~20 cells is far more trustworthy than any single pair. Averaging the
    // two in quadrature keeps the genuine tonal asymmetry (highlight
    // matches really are less precise) while removing the lucky-patch
    // blowup, and the floor caps any single patch's influence outright.
    {
        double acc = 0.0;
        int n = 0;
        for (size_t i = 0; i < np; ++i)
            if (raw[i].have && !r.patches[i].skipped) {
                acc += raw[i].sigma * raw[i].sigma;
                ++n;
            }
        if (n >= 3) {
            const double pooled2 = acc / static_cast<double>(n);
            const double floor2 = 0.16 * pooled2; // sigma >= 0.4 * pooled
            for (size_t i = 0; i < np; ++i) {
                if (!raw[i].have) continue;
                const double s2 =
                    std::max(0.5 * raw[i].sigma * raw[i].sigma + 0.5 * pooled2,
                             floor2);
                raw[i].sigma = std::sqrt(s2);
            }
        }
    }

    const Settle& sw = raw[static_cast<size_t>(wIdx)];
    const Settle& sb = raw[static_cast<size_t>(bIdx)];

    // N2 -- ENDPOINT NORMALIZATION -> mu, sigmaMu -------------------------
    // Both branches divide by the span the observer themself established on
    // this sheet, so every affine display error leaves the arithmetic here.
    std::vector<double> mu(np, 0.0), sigMu(np, 0.0);
    double span = 0.0;
    const bool areaMix = (r.mode == MatchMode::AreaMix);

    if (areaMix) {
        const double aw = sw.v, ab = sb.v;
        span = ab - aw;
        if (span < opt.minAreaSpan)
            throw std::runtime_error(
                "paper white and solid black were matched to nearly the "
                "same screen pattern; the room is too bright or the display "
                "too dim");
        for (size_t i = 0; i < np; ++i) {
            if (!raw[i].have) continue;
            // mu is AFFINE in the adjustment value, so NO display model is
            // consulted and no error propagation is needed. The observer
            // nulls in L*-uniform steps, so raw sigma already carries the
            // real highlight/shadow precision asymmetry empirically.
            mu[i] = std::clamp((raw[i].v - aw) / span, 0.0, 1.0);
            sigMu[i] = raw[i].sigma / span;
        }
    } else {
        const DisplayModel& dm = r.display;
        const double yw = dm.luminance(sw.v), yb = dm.luminance(sb.v);
        span = yw - yb;
        if (span < opt.minLumSpanFrac * yw)
            throw std::runtime_error(
                "paper white and solid black were matched to nearly the "
                "same screen pattern; the room is too bright or the display "
                "too dim");
        for (size_t i = 0; i < np; ++i) {
            if (!raw[i].have) continue;
            const double yk = dm.luminance(raw[i].v);
            const double nk = std::clamp((yk - yb) / span, 0.0, 1.0);
            mu[i] = 1.0 - nk;
            // |d luminance / d code| by central difference, clamped to the
            // code range so the two endpoint codes stay differentiable.
            const double lo = std::clamp(raw[i].v - 0.5, 0.0, 255.0);
            const double hi = std::clamp(raw[i].v + 0.5, 0.0, 255.0);
            const double h = hi - lo;
            const double dYdc =
                h > 0.0 ? std::abs(dm.luminance(hi) - dm.luminance(lo)) / h
                        : 0.0;
            sigMu[i] = raw[i].sigma * dYdc / span;
        }
    }
    // mu_w == 0 and mu_b == 1 EXACTLY by construction (the numerators are
    // literally zero and the whole span). Written out anyway, because the
    // F2 endpoint lemma rests on it and a reader should not have to
    // re-derive it from the loop above.
    mu[static_cast<size_t>(wIdx)] = 0.0;
    mu[static_cast<size_t>(bIdx)] = 1.0;
    for (size_t i = 0; i < np; ++i) {
        // A degenerate flat spot in the display model can hand back a zero
        // sigma in FlatGray mode; an infinite weight there would let one
        // patch overrule the sheet.
        if (!std::isfinite(sigMu[i]) || sigMu[i] <= 0.0) sigMu[i] = 1e-6;
    }

    RoundSamples out;
    RoundQuality& q = out.q;
    q.whiteMatch = sw.v;
    q.blackMatch = sb.v;
    q.endpointSpan = span;
    q.whiteClipped = areaMix ? (sw.v <= 0.01) : (sw.v >= 250.0);
    q.blackFloored = areaMix ? (sb.v >= 0.99) : (sb.v <= 5.0);

    // N4/N5/N6 -- RE-ANCHOR, WEIGHT, EMIT ---------------------------------
    for (size_t i = 0; i < np; ++i) {
        const PatchMeasurement& p = r.patches[i];
        if (p.skipped || !raw[i].have) continue;
        RoundSample s;
        s.roundIndex = r.index;
        s.patchIndex = p.index;
        s.c = p.coverage;
        // Bit-identical to what PlaneScreener actually did when this sheet
        // printed. For round 0 lutBefore is the explicit identity and the
        // cutoff is 0, so d == coverage.
        s.d = static_cast<double>(
            deviceCoverage(r.lutBefore, static_cast<float>(p.coverage),
                           r.cutoffBefore));
        s.mu = mu[i];
        s.sigmaMu = sigMu[i];
        s.weight = recencyWeight / (s.sigmaMu * s.sigmaMu);
        // recencyLambda == 0 zeroes every round but the newest; a literal
        // zero weight would divide by zero when the pool takes its mean.
        if (!std::isfinite(s.weight) || s.weight <= 0.0) s.weight = 1e-12;
        out.s.push_back(s);
    }
    std::stable_sort(out.s.begin(), out.s.end(),
                     [](const RoundSample& a, const RoundSample& b) {
                         return a.d < b.d;
                     });

    // N3 -- QUALITY FIGURES (all free, all reported) -----------------------
    double sig2 = 0.0, res2 = 0.0;
    for (const RoundSample& s : out.s) {
        // Normalized luminance is 1 - mu in both modes (paper = 1, toner =
        // 0), and sigmaMu is its 1-sigma, so one expression serves both.
        const double dl = dLstarDy(1.0 - s.mu) * s.sigmaMu;
        sig2 += dl * dl;
        const double e = std::abs(s.mu - s.c);
        res2 += e * e;
        q.residualMax = std::max(q.residualMax, e);
    }
    const double n = static_cast<double>(out.s.size());
    if (n > 0.0) {
        q.sigmaLstar = std::sqrt(sig2 / n);
        q.residualRms = std::sqrt(res2 / n);
    }

    // Hidden duplicates: two cells that carry the same gray but sit in
    // different places on the sheet. Their disagreement is the only figure
    // that catches an illumination gradient the endpoints cannot.
    double dup2 = 0.0;
    int dupN = 0;
    for (size_t i = 0; i < np; ++i) {
        const PatchMeasurement& p = r.patches[i];
        if (p.duplicateOf < 0 || p.skipped || !raw[i].have) continue;
        for (size_t j = 0; j < np; ++j) {
            if (r.patches[j].index != p.duplicateOf) continue;
            if (r.patches[j].skipped || !raw[j].have) break;
            const double d = lstar(1.0 - mu[i]) - lstar(1.0 - mu[j]);
            dup2 += d * d;
            ++dupN;
            break;
        }
    }
    if (dupN > 0) q.duplicateLstar = std::sqrt(dup2 / dupN);

    // The two paper cells, in sheet order.
    int w1 = -1, w2 = -1;
    for (size_t i = 0; i < np; ++i) {
        if (r.patches[i].coverage > 1e-9 || r.patches[i].skipped ||
            !raw[i].have)
            continue;
        if (w1 < 0) {
            w1 = static_cast<int>(i);
        } else {
            w2 = static_cast<int>(i);
            break;
        }
    }
    if (w1 >= 0 && w2 >= 0)
        q.whiteUniformityLstar =
            std::abs(lstar(1.0 - mu[static_cast<size_t>(w1)]) -
                     lstar(1.0 - mu[static_cast<size_t>(w2)]));

    // A fall bigger than the pair's own noise is a real inversion, not a
    // wobble; the larger of the two sigmas is the conservative bar.
    //
    // The absolute floor is what stops this becoming a false alarm. An
    // UNCORRECTED printer compresses its shadows hard, so the top rungs of
    // the ladder (0.90, 0.95, 1.00) land within a whisker of each other in
    // mu, and a chance pair-swap there is a property of the printer rather
    // than a failure of the observer. PAVA repairs such a swap exactly and
    // it costs the fit nothing, so counting it would only tell the user to
    // reprint a round that was fine — the sweep showed even a very precise
    // observer tripping REDO on round 1 for this reason alone. A swap that
    // clears BOTH the noise bar and 0.02 in mu is a different animal: that
    // is the signature of two patches actually being matched to the wrong
    // cells, which is worth stopping for.
    for (size_t i = 1; i < out.s.size(); ++i) {
        const double bar =
            2.0 * std::max(out.s[i - 1].sigmaMu, out.s[i].sigmaMu);
        const double fall = out.s[i - 1].mu - out.s[i].mu;
        if (fall > bar && fall > 0.02) ++q.inversions;
    }

    appendRoundNotes(q);
    q.verdict = verdictFor(q);
    return out;
}

namespace {

// Tricube kernel, the LOESS standard: smooth at the centre, and reaching
// zero WITH zero derivative at the edge, so a sample does not pop in and out
// of a knot's window as the window slides.
double tricube(double u) {
    u = std::abs(u);
    if (u >= 1.0) return 0.0;
    const double t = 1.0 - u * u * u;
    return t * t * t;
}

// Weighted local-linear regression of the pooled cloud onto a thinned knot
// grid — the stage that makes printing a second sheet worth anything.
//
// Without it the fit INTERPOLATES every pooled point, and pooling then makes
// the answer worse, not better: one round contributes ~16 noisy knots, five
// rounds contribute ~80 densely spaced noisy knots, and since each round's
// rungs land at device coverages the others did not, adjacent knots end up a
// few thousandths apart in d while still carrying the full independent
// vertical noise. The interpolant becomes a staircase whose local slope is
// dominated by noise, and inverting it amplifies exactly that. Measured on
// the synthetic sweep: pooling 1 -> 5 rounds moved the LUT error the wrong
// way, 0.017 -> 0.029.
//
// Regressing instead of interpolating turns the extra rounds back into what
// they physically are — repeat measurements of one curve. The bandwidth is
// FIXED rather than a span fraction, which is the whole point: more rounds
// put more samples inside the same window, so the averaging deepens as
// sqrt(count) instead of the window widening to swallow real curvature.
// Degree 1 (not a local mean) keeps the fit unbiased wherever the response
// is locally straight and behaves far better at the two boundaries, which
// matter more here than anywhere else.
//
// Cost: a genuine corner — a printer that lays no ink at all below some
// coverage — is rounded over a bandwidth's width, so the reported ink onset
// can sit a little early. That is a fair trade for a curve whose inverse is
// not noise, and the minSlope machinery still collapses the flat run into
// LUT cell 0 where no reachable artwork gray can sample it.
void smoothPool(const std::vector<double>& d, const std::vector<double>& mu,
                const std::vector<double>& w, double h, double minSpacing,
                std::vector<double>& outD, std::vector<double>& outMu,
                std::vector<double>& outW) {
    const size_t n = d.size();
    outD.clear();
    outMu.clear();
    outW.clear();
    if (h <= 0.0 || n < 3) { // smoothing disabled, or nothing to smooth over
        outD = d;
        outMu = mu;
        outW = w;
        return;
    }

    // Thin the knots so the interpolant that follows cannot re-introduce a
    // staircase between two knots a hair apart. The first and last pooled
    // points are kept unconditionally: they are the endpoint patches, they
    // are exact by construction, and the LUT's pins depend on them.
    std::vector<size_t> knot;
    knot.push_back(0);
    for (size_t i = 1; i + 1 < n; ++i)
        if (d[i] - d[knot.back()] >= minSpacing) knot.push_back(i);
    if (knot.back() != n - 1) {
        if (knot.size() > 1 && d[n - 1] - d[knot.back()] < minSpacing)
            knot.back() = n - 1; // too close to keep both
        else
            knot.push_back(n - 1);
    }

    for (size_t ki = 0; ki < knot.size(); ++ki) {
        const double x = d[knot[ki]];
        // Weighted normal equations for y ~ a + b*(d - x), evaluated at a.
        double s0 = 0.0, s1 = 0.0, s2 = 0.0, t0 = 0.0, t1 = 0.0, wsum = 0.0;
        for (size_t i = 0; i < n; ++i) {
            const double kw = tricube((d[i] - x) / h) * w[i];
            if (kw <= 0.0) continue;
            const double dx = d[i] - x;
            s0 += kw;
            s1 += kw * dx;
            s2 += kw * dx * dx;
            t0 += kw * mu[i];
            t1 += kw * dx * mu[i];
            wsum += w[i] * tricube((d[i] - x) / h);
        }
        double v;
        const double det = s0 * s2 - s1 * s1;
        // A degenerate window (every sample effectively at one d, as inside a
        // saturated plateau) has no slope to estimate; the weighted mean is
        // the right answer there, not a singular solve.
        if (s0 <= 0.0)
            v = mu[knot[ki]];
        else if (std::abs(det) < 1e-18 * std::max(1.0, s0 * s2))
            v = t0 / s0;
        else
            v = (s2 * t0 - s1 * t1) / det;
        outD.push_back(x);
        outMu.push_back(std::clamp(v, 0.0, 1.0));
        outW.push_back(std::max(wsum, 1e-12));
    }

    // The endpoints are measured exactly (mu_white == 0 and mu_black == 1 by
    // construction in N2), so the regression must not be allowed to drag
    // them: every LUT pin downstream is anchored on these two values.
    outMu.front() = 0.0;
    outMu.back() = 1.0;
}

} // namespace

double roundResidual(const CalRound& r, const FitOptions& opt) {
    return normalizeRound(r, 1.0, opt).q.residualMax;
}

// ---------------------------------------------------------------- the fit

TransferFit fitTransfer(const std::vector<CalRound>& rounds,
                        const FitOptions& opt) {
    // F0 -- COLLECT --------------------------------------------------------
    std::vector<const CalRound*> keep;
    for (const CalRound& r : rounds)
        if (r.retained) keep.push_back(&r);
    const int R = static_cast<int>(keep.size());
    if (R == 0)
        throw std::runtime_error(
            "no calibration rounds are retained; print and match at least "
            "one sheet before fitting a transfer");

    TransferFit fit;
    fit.roundsUsed = R;
    std::vector<RoundSample> samples;
    for (int i = 0; i < R; ++i) {
        const double recency =
            std::pow(opt.recencyLambda, static_cast<double>(R - 1 - i));
        RoundSamples rs = normalizeRound(*keep[static_cast<size_t>(i)],
                                         recency, opt);
        fit.patchesUsed += static_cast<int>(rs.s.size());
        fit.patchesSkipped +=
            static_cast<int>(keep[static_cast<size_t>(i)]->patches.size()) -
            static_cast<int>(rs.s.size());
        samples.insert(samples.end(), rs.s.begin(), rs.s.end());
        fit.quality = std::move(rs.q); // ends up holding the LAST round's
    }

    // F1 -- POOL -----------------------------------------------------------
    // Not cosmetic: inside a shadow plateau two nominal coverages genuinely
    // map to the same device coverage and MUST become one observation.
    std::stable_sort(samples.begin(), samples.end(),
                     [](const RoundSample& a, const RoundSample& b) {
                         return a.d < b.d;
                     });
    struct Merged {
        double d = 0.0, mu = 0.0, w = 0.0;
        std::vector<int> patches;
    };
    std::vector<Merged> pool;
    for (size_t i = 0; i < samples.size();) {
        size_t j = i + 1;
        while (j < samples.size() &&
               std::abs(samples[j].d - samples[j - 1].d) < opt.mergeTolerance)
            ++j;
        Merged m;
        double sw = 0.0, sd = 0.0, smu = 0.0;
        for (size_t k = i; k < j; ++k) {
            sw += samples[k].weight;
            sd += samples[k].weight * samples[k].d;
            smu += samples[k].weight * samples[k].mu;
            m.patches.push_back(samples[k].patchIndex);
        }
        if (sw > 0.0) {
            m.d = sd / sw;
            m.mu = smu / sw;
            m.w = sw;
        } else {
            const double cnt = static_cast<double>(j - i);
            for (size_t k = i; k < j; ++k) {
                m.d += samples[k].d / cnt;
                m.mu += samples[k].mu / cnt;
            }
            m.w = 1e-12;
        }
        pool.push_back(std::move(m));
        i = j;
    }
    const int n = static_cast<int>(pool.size());
    if (n < opt.minPatches)
        throw std::runtime_error(
            "not enough matched patches (" + std::to_string(n) +
            "); at least " + std::to_string(opt.minPatches) +
            " are needed, including paper white and solid black");

    std::vector<double> rawD(static_cast<size_t>(n));
    std::vector<double> rawMu(static_cast<size_t>(n));
    std::vector<double> rawW(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        rawD[static_cast<size_t>(i)] = pool[static_cast<size_t>(i)].d;
        rawMu[static_cast<size_t>(i)] = pool[static_cast<size_t>(i)].mu;
        rawW[static_cast<size_t>(i)] = pool[static_cast<size_t>(i)].w;
    }

    // F1b -- REGRESS, DO NOT INTERPOLATE ------------------------------------
    // See smoothPool: interpolating the pooled cloud makes every round after
    // the first actively harmful. The raw cloud is kept for the outlier
    // report, which is a statement about individual patches and so has to be
    // measured against the fitted curve rather than against itself.
    std::vector<double> dv, muv, wv;
    smoothPool(rawD, rawMu, rawW, opt.smoothBandwidth, opt.minKnotSpacing, dv,
               muv, wv);
    const int nk = static_cast<int>(dv.size());

    // F2 -- WEIGHTED PAVA --------------------------------------------------
    // The endpoints are immovable: mu is clamped into [0,1] with mu_first==0
    // and mu_last==1, and PAVA merges only on a STRICT violation, so the
    // first block can only be pulled down by a negative mu and the last only
    // pushed up by a mu above 1. Neither exists.
    std::vector<int> blockStart;
    std::vector<double> yTilde = pavaWeighted(muv, wv, &blockStart);

    // Outliers are a claim about individual PATCHES ("re-match A4"), so each
    // raw pooled observation is compared to the curve the fit settled on, not
    // to its own smoothed knot — after regression a patch no longer has a
    // knot of its own to be compared against.
    for (int i = 0; i < n; ++i) {
        const double x = rawD[static_cast<size_t>(i)];
        // Piecewise-linear read of the PAVA'd knots; the monotone spline
        // through them differs by far less than suspectThreshold.
        size_t j = 0;
        while (j + 2 < static_cast<size_t>(nk) && dv[j + 1] < x) ++j;
        const double span = dv[j + 1] - dv[j];
        const double t = span > 0.0 ? std::clamp((x - dv[j]) / span, 0.0, 1.0)
                                    : 0.0;
        const double curveAt = yTilde[j] * (1.0 - t) + yTilde[j + 1] * t;
        if (std::abs(rawMu[static_cast<size_t>(i)] - curveAt) <=
            opt.suspectThreshold)
            continue;
        for (int pi : pool[static_cast<size_t>(i)].patches)
            fit.quality.outliers.push_back(pi);
    }
    std::sort(fit.quality.outliers.begin(), fit.quality.outliers.end());
    fit.quality.outliers.erase(
        std::unique(fit.quality.outliers.begin(), fit.quality.outliers.end()),
        fit.quality.outliers.end());

    // F3 -- REPAIR ---------------------------------------------------------
    repairStrictIncrease(dv, yTilde, opt.minSlope);

    // F4 -- KNOTS -> CURVE -------------------------------------------------
    // Every one of these is asserted rather than assumed, because
    // grain::Curve silently repairs bad input — it sorts, it dedupes inside
    // 1e-6, an empty curve evaluates to 1.0f, and it extrapolates flat. Each
    // of those repairs would turn a fault here into a plausible-looking LUT.
    std::vector<CurvePoint>& knots = fit.knots;
    knots.resize(static_cast<size_t>(nk));
    for (int i = 0; i < nk; ++i)
        knots[static_cast<size_t>(i)] = {
            static_cast<float>(dv[static_cast<size_t>(i)]),
            static_cast<float>(yTilde[static_cast<size_t>(i)])};

    if (knots.size() < 2)
        throw std::runtime_error(
            "the fit produced fewer than two usable points; this sheet "
            "cannot be linearized");
    for (size_t i = 1; i < knots.size(); ++i)
        if (!(knots[i].x - knots[i - 1].x > 1e-6f))
            throw std::runtime_error(
                "two patches landed on device coverages closer than one "
                "part in a million; the calibration ladder is finer than "
                "this printer can resolve");
    if (!(std::abs(static_cast<double>(knots.front().x)) <= 1e-6) ||
        !(std::abs(static_cast<double>(knots.back().x) - 1.0) <= 1e-6))
        throw std::runtime_error(
            "the fitted response does not span paper white to solid black; "
            "the endpoint patches are missing from the pooled measurements");
    // Both are invariants of the pool, so this only sheds the double->float
    // dust; it keeps Curve's flat extrapolation permanently out of reach.
    knots.front().x = 0.0f;
    knots.back().x = 1.0f;

    fit.response = Curve(knots);
    const Curve& P = fit.response;

    // F5 -- DENSE SAMPLE ---------------------------------------------------
    const int N = std::max(2, opt.denseSamples);
    std::vector<double> dense(static_cast<size_t>(N));
    for (int j = 0; j < N; ++j)
        dense[static_cast<size_t>(j)] = std::clamp(
            static_cast<double>(P.eval(static_cast<float>(
                static_cast<double>(j) / static_cast<double>(N - 1)))),
            0.0, 1.0);
    for (int j = 1; j < N; ++j)
        dense[static_cast<size_t>(j)] =
            std::max(dense[static_cast<size_t>(j)],
                     dense[static_cast<size_t>(j - 1)] + 1e-12);
    {
        const double lo = dense.front();
        const double sp = dense.back() - lo;
        if (sp > 0.0)
            for (double& v : dense) v = (v - lo) / sp;
        dense.front() = 0.0;
        dense.back() = 1.0;
    }

    // F6 -- INVERT ---------------------------------------------------------
    fit.lut = invertMonotone(dense);

    // F7 -- DIAGNOSTICS ----------------------------------------------------
    fit.responseSamples.resize(static_cast<size_t>(kTransferSize));
    for (int k = 0; k < kTransferSize; ++k)
        fit.responseSamples[static_cast<size_t>(k)] = static_cast<double>(
            P.eval(static_cast<float>(static_cast<double>(k) / 255.0)));

    fit.inkOnsetCoverage = 0.0;
    for (int j = 0; j < N; ++j)
        if (dense[static_cast<size_t>(j)] > 0.005) {
            fit.inkOnsetCoverage =
                static_cast<double>(j) / static_cast<double>(N - 1);
            break;
        }
    fit.shadowPlateau = 0.0;
    for (int j = N - 1; j >= 0; --j)
        if (dense[static_cast<size_t>(j)] < 0.995) {
            fit.shadowPlateau =
                static_cast<double>(j) / static_cast<double>(N - 1);
            break;
        }
    fit.recommendedCutoff = fit.inkOnsetCoverage;

    for (int k = 0; k < kTransferSize; ++k)
        fit.maxCorrection = std::max(
            fit.maxCorrection,
            std::abs(static_cast<double>(fit.lut[static_cast<size_t>(k)]) -
                     static_cast<double>(k) / 255.0));
    if (fit.maxCorrection > opt.maxPlausibleCorrection)
        throw std::runtime_error(
            "the measured response asks for more than " +
            std::to_string(
                static_cast<long>(std::lround(opt.maxPlausibleCorrection *
                                              100.0))) +
            " coverage points of correction; check the sheet serial matches "
            "this round and re-run");

    // F8 -- NOTES ----------------------------------------------------------
    // The four per-round sentences were appended by normalizeRound; these
    // three are properties of the fitted response, not of one sheet.
    RoundQuality& q = fit.quality;
    if (fit.shadowPlateau < 0.97)
        q.notes.push_back("Tones above nominal " + pct(fit.shadowPlateau) +
                          " print identically (the printer saturates).");
    if (fit.inkOnsetCoverage > 0.005)
        q.notes.push_back("Below " + pct(fit.inkOnsetCoverage) +
                          " coverage nothing prints; set the highlight "
                          "cutoff to " +
                          pct(fit.inkOnsetCoverage) + ".");
    if (R >= 2 && q.residualMax < 0.01)
        q.notes.push_back(
            "This round changed almost nothing — accept it.");
    q.verdict = verdictFor(q);
    return fit;
}

// ----------------------------------------------------------- perceptual aim

Curve perceptualToneCurve(double paperY, double tonerY, float grayGamma) {
    // Clamped rather than rejected: these arrive from a round's own measured
    // endpoints, and a creative curve is not worth a dialog.
    paperY = std::clamp(paperY, 2e-3, 1.0);
    tonerY = std::clamp(tonerY, 1e-4, paperY - 1e-3);
    const double g = std::clamp(static_cast<double>(grayGamma), 1.0, 3.0);
    const double lPaper = lstar(paperY), lToner = lstar(tonerY);

    std::vector<CurvePoint> pts;
    pts.reserve(33);
    for (int i = 0; i <= 32; ++i) {
        const double x = static_cast<double>(i) / 32.0; // encoded gray in
        const double c = 1.0 - std::pow(x, g);          // coverage asked for
        // Even L* steps between paper and toner, instead of even relative
        // luminance: the whole point of the re-spacing.
        const double target = lstarInv(lPaper + c * (lToner - lPaper));
        const double mu =
            std::clamp((paperY - target) / (paperY - tonerY), 0.0, 1.0);
        // Back to encoded gray, so the screener's own decode reproduces mu.
        const double y = std::pow(std::clamp(1.0 - mu, 0.0, 1.0), 1.0 / g);
        pts.push_back({static_cast<float>(x),
                       static_cast<float>(std::clamp(y, 0.0, 1.0))});
    }
    return Curve(std::move(pts));
}

} // namespace grain::screen
