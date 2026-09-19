// Voronoi stipple cell-state solver, extracted from VoronoiStipple::render.
//
// The relaxation evolves a *cell state*: for every global spacing cell, up to
// kMaxSlots stipple sites (position + active flag). One iteration is a
// synchronous (Jacobi) update -- every cell's next state is a pure function
// of the previous generation's state of the cells around it, the source
// density, the seed and the iteration number. Nothing here knows about an
// output tile, a raster, ink colours or storage: it reads the previous
// generation and the source only through the two accessor interfaces below,
// so the same solver can run over a padded region held in memory (the
// adapter at the bottom, which reproduces the legacy region-local render) or,
// later, over paged global state.
//
// What must survive from one iteration to the next: SiteState{x, y, active}
// per (cell, slot). Everything else is derived (cell bounding boxes of the
// live sites, rebuilt per generation) or output-only (radius, buckets, ink,
// pixels).
//
// All arithmetic is the original CPU double arithmetic, moved not
// reassociated. No Qt, no output-tile origin, no shared mutable RNG: every
// random value is a coordinate hash of (seed, cell, stream, slot, sample).
#pragma once
#include <cstdint>
#include <vector>

namespace grain::voronoi {

constexpr double kPi = 3.14159265358979323846;
// Sampling disc radius in spacings: must reach anywhere the site's cell can
// extend.
constexpr double kSampleReach = 1.6;
// Per-iteration site movement clamp, in spacings.
constexpr double kMoveClamp = 0.7;
// Adaptive (LBG) mode: at most this many stipples per spacing cell.
constexpr int kMaxSlots = 4;

struct CellId {
    int64_t x = 0, y = 0;
};
inline bool operator==(CellId a, CellId b) { return a.x == b.x && a.y == b.y; }
// Global site order: lexicographic (homeY, homeX, slot). This is exactly the
// order a row-major window flattens to, but independent of any window.
inline bool cellLess(CellId a, CellId b) {
    return a.y != b.y ? a.y < b.y : a.x < b.x;
}

struct SiteState {
    double x = 0.0, y = 0.0;
    bool active = false;
};
struct CellState {
    SiteState slot[kMaxSlots];
};

struct SolverParams {
    uint64_t seed = 1;
    double spacing = 16.0; // effective spacing s, px (already draft-scaled)
    int slots = 1;         // 1 (relax) or kMaxSlots (adaptive)
    bool adaptive = false;
    int iterations = 8;    // effective iterations
    int samples = 32;      // Monte-Carlo samples per site per pass
    // Field types match the originals: several expressions mix float and
    // double, and changing a type would change rounding.
    float jitter = 1.0f;
    float dotScale = 1.0f;
    float minRadius = 0.5f; // already draft-scaled
    float maxRadius = 16.0f;
    float hysteresis = 0.6f;
    float hysteresisDelta = 0.06f;
    float gamma = 1.0f;
    bool invertTone = false;
};

// Tone density of an encoded-luma sample: the one expression shared by the
// region-local adapter and the global solve.
double densityOfLuma(float encodedLuma, const SolverParams& p);

// Hash stream id of Monte-Carlo sample k of (stream, slot).
inline uint64_t sampleStreamId(uint64_t stream, int slot, int k) {
    return (stream * kMaxSlots + static_cast<uint64_t>(slot)) * 1024 +
           static_cast<uint64_t>(k);
}
// The final mass pass uses stream iterations + 1, even for 0 iterations.
inline uint64_t finalMassStream(int iterations) {
    return static_cast<uint64_t>(iterations) + 1;
}

// Read-only view of one generation of cell state.
class SiteAccessor {
public:
    virtual ~SiteAccessor() = default;
    // Whether the cell exists in this field (legacy: inside the padded
    // window). Cells that don't exist contribute no candidates.
    virtual bool hasCell(CellId c) const = 0;
    virtual SiteState site(CellId c, int slot) const = 0;
    // Bounding box of the cell's ACTIVE sites; false when it has none.
    virtual bool activeBounds(CellId c, double* minX, double* minY,
                              double* maxX, double* maxY) const = 0;
};

// Read-only global source: tone density and per-source-cell luma extrema.
class DensityAccessor {
public:
    virtual ~DensityAccessor() = default;
    // Density in [0,1] at a global position (gamma / invert applied).
    virtual double density(double gx, double gy) const = 0;
    // Encoded-luma extrema over the source cell; false when the cell isn't
    // covered by the source (legacy adapter: outside the padded window --
    // skipped, exactly as before). A global accessor must answer for every
    // cell rather than let missing cells read as blank.
    virtual bool cellExtrema(CellId c, float* mn, float* mx) const = 0;
};

// Site position that starts every cell: slot 0, hashed jitter.
SiteState initialSite(CellId c, const SolverParams& p);

// One synchronous iteration (1-based `iteration`) for one cell: reads the
// previous generation `old` and the source, returns the cell's next state.
// Slots are processed in order; a split claims the lowest slot free in both
// generations.
CellState solveCell(int iteration, CellId cell, const SiteAccessor& old,
                    const DensityAccessor& src, const SolverParams& p);

// Final mass pass for one cell at its settled positions (stream
// finalMassStream(iterations)): dot radius per slot, 0 for inactive slots.
struct CellRadii {
    float radius[kMaxSlots] = {0.0f, 0.0f, 0.0f, 0.0f};
};
CellRadii finalMassForCell(CellId cell, const SiteAccessor& settled,
                           const DensityAccessor& src, const SolverParams& p);

// ---- In-memory region-local adapter --------------------------------------
// Reproduces the legacy per-region operation: a padded window of encoded
// luma, cells covering it, run to completion. Used by extraction tests and as
// the reference for the global adapters.
struct RegionGeometry {
    int64_t x0 = 0, y0 = 0; // core region origin, global px
    int w = 0, h = 0;       // core region size
    int margin = 0;         // luma context padding per side
    int stride = 0;         // luma row stride
    const float* lumaEnc = nullptr;
};

struct RegionSolution {
    int64_t cx0 = 0, cy0 = 0; // first window cell
    int cw = 0, ch = 0;       // window cells
    int slots = 1;
    // Flat, row-major over (cellY, cellX, slot): site i of cell (cx, cy),
    // slot sl is ((cy - cy0) * cw + (cx - cx0)) * slots + sl.
    std::vector<double> posX, posY;
    std::vector<uint8_t> act;
    std::vector<float> radius;
};

RegionSolution solveRegionLocal(const SolverParams& p, const RegionGeometry& g);

} // namespace grain::voronoi
