// Crystallographic grain: stochastic silver-halide emulsion simulation.
//
// After Aurélien Pierre, "Stochastic photographic grain synthesis from
// crystallographic structure simulation" (2023). Instead of adding noise,
// the model *reconstructs* the image from simulated crystal deposits:
//  - polygonal crystal kernels (3-10 vertices, weighted toward hexagonal
//    habits; log-normal size distribution, as in real emulsions),
//  - N independent emulsion layers, each a sparse binary crystal field,
//  - per-pixel "development" probability proportional to exposure
//    (luminance, EV-shiftable via `sensitivity`),
//  - a print blend: shadows show the crystal reconstruction, highlights
//    stay clean — matching how silver prints actually behave.
//
// Adaptation for this engine: crystal geometry is generated per fixed
// spatial cell from coordinate hashes (pure function of position + seed),
// development is decided per pixel from local luminance, and the original's
// global exposure compensation is replaced by a deterministic constant
// (computed from the coverage model at mid-gray), so rendering stays
// seam-free and bit-identical for any tile size.
#pragma once
#include "grain/grain_model.h"

namespace grain {

struct CrystalParams {
    float grainSize = 1.6f;    // median crystal circumradius, px
    float variability = 0.25f; // log-normal sigma of crystal size
    int nLayers = 6;           // emulsion layers through the gelatin depth
    float filling = 0.5f;      // per-layer coverage fraction at full exposure
    float sensitivity = 0.0f;  // EV shift of the seeding/development map
    float amplitude = 1.0f;
    uint64_t seed = 1;
};

class Crystal final : public GrainModel {
public:
    explicit Crystal(CrystalParams p);
    void render(const RenderRegion& r, const float* lumaEnc,
                float* out) const override;

private:
    CrystalParams p_;
    float maxRadius_;     // clamp for log-normal sizes (bounds cell margin)
    float cellSize_;
    float crystalsPerCell_;
    float lambdaArea_;    // -ln(1 - filling): Boolean-model coverage rate
};

} // namespace grain
