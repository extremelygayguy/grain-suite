// Visual-match tone linearization: turns "the user matched printed patch i
// to on-screen reference r_i" into the 256-entry coverage transfer LUT the
// screener already consumes (ScreenParams::lut).
//
// NO INSTRUMENTS. Two independent mechanisms make that sound:
//
//  1. RELATIVE MEASUREMENT. Every round is normalized to its own two
//     endpoint patches — the c=0 (paper) and c=1 (solid toner) cells the
//     user matched on that same sheet under that same light. Any affine
//     error in the luminance estimate (display gain, display black leak,
//     veiling flare, the print/screen white-point offset) is divided out
//     exactly. That is why the endpoints are MANDATORY and never skippable:
//     they are the two measurements that give every other one meaning.
//
//  2. AREA-MIX REFERENCE (the default). The on-screen patch is not a solid
//     grey but a black/white dither at area fraction a, drawn at DEVICE
//     pixel resolution. Its luminance is a spatial mixture of exactly the
//     two values step 1 divides out:
//         Y(a) = a*Y_black + (1-a)*Y_white          (+ flare, also affine)
//     so after endpoint normalization the observed quantity is affine in a
//     with the display's transfer curve algebraically absent. The user's
//     adjustment value IS normalized effective coverage. Panel gamma, ICC
//     profile, brightness, contrast and ambient never enter the math.
//     Secondary win: the reference is a dot field like the print, so the
//     comparison is like-for-like in texture, not halftone-vs-flat.
//     MatchMode::FlatGray keeps the classic solid-grey path as a
//     cross-check; only then is DisplayModel consulted.
//
// ROUND COMPOSITION. Round N's sheet was printed through T_prev, so its
// patch at nominal c landed at device coverage
//     d = deviceCoverage(T_prev, c, cutoff_prev).
// Every retained round is therefore re-anchored into DEVICE-coverage space
// and ALL of them are pooled into one dataset before fitting the printer's
// true response P. The incremental identity T_new = T_prev . m_new^-1
// falls out of that as a theorem (proved at the knots; see
// composeTransfer, shipped as an independent oracle and asserted equal by
// testCompositionAgreesWithDirectCompose). Pooling is used in production
// because it is strictly better: round N's patches land at device
// coverages round N-1 did not sample, so P gets denser after every round;
// and dropping a bad round is exactly correct, because each round's
// samples carry the LUT that was actually in force when they were printed.
//
// The LUT's domain is coverage, so a fitted profile is invariant to the
// gray working gamma. It is NOT invariant to the screen configuration:
// dot gain is a perimeter effect (see printer_profile.h ProfileBinding).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "core/curve.h"
#include "screen/transfer.h"

namespace grain::screen {

// --------------------------------------------------------------- matching

enum class MatchMode {
    AreaMix,  // reference = black/white dither of area fraction a.
              // Measured value is `a` in [0,1]. Display-independent.
    FlatGray, // reference = solid 8-bit code. Measured value is the code
              // in [0,255] (fractional allowed via dither). Needs
              // DisplayModel, and inherits its model error.
};
const char* matchModeName(MatchMode m);            // "areaMix" | "flatGray"
MatchMode matchModeFromName(const std::string& s); // throws on unknown

enum class DisplayEncoding {
    Srgb,      // the sRGB EOTF (core/color.h srgbToLinear)
    PurePower, // plain gamma
    Measured,  // probe points, sRGB outside their range (CLI/off-line only;
               // the GUI does not produce these in v1)
};

struct DisplayModel {
    DisplayEncoding encoding = DisplayEncoding::Srgb;
    double gamma = 2.2;  // PurePower only
    // Veiling glare reflected off the panel, as a fraction of panel white.
    // It is common-mode and cancels in the endpoint normalization, so it is
    // recorded from the user's own self-report rather than measured; it is
    // here so a round stays re-interpretable, not because the fit needs it.
    double flare = 0.005;
    // Measured: probeY[i] is a luminance fraction of display white known
    // exactly (produced as a spatial dither of device black and white);
    // probeCode[i] is the uniform code the observer nulled against it.
    // Ascending in both, 1..8 entries; (0,0) and (255,1) are implicit.
    std::vector<double> probeY, probeCode;

    // Seen luminance of a (possibly fractional) code, normalized so
    // luminance(255) == 1: (E(g) + flare) / (1 + flare).
    double luminance(double code) const;
    double codeFor(double y) const;  // inverse; fractional code in [0,255]
    // False (and why) when probes are non-monotone, out of range, or imply
    // an effective gamma outside [1.6, 2.8].
    bool valid(std::string* why = nullptr) const;
};

// ------------------------------------------------------------ measurement

// One cell as the observer left it.
//
// `coverage` is the EXACT pre-LUT coverage the plane requested, i.e.
// coverageForGray(gray, grayGamma) — never the nominal ladder percentage.
//
// The observer settles each patch TWICE, once approaching from darker and
// once from lighter (the wizard flips the patch 8 dL* to the far side after
// the first settle). The mean removes the directional bias that makes
// method-of-adjustment untrustworthy, and |asc - desc| / 2 is a free
// per-patch precision estimate that becomes the fit weight — which is the
// only way the fit learns that highlight matches are several times noisier
// in coverage terms than shadow matches.
struct PatchMeasurement {
    int index = 0;             // CalPatch::index, 0-based
    uint8_t gray = 255;        // the byte pushed at PlaneScreener
    double coverage = 0.0;     // pre-LUT, exact
    double matchAsc = -1.0;    // settled from darker; -1 = not taken
    double matchDesc = -1.0;   // settled from lighter; -1 = not taken
    int duplicateOf = -1;      // index of the patch this secretly repeats
    bool skipped = false;      // user could not match it
};

// One print + match pass.
struct CalRound {
    int index = 0;                 // 0-based
    std::string stamp;             // ISO-8601 UTC, informational
    std::string serial;            // the 6 chars printed on that sheet
    uint64_t permutationSeed = 0;  // reproduces the cell scramble
    MatchMode mode = MatchMode::AreaMix;
    DisplayModel display;          // FlatGray only; recorded regardless
    double grayGamma = 2.2;        // the gamma `coverage` was computed with
    // The transfer and cutoff in force when THIS sheet printed. NEVER
    // empty — round 0 stores an explicit identityTransfer(). Without it a
    // round's device coverages are unrecoverable and a later refit that
    // drops any round is silently wrong.
    std::vector<float> lutBefore;
    float cutoffBefore = 0.0f;     // must be 0 for a measurement round
    std::vector<PatchMeasurement> patches;
    bool retained = true;          // false = dropped, skipped by the fit
    // Fallback 1-sigma for a patch with only one settle (quick mode), in
    // the round's match units (area 0..1, or code 0..255).
    double defaultSigma = 0.02;
    std::string note;
};

// ------------------------------------------------------------ diagnostics

struct RoundQuality {
    double sigmaLstar = 0.0;          // RMS |asc-desc|/2, expressed in dL*
    double duplicateLstar = 0.0;      // RMS over hidden duplicate pairs
    double whiteUniformityLstar = 0.0;// |dL*| between the two paper cells
    double whiteMatch = 0.0, blackMatch = 0.0; // endpoint values, raw units
    double endpointSpan = 0.0;        // a_black - a_white, or Yw - Yb
    bool whiteClipped = false;        // white pinned at the light limit
    bool blackFloored = false;        // black pinned at the dark limit
    int inversions = 0;               // adjacent pairs falling by > 2 sigma
    double residualRms = 0.0;         // RMS |mu - c| BEFORE correction
    double residualMax = 0.0;
    std::vector<int> outliers;        // patches PAVA moved > suspectThreshold
    std::string verdict;              // "GOOD" | "USABLE" | "REDO"
    std::vector<std::string> notes;   // UI-ready sentences
};

// One pooled observation, re-anchored to the device coverage that was
// actually commanded when it printed.
struct RoundSample {
    int roundIndex = 0, patchIndex = 0;
    double c = 0.0;       // nominal pre-LUT coverage
    double d = 0.0;       // device coverage = deviceCoverage(lutBefore,c,cut)
    double mu = 0.0;      // normalized effective coverage, 0..1
    double sigmaMu = 0.0; // 1-sigma of mu
    double weight = 0.0;  // recency * 1/sigmaMu^2
};

struct RoundSamples {
    std::vector<RoundSample> s;  // ascending in d, endpoints exact 0 and 1
    RoundQuality q;
};

struct TransferFit {
    std::vector<float> lut;        // 256 entries; sanitizeTransfer'd
    Curve response;                // fitted P on device coverage, for plots
    std::vector<CurvePoint> knots; // the knots `response` was built from
    std::vector<double> responseSamples; // 256 samples of P at d = k/255
    double inkOnsetCoverage = 0.0;   // smallest d holding visible ink
    double shadowPlateau = 1.0;      // largest d still distinguishable
    double recommendedCutoff = 0.0;  // = inkOnsetCoverage
    double maxCorrection = 0.0;      // max |T(c) - c|
    int patchesUsed = 0, patchesSkipped = 0, roundsUsed = 0;
    RoundQuality quality;            // of the LAST retained round
};

struct FitOptions {
    // Weight of round R-1-k is lambda^k, so the newest round leads while
    // older ones still densify P where the new one is sparse.
    //
    // Set close to 1 deliberately. The printer is very nearly stationary
    // between rounds printed in one sitting, so the rounds are repeat
    // measurements of ONE curve and equal weighting is what averages the
    // observer's noise down — that averaging is the entire statistical
    // reason to print a second sheet. An aggressive discount (0.6 was the
    // first cut) throws it away: the newest round then dominates so heavily
    // that the LUT error stays pinned at the single-round noise floor no
    // matter how many rounds are pooled, which is exactly what the
    // synthetic-printer sweep showed. 0.85 still decays a round from four
    // rounds ago to 0.52, so genuine drift (toner depleting, drum wearing)
    // is followed rather than averaged against.
    double recencyLambda = 0.85;
    // Strict-increase repair budget. This one number handles all three
    // clipping cases (highlight clip, shadow plateau, interior noise flat)
    // with no special-casing: it turns a flat run into a run of finite,
    // vanishing slope, whose inverse is a jump collapsed entirely inside
    // one LUT cell. At 1e-4 a highlight clip at d=0.06 rises by 6e-6 in
    // total, and LUT node 1 sits at c = 1/255 = 3.92e-3, four orders
    // above it — so lut[0]=0, lut[1]~=0.06 and no artwork gray can ever
    // sample the interior of that cell (the smallest reachable non-zero
    // coverage is 1-(254/255)^2.2 = 8.607e-3).
    double minSlope = 1e-4;
    int denseSamples = 4096;       // inversion grid
    double mergeTolerance = 1e-4;  // pool device coverages closer than this
    // Local-linear regression bandwidth in device coverage, and the minimum
    // spacing of the knots it is evaluated on. Together these are what stop
    // the fit interpolating its own noise: without them the pooled cloud is
    // threaded exactly, and every round after the first makes the LUT worse
    // rather than better (measured: 0.017 -> 0.029 over five rounds).
    //
    // FIXED width, not a span fraction — extra rounds must deepen the
    // averaging inside one window rather than widen the window until it
    // swallows real curvature. 0.06 spans a little over one rung of the
    // default ladder, so a single round still averages ~3 neighbours while
    // curvature bias stays around 0.003, an order below the noise removed.
    // Set to 0 to interpolate the raw pooled points (tests that need to see
    // an exact synthetic response with no smoothing at all).
    double smoothBandwidth = 0.06;
    double minKnotSpacing = 0.02;
    // Endpoint separation guards. RELATIVE, not absolute: an absolute floor
    // lets a near-collapsed contrast through and then amplifies every other
    // measurement by the reciprocal of a tiny number.
    double minAreaSpan = 0.25;     // AreaMix: a_black - a_white
    double minLumSpanFrac = 0.05;  // FlatGray: (Yw - Yb) >= this * Yw
    int minPatches = 5;            // after skips, incl. both endpoints
    double suspectThreshold = 0.02;// |mu - isotonic(mu)| flagged as outlier
    double maxPlausibleCorrection = 0.5; // above this, throw
};

// THE entry point. Throws std::runtime_error carrying a sentence fit for a
// QMessageBox on any unusable input: an endpoint patch missing or skipped,
// endpoints matched too close together, a lutBefore that is not 256
// entries, fewer than minPatches surviving, or a correction so large the
// round must have been measured against the wrong sheet.
TransferFit fitTransfer(const std::vector<CalRound>& rounds,
                        const FitOptions& opt = FitOptions{});

// ------------------------------------------- primitives, exposed for tests

// Normalize one round: decode -> endpoint-normalize -> per-patch sigma ->
// re-anchor to device coverage -> weight. `recencyWeight` multiplies the
// inverse-variance weight. Throws on the degenerate cases above.
RoundSamples normalizeRound(const CalRound& r, double recencyWeight,
                            const FitOptions& opt);

// Weighted pool-adjacent-violators. Merges on a STRICT violation so exact
// ties keep their block structure (their fitted value is identical either
// way, and pooling them would destroy information for nothing).
// `blockStart`, if given, receives the first index of each pooled block —
// one entry per block, so its size is the number of blocks, not of values.
std::vector<double> pavaWeighted(const std::vector<double>& y,
                                 const std::vector<double>& w,
                                 std::vector<int>* blockStart = nullptr);

// In place: enforce y[i] >= y[i-1] + minSlope*(x[i]-x[i-1]), then rescale
// so y.front()==0 and y.back()==1. After this every secant is strictly
// positive, so grain::Curve's Fritsch-Butland tangents never zero out and
// the interpolant is strictly increasing — which is what makes it
// invertible.
void repairStrictIncrease(const std::vector<double>& x,
                          std::vector<double>& y, double minSlope);

// dense[j] = P(j/(n-1)), non-decreasing, dense[0]==0, dense.back()==1.
// Returns 256 entries with out[k] = P^-1(k/255), out[0]==0, out[255]==1.
// Uses lower_bound semantics so a saturating printer is asked for the
// SMALLEST device coverage that reaches the target, never a point in the
// middle of a plateau.
std::vector<float> invertMonotone(const std::vector<double>& dense);

// The incremental identity T_new = T_prev . m_new^-1, node by node, where
// mNewInv[k] = m_new^-1(k/255). Shipped as the independent oracle for
// testCompositionAgreesWithDirectCompose and as the CLI escape hatch; the
// production path pools rounds instead (see the header note).
std::vector<float> composeTransfer(const std::vector<float>& tPrev,
                                   const std::vector<double>& mNewInv);

// Residual of the last retained round: how close that sheet already was to
// linear, max|mu - c|. Below ~0.015 the user should accept, not iterate.
double roundResidual(const CalRound& r, const FitOptions& opt = FitOptions{});

// CIE lightness of a relative luminance (Yn = 1), and its inverse. Used
// only to express observer precision in perceptually stable units for the
// quality report and the GOOD/USABLE/REDO gate — never inside the fit.
double lstar(double y);
double lstarInv(double l);

// The perceptual re-spacing, deliberately NOT part of the transfer.
//
// A transfer LUT aimed at even CIE L* steps instead of even relative
// luminance shifts mid-tone by ~0.22 coverage (with paper Y=0.90 and toner
// Y=0.04, L* aim demands mu=0.7216 at c=0.50). That is a legitimate
// creative choice and a catastrophic linearization: the screener's whole
// model is reflectance = 1 - coverage (screen.h) and the preflight IS the
// screened bitplane, so an L*-aimed LUT quietly stops the preview
// predicting the print's tone relative to the source image.
//
// So it is emitted here as a plain Curve for ToneParams::curve, which is
// where creative tone already lives (tone.h), strictly upstream of the
// screener. paperY/tonerY should come from the round's own measured
// endpoints where available.
//
// `grayGamma` is needed because ToneParams::curve is applied in the ENCODED
// working gray domain (tone.cpp feeds Curve::eval a gray value, not a
// coverage) while the L* aim is defined on coverage. Without it the emitted
// curve would be exact only at gamma 1.0; it is defaulted so every call
// spelled in the contract still compiles unchanged.
Curve perceptualToneCurve(double paperY = 0.90, double tonerY = 0.04,
                          float grayGamma = 2.2f);

} // namespace grain::screen
