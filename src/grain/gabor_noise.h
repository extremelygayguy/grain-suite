// Gabor noise, after Lagae, Lefebvre, Drettakis & Dutré, "Procedural Noise
// using Sparse Gabor Convolution" (SIGGRAPH 2009).
//
// A Gabor kernel is a Gaussian bell multiplied by a cosine wave: a blob with
// stripes through it, of a chosen frequency and direction. Scatter those
// kernels at random positions with random weights and sum them, and you get
// noise whose power spectrum you control EXACTLY — a Gaussian bump in the
// frequency plane at a chosen frequency and orientation.
//
// What that buys over the spectral model already here: spectral synthesis
// shapes an FFT of a whole block, so its orientation control is a global
// stretch of the spectrum. Gabor noise is a SPARSE SUM OF INDIVIDUAL
// IMPULSES, so the texture is made of discrete fibres you can see — the
// character of paper fibre, brush marks, or the directional scrape of a
// scanner — rather than a smoothly filtered field. It is also evaluated
// point-by-point with no block structure at all.
//
// Purity: impulses live in a fixed lattice of cells and are regenerated from
// each cell's coordinates, so a point's value depends only on (seed,
// position). No tile, no block, no repeat, and bit-identical across tiles.
#pragma once
#include <cstdint>

#include "grain/grain_model.h"

namespace grain {

struct GaborNoiseParams {
    float featureSize = 6.0f;   // px across one kernel's envelope
    float frequency = 0.35f;    // cycles per feature size: stripe pitch
    float angleDeg = 0.0f;      // stripe direction
    // 0 = every impulse takes the same direction (strongly fibrous);
    // 1 = directions uniformly random (isotropic speckle).
    float orientationSpread = 0.0f;
    float impulses = 6.0f;      // impulses per kernel area: sparse..dense
    float amplitude = 1.0f;
    uint64_t seed = 1;
};

class GaborNoise final : public GrainModel {
public:
    explicit GaborNoise(GaborNoiseParams p);
    void render(const RenderRegion& r, const float* lumaEnc,
                float* out) const override;

private:
    GaborNoiseParams p_;
    float norm_ = 1.0f; // analytic std of the sum, for unit-variance output
};

} // namespace grain
