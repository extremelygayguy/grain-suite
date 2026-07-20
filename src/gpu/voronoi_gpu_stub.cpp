// Non-Apple builds: no GPU draft solve; callers fall back to the CPU.
#include "gpu/voronoi_gpu.h"

namespace grain {

bool gpuVoronoiAvailable() { return false; }

bool gpuVoronoiSolve(const GpuVoronoiDesc&, const float*,
                     std::vector<double>&, std::vector<double>&,
                     std::vector<uint8_t>&, std::vector<float>&) {
    return false;
}

} // namespace grain
