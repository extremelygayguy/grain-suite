// Wavelet noise, after Cook & DeRose, "Wavelet Noise" (SIGGRAPH 2005).
//
// The problem it solves: band-limited-ness. Perlin-style noise is not
// actually confined to one octave — it leaks energy above and below its
// nominal band — so when you scale it, detail either aliases into moire or
// fades out early. FFT-synthesised noise has the opposite failure: sharp
// spectral cutoffs ring in the spatial domain.
//
// Wavelet noise is built to have NO low-frequency content at all. Fill a tile
// with white noise, downsample it, upsample it back, and subtract: what is
// left is exactly the half-octave the coarse version could not represent.
// The result is genuinely band-limited with no ringing, so bands can be
// summed at any scale and the texture holds its character at any enlargement
// — which is the whole point for a print that will be looked at from across
// a room and from six inches.
//
// Purity: the band-limited tile is generated once from the layer seed and
// then read with wrap-around, so a value depends only on (seed, position) and
// tiles are bit-identical. The tile does repeat — that is inherent to the
// construction — but because the low band has been removed there is no
// large-scale structure to notice, which is precisely why this construction
// tiles well where an FFT of pink noise does not.
#pragma once
#include <cstdint>
#include <vector>

#include "grain/grain_model.h"

namespace grain {

struct WaveletNoiseParams {
    float featureSize = 3.0f; // px across the finest band's features
    int octaves = 3;          // bands summed
    float lacunarity = 2.0f;  // feature size divisor per band
    float gain = 0.5f;        // amplitude multiplier per band
    float amplitude = 1.0f;
    uint64_t seed = 1;
};

class WaveletNoise final : public GrainModel {
public:
    explicit WaveletNoise(WaveletNoiseParams p);
    void render(const RenderRegion& r, const float* lumaEnc,
                float* out) const override;

private:
    // Quadratic B-spline reconstruction of the tile at a continuous point.
    float evalTile(float x, float y) const;

    WaveletNoiseParams p_;
    std::vector<float> tile_;
    int n_ = 128;      // tile edge, even by construction
    float norm_ = 1.0f; // brings the summed bands to ~unit std
};

} // namespace grain
