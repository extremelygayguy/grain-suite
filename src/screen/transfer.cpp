#include "screen/transfer.h"

#include <algorithm>
#include <stdexcept>
#include <string>

namespace grain::screen {

uint8_t grayForCoverage(double c, float grayGamma) {
    // Nearest reachable rung. Scanning upward and keeping only a strict
    // improvement makes ties resolve to the darker byte, which is the one
    // that carries more ink — a tie means the two are equidistant anyway,
    // and the choice must be deterministic so a sheet is reproducible.
    int best = 0;
    double bestErr = 2.0;
    for (int v = 0; v < 256; ++v) {
        const double err =
            std::abs(static_cast<double>(
                         coverageForGray(static_cast<uint8_t>(v), grayGamma)) -
                     c);
        if (err < bestErr) {
            bestErr = err;
            best = v;
        }
    }
    return static_cast<uint8_t>(best);
}

float applyTransfer(const std::vector<float>& lut, float c) {
    if (lut.empty()) return c;
    // Character-for-character the PlaneScreener fold. Any divergence here —
    // a different clamp bound, a double instead of a float — would make the
    // calibrator solve for a screener that does not exist.
    const float f = c * 255.0f;
    const int i = std::clamp(static_cast<int>(f), 0, 254);
    const float t = f - static_cast<float>(i);
    return lut[static_cast<size_t>(i)] * (1.0f - t) +
           lut[static_cast<size_t>(i) + 1] * t;
}

std::vector<float> identityTransfer() {
    std::vector<float> lut(kTransferSize);
    for (int k = 0; k < kTransferSize; ++k)
        lut[static_cast<size_t>(k)] = static_cast<float>(k) / 255.0f;
    return lut;
}

void validateTransfer(const std::vector<float>& lut) {
    if (!lut.empty() && lut.size() != static_cast<size_t>(kTransferSize))
        throw std::runtime_error("transfer LUT must have 256 entries");
}

void sanitizeTransfer(std::vector<float>& lut) {
    if (lut.empty()) return; // empty is the legal identity

    if (lut.size() != static_cast<size_t>(kTransferSize)) {
        // Resample rather than reject: a profile written by an older build
        // or hand-authored at a different resolution is still meaningful.
        const std::vector<float> src = lut;
        const size_t n = src.size();
        lut.assign(kTransferSize, 0.0f);
        for (int k = 0; k < kTransferSize; ++k) {
            const double u = (n == 1) ? 0.0
                                      : static_cast<double>(k) / 255.0 *
                                            static_cast<double>(n - 1);
            const size_t i =
                std::min(static_cast<size_t>(u), n > 1 ? n - 2 : size_t{0});
            const double t = u - static_cast<double>(i);
            lut[static_cast<size_t>(k)] = static_cast<float>(
                src[i] * (1.0 - t) + src[std::min(i + 1, n - 1)] * t);
        }
    }

    for (float& v : lut) {
        if (!std::isfinite(v)) v = 0.0f;
        v = std::clamp(v, 0.0f, 1.0f);
    }
    for (size_t k = 1; k < lut.size(); ++k)
        lut[k] = std::max(lut[k], lut[k - 1]);

    // The two pins. lut[0] is the paper-margin invariant: PlaneWriter fills
    // every non-artwork pixel with gray 255, which decodes to c == 0 and
    // reads lut[0], so a non-zero entry there inks the whole page border.
    lut.front() = 0.0f;
    lut.back() = 1.0f;

    for (size_t k = 1; k < lut.size(); ++k)
        lut[k] = std::max(lut[k], lut[k - 1]);
}

std::vector<uint8_t> patchGrays(const std::vector<double>& nominal,
                                float grayGamma) {
    std::vector<uint8_t> out;
    out.reserve(nominal.size());
    for (size_t i = 0; i < nominal.size(); ++i) {
        const uint8_t g = grayForCoverage(nominal[i], grayGamma);
        if (i > 0 && g >= out.back())
            throw std::runtime_error(
                "calibration ladder is finer than the 8-bit plane can "
                "address at gamma " +
                std::to_string(grayGamma) + ": rungs " +
                std::to_string(nominal[i - 1]) + " and " +
                std::to_string(nominal[i]) + " both land on gray " +
                std::to_string(static_cast<int>(g)));
        out.push_back(g);
    }
    return out;
}

} // namespace grain::screen
