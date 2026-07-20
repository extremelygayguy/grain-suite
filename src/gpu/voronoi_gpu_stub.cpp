// Non-Apple builds: no GPU draft solve; callers fall back to the CPU.
#include "gpu/voronoi_gpu.h"

namespace grain {

bool gpuVoronoiRelaxAvailable() { return false; }

bool gpuVoronoiRelaxSolve(const GpuVoronoiDesc&, const float*,
                          std::vector<double>&, std::vector<double>&,
                          std::vector<float>&) {
    return false;
}

} // namespace grain
