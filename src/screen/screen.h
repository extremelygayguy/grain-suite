// 1-bit screening: turns the 8-bit gray poster plane into the exact dot
// pattern the laser will print.
//
// Input rows are 8-bit encoded working gray (gray gamma; PlaneWriter's
// output). Tone model: paper reflects ~1, toner ~0, so a region with ink
// coverage c has linear reflectance 1 - c; to reproduce a gray v the
// screener lays down coverage c = 1 - (v/255)^gamma. The whole tone
// chain — gamma decode, the per-printer calibration transfer LUT (dot
// gain), the highlight cutoff — is folded into one 256-entry coverage
// table at construction, so screening costs a single table read per
// pixel.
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
    Threshold,   // fixed threshold — for art that is already the screen
    BlueNoise,   // void-and-cluster mask, FM/stochastic character
    ClusteredDot,// classic halftone dots (lpi + angle), most laser-safe
    ErrorDiffusion, // serpentine Floyd–Steinberg, crispest detail
    // Spectral noise screens (tone-equalized; the spectrum sets the dot
    // *arrangement* character). Pink/Brown/Value are currently PARKED:
    // implemented and tested, but not exposed in the CLI or Tile Studio.
    WhiteNoise,  // uncorrelated — coarse, sandpaper grain
    PinkNoise,   // 1/f — organic drifts and clumps (parked)
    BrownNoise,  // 1/f^2 — large soft clouds (parked)
    ValueNoise,  // smooth lattice — soft cellular pools (parked)
};

inline bool isMaskScreen(ScreenType t) {
    return t == ScreenType::BlueNoise || t == ScreenType::WhiteNoise ||
           t == ScreenType::PinkNoise || t == ScreenType::BrownNoise ||
           t == ScreenType::ValueNoise;
}

struct ScreenParams {
    ScreenType type = ScreenType::BlueNoise;
    float threshold = 0.5f;  // Threshold mode: ink where coverage > this
    float lpi = 106.0f;      // ClusteredDot: screen frequency
    float angleDeg = 45.0f;  // ClusteredDot: screen angle
    int dpi = 600;
    float grayGamma = 2.2f;  // working-space gamma (decode for coverage)
    // Noise masks / ErrorDiffusion: smallest printed cluster in device
    // pixels (1 = per-pixel dots). Bigger dots survive the laser's
    // electrophotographic minimum better; clustered-dot gets its size
    // from lpi instead, threshold prints the artwork's own dots.
    int dotSize = 1;
    // Noise masks: the dot-pattern seed. Same seed = identical dots on
    // every render (the default); change it to re-roll the pattern.
    uint32_t seed = 1;
    // Pink/Brown/Value: blend this much blue noise into the field before
    // tone equalization. 0 = pure spectral noise (solid blobs with hard
    // edges); higher values break the large features into dithered
    // texture whose density follows the underlying noise.
    float blueMix = 0.0f;
    // Coverage below this prints no ink at all — protects highlights from
    // isolated dots the laser can't develop. 0 = off. Calibrated per
    // printer with the dot-ladder target.
    float highlightCutoff = 0.0f;
    // Transfer LUT on coverage (256 entries, identity when empty):
    // calibrated tone correction for dot gain.
    std::vector<float> lut;
};

// The void-and-cluster blue-noise threshold matrix for a seed, cached.
// Blue noise carries no low-frequency energy, so its 128px tile repeats
// invisibly; the spectral noises (white/pink/brown/value) are DOMINATED
// by low frequencies and would show any tile, so they are generated
// procedurally instead — unbounded pure functions of plane coordinates,
// CDF-equalized for tone (see PlaneScreener).
std::shared_ptr<const std::vector<float>> blueNoiseMask(uint32_t seed);
// The seed-1 matrix (compatibility/test hook).
const std::vector<float>& blueNoiseMask(); // size 128*128
constexpr int kBlueNoiseSize = 128;

// Streams 8-bit gray plane rows in, packed ink bits out. Push rows top
// to bottom exactly once; `y` tracking is internal. Mask screens process
// the rows of one push in parallel (threads: 0 = all cores); error
// diffusion is inherently sequential and ignores the thread count.
class PlaneScreener {
public:
    PlaneScreener(int64_t w, int64_t h, const ScreenParams& p, BitPlane& out,
                  int threads = 0);
    void pushRows(const uint8_t* gray, int64_t count); // count rows of w
    int64_t rowsPushed() const { return y_; }

private:
    float maskThreshold(int64_t x, int64_t y) const;
    // Blue-noise mask lookup with per-tile scrambling (dihedral symmetry +
    // toroidal offset, hashed by tile index) so the finite mask does not
    // read as a repeating texture when tiled across a large plane. Tone
    // stays exact (each tile is still the full threshold permutation) and
    // the result is a pure function of (xs, ys, seed).
    float sampleMask(int64_t xs, int64_t ys) const;

    int64_t w_ = 0, h_ = 0, y_ = 0;
    int threads_ = 0;
    ScreenParams p_;
    BitPlane& out_;
    float coverage_[256]; // folded gamma + calibration + cutoff
    // ErrorDiffusion with dotSize > 1 works on n x n superpixel cells:
    // incoming rows are buffered until a full cell row is available.
    std::vector<uint8_t> cellRows_;
    int cellFill_ = 0;
    void edRow(const uint8_t* row);      // per-pixel serpentine FS
    void edCellRow(int64_t cellTopY, int rowsInCell);
    // Error diffusion state: current+next row error buffers (w+2, offset 1).
    std::vector<float> errCur_, errNext_;
    // ClusteredDot: rotation, cell size, and the spot-function CDF that
    // equalizes it (raw cos+cos level-set areas are not tone-linear).
    double cosA_ = 1.0, sinA_ = 0.0, cellPx_ = 8.0;
    std::vector<float> spotCdf_;
    // BlueNoise: the (seed) mask in use.
    std::shared_ptr<const std::vector<float>> mask_;
    int maskSize_ = 1;
    // Procedural spectral noises: feature scales (dpi-scaled so the
    // physical character is resolution-independent) and the tone CDF.
    int noiseCellPx_ = 16;  // value-noise cell
    int fbmBasePx_ = 256;   // largest pink/brown octave
    std::shared_ptr<const std::vector<float>> noiseCdf_;
    float proceduralThreshold(int64_t x, int64_t y) const;
};

} // namespace grain::screen
