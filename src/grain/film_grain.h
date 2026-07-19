// Film grain: signal-dependent, tone-modulated dye-cloud model.
//
// Smooth lattice ("value") noise at the dye-cloud pitch gives blob-shaped
// grains; amplitude is modulated by a tone curve peaking in the midtones,
// matching the response of color negative stock. Separate luma field plus
// two chroma fields scaled by colorSaturation.
#pragma once
#include <string>

#include "core/curve.h"
#include "grain/grain_model.h"

namespace grain {

struct FilmGrainParams {
    std::string stockProfile = "custom"; // kodakPortra400, ilfordHp5, ...
    float iso = 400.0f;                  // 50..6400, scales amplitude
    float grainSizeUm = 2.5f;            // dye-cloud diameter, 1..50 um
    // Pixel pitch override; 0 = derive from grainSizeUm assuming the image
    // spans a 36mm-wide frame (grainSizePx = um * imageWidth / 36000).
    float grainSizePx = 0.0f;
    float colorSaturation = 0.5f;        // 0..1 chroma grain vs luma grain
    float amplitude = 1.0f;              // master strength multiplier
    Curve toneCurve;                     // empty = midtone peak default
    uint64_t seed = 1;
};

class FilmGrain final : public GrainModel {
public:
    explicit FilmGrain(FilmGrainParams p);
    void render(const RenderRegion& r, const float* lumaEnc,
                float* out) const override;

    // Fills profile-specific defaults (grain size, base amplitude, color
    // saturation, tone peak) for known stock names; no-op for "custom".
    static void applyStockProfile(FilmGrainParams& p);

private:
    FilmGrainParams p_;
    float baseAmp_;
};

} // namespace grain
