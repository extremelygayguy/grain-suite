// Stochastic resolution-independent grain: Boolean model of random
// overlapping discs (Newson et al., Delon & Desolneux).
//
// Disc positions/radii are generated per fixed spatial cell from coordinate
// hashes, so the same discs exist no matter how the image is tiled. Pixel
// values are the smooth coverage sum of nearby discs, normalized to
// zero mean and ~unit variance.
#pragma once
#include "grain/grain_model.h"

namespace grain {

struct StochasticParams {
    float density = 0.4f;     // 0.1..0.9 packing fraction
    float discMin = 1.0f;     // px
    float discMax = 8.0f;     // px
    bool colorNoise = false;
    float colorNoiseAmount = 0.3f; // 0..1, per-disc hue variation
    float amplitude = 1.0f;
    uint64_t seed = 1;
};

class Stochastic final : public GrainModel {
public:
    explicit Stochastic(StochasticParams p);
    void render(const RenderRegion& r, const float* lumaEnc,
                float* out) const override;

private:
    StochasticParams p_;
    float cellSize_;
    float discsPerCell_; // Poisson mean
    float norm_;         // 1/sqrt(expected per-pixel disc count)
};

} // namespace grain
