// GPU (Metal) solve for the Voronoi stipple's DRAFT tier.
//
// The GPU runs the same relaxation as the CPU — identical coordinate-hash
// sample sequences, identical candidate windows — but in fp32, so dot
// positions land within a fraction of a pixel of the CPU's doubles rather
// than bit-identically. That is exactly the contract of the draft tier
// (drafts are already decimated approximations); the exact CPU solve
// remains the only source of refined previews, bakes, and exports.
//
// Only the Relax placement is implemented; adaptive (LBG) drafts fall
// back to the CPU. On non-Apple platforms (or any failure) the solve
// returns false and callers fall back silently.
#pragma once
#include <cstdint>
#include <vector>

namespace grain {

struct GpuVoronoiDesc {
    int64_t px0 = 0, py0 = 0; // density window origin, global pixels
    int pw = 0, ph = 0;       // window size
    int stride = 0;           // row stride of lumaEnc
    int64_t cx0 = 0, cy0 = 0; // cell grid origin, global cells
    int cw = 0, ch = 0;       // cell grid size
    float spacing = 16.0f;
    int iterations = 0;
    int samples = 32;
    uint64_t seed = 1;
    float gamma = 1.0f;
    bool invertTone = false;
    float jitter = 1.0f;
    float dotScale = 1.0f;
    float minRadius = 0.5f;
    float maxRadius = 16.0f;
    float sampleReach = 1.6f;
    float moveClamp = 0.7f;
};

bool gpuVoronoiRelaxAvailable();

// Fills the cell-major (one site per cell) arrays; returns false on any
// failure. posX/posY/radius must be sized cw*ch by the caller.
bool gpuVoronoiRelaxSolve(const GpuVoronoiDesc& d, const float* lumaEnc,
                          std::vector<double>& posX,
                          std::vector<double>& posY,
                          std::vector<float>& radius);

} // namespace grain
