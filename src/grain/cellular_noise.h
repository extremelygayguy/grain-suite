// Cellular (Worley) noise, after Steven Worley, "A Cellular Texture Basis
// Function" (SIGGRAPH 1996).
//
// Scatter feature points through the plane; at any position measure the
// distance to the nearest point (F1), the second nearest (F2), and so on.
// Each measure is a different texture: F1 alone gives rounded blobs bulging
// out of each point, while F2-F1 goes to zero exactly on the boundary
// between two points and rises away from it — drawing the CELL WALLS. That
// is the crazed, crystalline web of reticulated emulsion, drying-mud cracks,
// or clumped developer, and nothing else in this stack makes that mark.
//
// The Voronoi stipple layer solves a related geometry, but for a different
// purpose: it relaxes points to place DOTS. This evaluates the distance
// field itself as a continuous texture, which is a different look entirely.
//
// Purity: feature points are generated per fixed cell from the cell's
// coordinates, so the field is a pure function of (seed, position) and tiles
// are bit-identical. Metric and combination are chosen per layer; the mean
// and spread of the chosen combination are measured once at construction
// with a fixed internal seed, so the zero-mean centring is a constant rather
// than anything derived from the region being rendered.
#pragma once
#include <cstdint>
#include <string>

#include "grain/grain_model.h"

namespace grain {

// Which distance combination is evaluated.
enum class CellularFeature {
    F2minusF1, // cell walls — the crazed web
    F1,        // rounded blobs around each point
    F2,        // softer, overlapping pools
};

// Distance metric: Euclidean rounds the cells, Manhattan squares them off,
// Chebyshev makes them boxy.
enum class CellularMetric { Euclidean, Manhattan, Chebyshev };

CellularFeature cellularFeatureFromString(const std::string& s);
CellularMetric cellularMetricFromString(const std::string& s);

struct CellularNoiseParams {
    float cellSize = 8.0f; // px between feature points on average
    CellularFeature feature = CellularFeature::F2minusF1;
    CellularMetric metric = CellularMetric::Euclidean;
    float jitter = 1.0f;   // 0 = a rigid lattice, 1 = fully scattered
    float amplitude = 1.0f;
    uint64_t seed = 1;
};

class CellularNoise final : public GrainModel {
public:
    explicit CellularNoise(CellularNoiseParams p);
    void render(const RenderRegion& r, const float* lumaEnc,
                float* out) const override;

private:
    // The chosen feature at a point given in CELL units.
    float featureAt(float cxf, float cyf) const;

    CellularNoiseParams p_;
    float mean_ = 0.0f; // measured once, so centring is scale-free
    float norm_ = 1.0f;
};

} // namespace grain
