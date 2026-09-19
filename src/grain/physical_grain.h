// Physically-realistic film grain after Newson, Faraj, Delon & Galerne,
// "Realistic Film Grain Rendering" (IPOL 2017; doi 10.5201/ipol.2017.192),
// which formalises the model of Newson et al.
//
// Film is silver halide grains scattered through an emulsion. The model is
// an INHOMOGENEOUS BOOLEAN MODEL: grain centres fall as a Poisson process in
// the continuous plane, each grain is a disc of random radius, and a point is
// "exposed" if any disc covers it. The Poisson density at a point is chosen
// so the probability of coverage equals the local image tone:
//
//     P(covered) = 1 - exp(-lambda * E[pi r^2]) = u
//     =>  lambda(y) = log(1 / (1 - u(y))) / (pi * (mu_r^2 + sigma_r^2))
//
// so from far enough away the grain averages back to the photograph. What is
// actually rendered is that binary field seen through a Gaussian (the
// enlarger and the eye), evaluated by Monte Carlo: N points are drawn around
// each output pixel and the fraction covered is the pixel's value.
//
// Why it belongs here: the field is defined in CONTINUOUS space, so it can be
// evaluated at any resolution — the grain is a property of the film, not of
// the file. That is the same invariant the rest of this engine keeps, and it
// is what lets one look hold from a test file to a wall-sized print.
//
// Purity: the paper's "pixel-wise" algorithm partitions the plane into cells
// and regenerates each cell's grains on demand from the cell's coordinates,
// precisely so nothing has to be stored. That maps onto hashCoords directly,
// so output is a pure function of (seed, global position) and tiles are
// bit-identical, exactly like every other model here.
#pragma once
#include <cstdint>

#include "grain/grain_model.h"

namespace grain {

struct PhysicalGrainParams {
    // Mean grain DIAMETER in microns on a 36mm-wide frame, matching the
    // film-grain model's honest sizing: the same number describes the same
    // physical grain whatever the file's pixel dimensions.
    float grainSizeUm = 2.2f;
    // Radius spread as a fraction of the mean (the paper's sigma_r / mu_r).
    // 0 = every grain identical; larger mixes fine and coarse grains.
    float sizeVariation = 0.25f;
    // Monte Carlo samples per output pixel. More is smoother and slower;
    // this is the model's whole cost knob.
    int samples = 6;
    // Std dev of the Gaussian the binary field is viewed through, in OUTPUT
    // pixels — the enlarger and the eye. The paper's default is 0.8.
    float filterSigma = 0.8f;
    float amplitude = 1.0f; // 1 = the model's own, physically-correct strength
    uint64_t seed = 1;
};

// Pure helpers shared by the renderer and its coordinate/support assertions.
// The nearest-pixel helper rounds in the global output-raster coordinate
// system; callers subtract a tile origin only after this operation.
int64_t physicalGrainNearestGlobalPixel(double inputCoordinate,
                                        double renderScale);
int physicalGrainLumaMargin(const PhysicalGrainParams& params,
                            int64_t imageWidth,
                            double renderScale = 1.0);

class PhysicalGrain final : public GrainModel {
public:
    explicit PhysicalGrain(PhysicalGrainParams p);
    int lumaMarginFor(int64_t imageWidth) const override;
    void render(const RenderRegion& r, const float* lumaEnc,
                float* out) const override;

private:
    // Mean grain radius in full-resolution input pixels, for an image of this
    // width; everything else derives from it.
    float radiusPx(int64_t imageWidth) const;

    PhysicalGrainParams p_;
};

} // namespace grain
