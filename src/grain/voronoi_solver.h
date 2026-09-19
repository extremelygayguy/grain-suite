// Voronoi stipple cell-state solver, extracted from VoronoiStipple::render.
//
// This layer holds the *iteration maths* only: the state of one spacing cell
// (up to kMaxSlots sites), one synchronous generation step for a cell, and
// the final-mass evaluation that turns settled positions into dot radii.
// It knows nothing about an output tile, a padded window origin, a
// rasteriser or Qt. Everything it needs comes through two read-only
// interfaces:
//
//   SiteAccessor     previous-generation sites (positions/active flags)
//   DensityAccessor  the image density and per-cell "any ink?" extrema
//
// A generation is produced explicitly: solveCell() reads the PREVIOUS
// generation through a SiteAccessor and RETURNS the next generation's
// CellState for that cell; it never writes through the accessor. Synchronous
// (Jacobi) semantics follow because every cell of generation n+1 is computed
// from generation n only. Rasterisation lives in voronoi_raster.h.
//
// Data that must survive between iterations: per cell, each slot's
// {x, y, active}. Everything else (bounding boxes, cell extrema, radii) is
// derived: bounds are a pruning-only cache of the previous generation
// (SiteAccessor::cellBounds), extrema belong to the image, radii are the
// output of finalMassForCell.
//
// The arithmetic, loop order, hashing and tie-breaking are those of the
// original in-render solver, moved not rewritten. Nearest-site ties are
// broken by the lexicographic order (homeY, homeX, slot), which equals the
// original row-major flattened-index order.
#pragma once
#include <cstddef>
#include <cstdint>
#include <vector>

namespace grain {

inline constexpr double kVoronoiPi = 3.14159265358979323846;
// Sampling disc radius in spacings: must reach anywhere the site's cell
// can extend.
inline constexpr double kVoronoiSampleReach = 1.6;
// Per-iteration site movement clamp, in spacings.
inline constexpr double kVoronoiMoveClamp = 0.7;
// Adaptive (LBG) mode: at most this many stipples per spacing cell.
inline constexpr int kVoronoiMaxSlots = 4;

struct CellId {
    int64_t x = 0, y = 0;
    friend constexpr bool operator==(CellId, CellId) = default;
};

struct SiteState {
    double x = 0.0, y = 0.0;
    bool active = false;
};

// All sites homed in one spacing cell.
struct CellState {
    SiteState slot[kVoronoiMaxSlots];
};

struct CellRadii {
    float radius[kVoronoiMaxSlots] = {0, 0, 0, 0};
};

struct CellBounds {
    double minX = 0.0, minY = 0.0, maxX = 0.0, maxY = 0.0;
};

// Solver parameters, already resolved for the render (draft scaling
// applied): `spacing` is the site pitch s, and min/maxRadius are float
// exactly as the original locals were.
struct VoronoiSolverParams {
    uint64_t seed = 1;
    double spacing = 16.0;
    int samples = 32;
    float dotScale = 1.0f;
    float minRadius = 0.5f;
    float maxRadius = 16.0f;
    float jitter = 1.0f;
    bool adaptive = false;
    float hysteresis = 0.6f;
    float hysteresisDelta = 0.06f;

    int slots() const { return adaptive ? kVoronoiMaxSlots : 1; }
};

// Read-only view of one generation of site state.
class SiteAccessor {
public:
    virtual ~SiteAccessor() = default;
    // Whether the cell exists in this state's domain. Cells outside it are
    // skipped by nearest-site searches.
    virtual bool hasCell(CellId c) const = 0;
    virtual SiteState site(CellId c, int slot) const = 0;
    // Bounding box of the ACTIVE sites of a cell; false when none. Used
    // only to prune the nearest-site scan (it cannot change the winner).
    // The default derives it from site() with the original min/max order.
    virtual bool cellBounds(CellId c, CellBounds* out) const;
};

// Read-only view of the image density.
class DensityAccessor {
public:
    virtual ~DensityAccessor() = default;
    // Ink density (>= 0) at a global position, with tone inversion and
    // gamma already applied.
    virtual double density(double gx, double gy) const = 0;
    // Whether density can be non-zero anywhere in this cell (from complete
    // per-cell source extrema). Must be true unless the cell is known to be
    // pure paper.
    virtual bool cellHasInk(CellId c) const = 0;
};

struct SiteStats {
    double mass = 0.0, cx = 0.0, cy = 0.0, area = 0.0;
    double mxx = 0.0, mxy = 0.0, myy = 0.0;
};

// Initial state: slot 0 of the cell holds the hashed-jitter site.
CellState initialCellState(const VoronoiSolverParams& p, CellId cell);

// One Monte-Carlo pass over a site's sampling disc for the hashed sample
// stream `stream`.
SiteStats evaluateSite(const VoronoiSolverParams& p, CellId home, int slot,
                       uint64_t stream, const SiteAccessor& old,
                       const DensityAccessor& density);

// Generation step: the next-generation state of `cell` from the previous
// generation `old`. `iteration` is 1-based and is the sample stream id.
CellState solveCell(const VoronoiSolverParams& p, int iteration, CellId cell,
                    const SiteAccessor& old, const DensityAccessor& density);

// Final mass evaluation at the settled positions -> dot radii. Uses sample
// stream `iterations + 1`, also when iterations == 0.
CellRadii finalMassForCell(const VoronoiSolverParams& p, int iterations,
                           CellId cell, const SiteAccessor& settled,
                           const DensityAccessor& density);

// ---------------------------------------------------------------------------
// In-memory adapters reproducing the original window-shaped solve. This is
// the backing store Task 17 replaces; the solver functions above do not
// depend on it.
// ---------------------------------------------------------------------------
struct WindowGeometry {
    int64_t cx0 = 0, cy0 = 0; // global index of the first cell
    int cw = 0, ch = 0;       // cells across / down
    size_t cellCount() const { return static_cast<size_t>(cw) * ch; }
    bool contains(CellId c) const {
        return c.x >= cx0 && c.x < cx0 + cw && c.y >= cy0 && c.y < cy0 + ch;
    }
    size_t index(CellId c) const {
        return static_cast<size_t>(c.y - cy0) * cw + static_cast<size_t>(c.x - cx0);
    }
};

class WindowSiteField final : public SiteAccessor {
public:
    WindowSiteField() = default;
    explicit WindowSiteField(WindowGeometry g);
    const WindowGeometry& geometry() const { return g_; }
    CellState& cell(CellId c) { return cells_[g_.index(c)]; }
    const CellState& cell(CellId c) const { return cells_[g_.index(c)]; }
    // Recomputes the pruning bounds; call after the last write.
    void rebuildBounds(int slots);

    bool hasCell(CellId c) const override { return g_.contains(c); }
    SiteState site(CellId c, int slot) const override {
        return cells_[g_.index(c)].slot[slot];
    }
    bool cellBounds(CellId c, CellBounds* out) const override;

private:
    WindowGeometry g_;
    std::vector<CellState> cells_;
    std::vector<CellBounds> bounds_;
    std::vector<uint8_t> boundsAny_;
};

// Density of a padded encoded-luma window (edge-clamped), with per-cell
// extrema over that window.
struct LumaWindow {
    const float* luma = nullptr;
    int64_t px0 = 0, py0 = 0; // global position of luma[0]
    int pw = 0, ph = 0, stride = 0;
};

class LumaWindowDensity final : public DensityAccessor {
public:
    LumaWindowDensity(const LumaWindow& w, const WindowGeometry& g,
                      double spacing, float gamma, bool invertTone);
    double density(double gx, double gy) const override;
    bool cellHasInk(CellId c) const override;

private:
    LumaWindow w_;
    WindowGeometry g_;
    float gamma_;
    bool invert_;
    std::vector<float> cellMin_, cellMax_;
};

WindowSiteField initialWindowState(const VoronoiSolverParams& p,
                                   const WindowGeometry& g);
// One synchronous generation: `next` is built from `old` only.
WindowSiteField solveWindowIteration(const VoronoiSolverParams& p,
                                     int iteration, const WindowSiteField& old,
                                     const DensityAccessor& density);
// iterations >= 0 generations from the initial state.
WindowSiteField solveWindow(const VoronoiSolverParams& p,
                            const WindowGeometry& g, int iterations,
                            const DensityAccessor& density);
// Radii indexed like the field's cells (row-major, one CellRadii per cell).
std::vector<CellRadii> finalWindowRadii(const VoronoiSolverParams& p,
                                        int iterations,
                                        const WindowSiteField& settled,
                                        const DensityAccessor& density);

} // namespace grain
