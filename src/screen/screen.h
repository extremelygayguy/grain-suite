// 1-bit screening: turns the grayscale poster plane into the exact dot
// pattern the laser will print.
//
// Input rows are encoded (sRGB) gray in [0,1]. Tone model: paper reflects
// ~1, toner ~0, so a region with ink coverage c has linear reflectance
// 1 - c; to reproduce linear luminance Y the screener lays down coverage
// c = 1 - Y. A per-printer/paper transfer LUT (calibration) then bends c
// for dot gain; identity until measured.
//
// Mask screens (blue-noise, clustered-dot) are pure functions of plane
// coordinates — any crop can be re-rendered exactly. Error diffusion is
// sequential, so it must consume the whole plane top-to-bottom; seam
// correctness across sheets holds because sheets are cut from the one
// screened plane afterwards.
#pragma once
#include <cstdint>
#include <functional>
#include <vector>

namespace grain::screen {

// Packed 1-bit raster, MSB-first within each byte (PDF-compatible with
// Decode [1 0]). Set bit = ink (black).
struct BitPlane {
    int64_t w = 0, h = 0;
    int64_t stride = 0; // bytes per row
    std::vector<uint8_t> bits;

    void reset(int64_t width, int64_t height) {
        w = width;
        h = height;
        stride = (width + 7) / 8;
        bits.assign(static_cast<size_t>(stride) * height, 0);
    }
    void setInk(int64_t x, int64_t y) {
        bits[static_cast<size_t>(y) * stride + (x >> 3)] |=
            static_cast<uint8_t>(0x80u >> (x & 7));
    }
    void clearInk(int64_t x, int64_t y) {
        bits[static_cast<size_t>(y) * stride + (x >> 3)] &=
            static_cast<uint8_t>(~(0x80u >> (x & 7)));
    }
    bool ink(int64_t x, int64_t y) const {
        return bits[static_cast<size_t>(y) * stride + (x >> 3)] &
               (0x80u >> (x & 7));
    }
    const uint8_t* row(int64_t y) const {
        return bits.data() + static_cast<size_t>(y) * stride;
    }
};

enum class ScreenType {
    Threshold,   // fixed threshold — for stacks that are already the screen
    BlueNoise,   // void-and-cluster mask, FM/stochastic character
    ClusteredDot,// classic halftone dots (lpi + angle), most laser-safe
    ErrorDiffusion, // serpentine Floyd–Steinberg, crispest detail
};

struct ScreenParams {
    ScreenType type = ScreenType::BlueNoise;
    float threshold = 0.5f;  // Threshold mode: ink where coverage > this
    float lpi = 106.0f;      // ClusteredDot: screen frequency
    float angleDeg = 45.0f;  // ClusteredDot: screen angle
    int dpi = 600;
    // Coverage below this prints no ink at all — protects highlights from
    // isolated dots the laser can't develop. 0 = off. Calibrated per
    // printer with the dot-ladder target.
    float highlightCutoff = 0.0f;
    // Transfer LUT on coverage (256 entries, identity when empty):
    // calibrated tone correction for dot gain.
    std::vector<float> lut;
};

// The 128x128 void-and-cluster blue-noise threshold matrix, values in
// (0,1), tileable. Deterministic (fixed seed); built once on first use.
const std::vector<float>& blueNoiseMask(); // size 128*128
constexpr int kBlueNoiseSize = 128;

// Streams encoded-gray plane rows in, packed ink bits out. Push rows top
// to bottom exactly once; `y` tracking is internal.
class PlaneScreener {
public:
    PlaneScreener(int64_t w, int64_t h, const ScreenParams& p, BitPlane& out);
    void pushRows(const float* gray, int64_t count); // count rows of w
    int64_t rowsPushed() const { return y_; }

private:
    float coverage(float encodedGray) const;
    float maskThreshold(int64_t x, int64_t y) const;

    int64_t w_ = 0, h_ = 0, y_ = 0;
    ScreenParams p_;
    BitPlane& out_;
    // Error diffusion state: current+next row error buffers (w+2, offset 1).
    std::vector<float> errCur_, errNext_;
    // ClusteredDot: rotation, cell size, and the spot-function CDF that
    // equalizes it (raw cos+cos level-set areas are not tone-linear).
    double cosA_ = 1.0, sinA_ = 0.0, cellPx_ = 8.0;
    std::vector<float> spotCdf_;
};

} // namespace grain::screen
