// The transfer-LUT domain, defined once.
//
// ScreenParams::lut is a 256-entry map on COVERAGE (not gray): entry k is
// the device coverage to command when the artwork asks for coverage k/255,
// read with linear interpolation. PlaneScreener folds it into its 256-entry
// coverage table at construction (screen.cpp) and nothing else in the tree
// ever touched it until calibration arrived.
//
// Everything that reads or writes that table goes through this header — the
// screener's fold, the calibration fitter, the target-sheet renderer and the
// tests — so the calibrator and the screener can never disagree about a
// single interpolation. testTransferMatchesScreenerFold asserts bit-identity
// against the fold for all 256 gray bytes.
#pragma once
#include <cmath>
#include <cstdint>
#include <vector>

namespace grain::screen {

// ScreenParams::lut is this size, or empty (= identity). Nothing else is
// legal: the fold reads lut[i + 1] with i clamped to 254.
inline constexpr int kTransferSize = 256;

// Requested coverage for an 8-bit encoded working gray. Bit-identical to the
// screener's decode, computed in double so the sheet and the fit agree with
// the raster to the last ulp.
inline float coverageForGray(uint8_t v, float grayGamma) {
    return 1.0f - static_cast<float>(
                      std::pow(static_cast<double>(v) / 255.0,
                               static_cast<double>(grayGamma)));
}

// The gray byte whose requested coverage is nearest `c`. Calibration patches
// are placed ON this grid rather than near it: PlaneScreener only accepts
// 8-bit gray, and at gamma 2.2 the reachable coverages near paper white are
// ~0, 0.008607, 0.017174, 0.025... — a nominal 1% patch would silently print
// 0.861% and bias every fit that recorded "0.01". Linear scan over 256
// candidates; runs once per patch, never per pixel.
uint8_t grayForCoverage(double c, float grayGamma);

// Evaluate a transfer LUT at coverage c. EXACTLY the arithmetic in the
// PlaneScreener fold: index = c*255, clamped to 254, linear blend, so entry
// 255 is reachable only through the blend at c == 1. Identity when `lut` is
// empty.
float applyTransfer(const std::vector<float>& lut, float c);

// The identity table, entry k = k/255. Never returns empty: a round's
// recorded lutBefore is always an explicit 256-entry table so the round's
// device coverages stay recoverable without special-casing round 1.
std::vector<float> identityTransfer();

// Throws std::runtime_error("transfer LUT must have 256 entries") unless
// `lut` is empty or exactly kTransferSize. Mirrors the sibling guard in
// plane_writer.cpp; without it a short LUT is an out-of-bounds read in the
// fold.
void validateTransfer(const std::vector<float>& lut);

// Forces every invariant the screener and the paper depend on, in place:
//   * size 256 (resamples by linear interpolation if it is some other
//     non-zero size; leaves empty alone)
//   * every entry finite and clamped to [0,1] — an out-of-range entry makes
//     ErrorDiffusion's unclamped error term accumulate without bound
//   * non-decreasing
//   * lut[0] == 0.0f — THE critical one. PlaneWriter fills every non-artwork
//     pixel, including the margins around the artwork, with literal gray 255;
//     gray 255 decodes to c == 0 and reads lut[0]. lut[0] > 0 inks the whole
//     page border.
//   * lut[255] == 1.0f — solid black must stay solid.
void sanitizeTransfer(std::vector<float>& lut);

// The highlight cutoff, applied AFTER the transfer exactly as the screener
// applies it. cutoff <= 0 is a no-op.
inline float applyCutoff(float c, float cutoff) {
    return (cutoff > 0.0f && c < cutoff) ? 0.0f : c;
}

// The complete pre-screen path: nominal coverage -> the device coverage
// actually commanded. This is what a calibration round must be re-anchored
// to, because round N's sheet was printed through round N's lutBefore and
// cutoffBefore, not through the identity.
inline float deviceCoverage(const std::vector<float>& lut, float c,
                            float cutoff) {
    return applyCutoff(lut.empty() ? c : applyTransfer(lut, c), cutoff);
}

// Gray bytes for a ladder of nominal coverages, snapped to the reachable
// grid. Descending (255 first). Throws std::runtime_error when two rungs
// collide on one byte — the ladder is finer than the 8-bit plane can address
// at this gamma.
std::vector<uint8_t> patchGrays(const std::vector<double>& nominal,
                                float grayGamma);

} // namespace grain::screen
