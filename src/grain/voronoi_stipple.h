// Voronoi stippling, after Secord's "Weighted Voronoi Stippling" (NPAR
// 2002; popularized by Mike Bostock's Observable notebook): stipple sites
// relax toward the centroids of their darkness-weighted Voronoi cells, so
// dot *distribution* follows tone — and each dot's radius comes from the
// ink mass its cell captured, so dot *size* carries tone too. The two
// collaborate: shadows pull dots close AND grow them, highlights spread
// dots out AND shrink them until they vanish.
//
// Purity: true Lloyd relaxation is a global algorithm, but a FIXED number
// of iterations has a bounded light cone — one site only ever consults
// its neighbouring cells each pass. Sites live on a hashed jittered grid
// (pure), updates are Jacobi-style (all sites advance from the previous
// iteration's positions — no in-pass ordering), and cell integrals are
// Monte-Carlo sums over per-site hashed sample sequences in a fixed
// order. A site's final position is therefore a pure function of (seed,
// cell coords, density within its cone), and lumaMarginFor() requests
// exactly that cone — tile-invariant like every other model.
#pragma once
#include <string>

#include "grain/grain_model.h"

namespace grain {

enum class VoronoiInk { Fixed, Image };

// Relax: fixed one-site-per-cell Lloyd (Secord). Adaptive: weighted
// Linde-Buzo-Gray (Deussen/Spicker, SIGGRAPH Asia 2017) — a cell whose
// darkness mass exceeds its dot's ink capacity splits in two along the
// cell's principal axis; one whose mass can't sustain the minimum dot is
// removed. Dot COUNT then carries tone beyond what size alone can.
enum class VoronoiPlacement { Relax, Adaptive };

struct VoronoiStippleParams {
    float spacing = 16.0f;   // site pitch, px — dot pitch in solid black
    int iterations = 8;      // Lloyd/LBG passes, 0..12 (0 = jittered grid)
    int samples = 32;        // Monte-Carlo samples per site per pass
    float dotScale = 1.0f;   // radius multiplier on the mass-derived size
    float minRadius = 0.5f;  // px; smaller dots are dropped (highlights open)
    float maxRadius = 0.0f;  // px; 0 = spacing (relax) / spacing/4 (adaptive)
    float jitter = 1.0f;     // initial placement jitter, 0..1
    float gamma = 1.0f;      // density response: pow(darkness, gamma)
    bool invertTone = false; // dots seek highlights instead of shadows
    VoronoiPlacement placement = VoronoiPlacement::Relax;
    float hysteresis = 0.6f;      // LBG keep-band width, fraction of dot area
    float hysteresisDelta = 0.06f; // band widening per pass (settles the field)
    VoronoiInk inkMode = VoronoiInk::Fixed;
    float ink[3] = {0.0f, 0.0f, 0.0f};
    float paper[3] = {1.0f, 1.0f, 1.0f};
    bool overpaint = false;  // dots over the photo instead of paper
    uint64_t seed = 1;
};

VoronoiInk voronoiInkFromString(const std::string& s);
VoronoiPlacement voronoiPlacementFromString(const std::string& s);

class VoronoiStipple final : public GrainModel {
public:
    explicit VoronoiStipple(VoronoiStippleParams p);
    int lumaMarginFor(int64_t imageWidth) const override;
    bool wantsColorContext() const override { return true; }
    void render(const RenderRegion& r, const float* lumaEnc,
                float* out) const override;
    // Exact whole-image path (Task 18): the plan executor solves once per
    // execution and rasterises tiles from the solution. Drafts, the crop
    // preview path and the grain plate keep render().
    bool needsGlobalSolve() const override { return true; }
    GlobalSolveEstimate estimateGlobalSolve(int64_t w, int64_t h,
                                            const GlobalSolveOptions& opt) const override;
    std::shared_ptr<GlobalSolution> solveGlobal(ImagePlaneSource& plane,
                                                int64_t w, int64_t h, int c,
                                                const GlobalSolveOptions& opt) const override;
    void renderFromSolution(const GlobalSolution& sol, const RenderRegion& r,
                            const float* lumaEnc, float* out) const override;

private:
    VoronoiStippleParams p_;
    int effIterations_ = 0; // iterations that fit the margin cap
    float maxR_ = 0.0f;     // resolved dot radius cap
};

} // namespace grain
