// GPU (Metal) solve for the Voronoi stipple's DRAFT tier — both
// placements.
//
// The GPU runs the same relaxation as the CPU — identical coordinate-hash
// sample streams, identical candidate windows, and for the adaptive (LBG)
// placement the same per-cell split/remove rules with deterministic slot
// claiming (one thread owns one cell and walks its slots in order). It
// computes in fp32, so dots land within a fraction of a pixel of the
// CPU's doubles and near-threshold split decisions may differ — exactly
// the contract of the draft tier. Refined previews, bakes, and exports
// always come from the exact CPU solve.
//
// On non-Apple platforms (or any failure) the solve returns false and
// callers fall back silently.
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
    int slots = 1;            // 1 = relax, kMaxSlots = adaptive
    bool adaptive = false;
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
    float hysteresis = 0.6f;
    float hysteresisDelta = 0.06f;
};

bool gpuVoronoiAvailable();

// Fills the cell-major slot arrays (cw*ch*slots entries). posX/posY/act/
// radius must be pre-sized by the caller; act/pos should hold the initial
// state (slot 0 jittered, others off) — the GPU takes over from there.
bool gpuVoronoiSolve(const GpuVoronoiDesc& d, const float* lumaEnc,
                     std::vector<double>& posX, std::vector<double>& posY,
                     std::vector<uint8_t>& act, std::vector<float>& radius);

} // namespace grain
