// Bounded, paged, global storage for Voronoi solver state.
//
// The solver (voronoi_solver.h) reads one generation of cell state through
// SiteAccessor and produces the next one cell by cell. At small spacing on a
// large image there are ~1e8 home cells, so neither generation can live in
// RAM. This store keeps them in scratch files behind small LRU page caches:
// resident memory is bounded by the configured cache budget and is
// independent of the number of cells.
//
// It reuses the byte-backend abstraction from raster_store.h (sparse,
// checked, RAII-owned scratch files; fake in-memory backend for tests) but
// NOT RasterStore: cell state is structured doubles plus flags, not image
// samples, so it has its own typed records with an explicit on-disk layout.
//
// Layout (all little-endian scalars, no C++ struct padding):
//   state record (68 B): 4 slots x { x: f64, y: f64, active: u8 }
//   radius record (16 B): 4 x f32 dot radius
//   extrema record (9 B): { set: u8, min: f32, max: f32 }
// An all-zero record is the natural default: inactive sites, radius 0, and
// "no extrema recorded" (read back as min 1 / max 0, i.e. blank -- the
// initial accumulator of the legacy extrema pass).
//
// Addressing: cells are addressed by global CellId inside a rectangular
// CellDomain (negative indices allowed). The domain is tiled into
// pageEdge x pageEdge blocks of cells (keeping the solver's 5x5 cell
// neighbourhoods on few pages); a cell's backing offset is a pure checked
// function of (cell - domainOrigin), never of an output tile.
//
// Generations: current() is a stable read-only SiteAccessor for the
// generation being iterated; writeNext() writes the other generation, which
// cannot be observed until swapGenerations() (an O(1) flip that requires the
// whole domain to have been written, since a stale cell would otherwise leak
// state from two generations ago). Access is internally locked, so cells of
// one iteration may be solved concurrently.
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "core/raster_store.h"
#include "grain/voronoi_solver.h"

namespace grain::voronoi {

constexpr size_t kStateRecordBytes = 4 * 17;
constexpr size_t kRadiusRecordBytes = 4 * 4;
constexpr size_t kExtremaRecordBytes = 9;

// Inclusive rectangle of existing cells. Cells outside it do not exist
// (distinct from existing-but-inactive cells inside it).
struct CellDomain {
    int64_t cx0 = 0, cy0 = 0, cx1 = -1, cy1 = -1;
    bool contains(CellId c) const {
        return c.x >= cx0 && c.x <= cx1 && c.y >= cy0 && c.y <= cy1;
    }
    uint64_t width() const;     // checked; throws on empty/overflow
    uint64_t height() const;
    uint64_t cellCount() const; // checked
};

// One paged plane of fixed-size records over a CellDomain.
class CellPlane {
public:
    CellPlane(const CellDomain& domain, size_t recordBytes, int pageEdge,
              uint64_t cacheBudgetBytes, std::unique_ptr<RasterStoreBackend> backend);

    const CellDomain& domain() const { return domain_; }
    size_t recordBytes() const { return recordBytes_; }
    int pageEdge() const { return pageEdge_; }
    bool contains(CellId c) const { return domain_.contains(c); }

    // Throw std::out_of_range for cells outside the domain, and propagate
    // any backend error (no blank fallback).
    void read(CellId c, uint8_t* record) const;
    void write(CellId c, const uint8_t* record);
    void flush();

    uint64_t backingBytes() const { return backingBytes_; }
    uint64_t pageBytes() const { return pageBytes_; }
    uint64_t cacheBudgetBytes() const { return cacheBudgetBytes_; }
    // Resident cache bytes; never exceeds the budget plus one page.
    uint64_t residentBytes() const;

    static uint64_t backingBytesFor(const CellDomain& d, size_t recordBytes, int pageEdge);

private:
    struct Page {
        std::vector<uint8_t> bytes;
        bool dirty = false;
        std::list<uint64_t>::iterator lruIt;
    };
    struct Location {
        uint64_t pageIndex;
        uint64_t inner; // byte offset of the record inside its page
    };
    Location locate(CellId c) const;
    Page& fetch(uint64_t pageIndex) const; // caller holds mu_
    void evictIfOverBudget() const;

    CellDomain domain_;
    size_t recordBytes_;
    int pageEdge_;
    uint64_t cacheBudgetBytes_;
    uint64_t pagesX_ = 0, pagesY_ = 0;
    uint64_t pageBytes_ = 0, backingBytes_ = 0;
    std::unique_ptr<RasterStoreBackend> backend_;

    mutable std::mutex mu_;
    mutable std::list<uint64_t> lru_;
    mutable std::unordered_map<uint64_t, Page> cache_;
    mutable uint64_t residentBytes_ = 0;
};

using BackendFactory = std::function<std::unique_ptr<RasterStoreBackend>()>;

struct StateStoreConfig {
    int pageEdge = 16;                        // cells per page side
    uint64_t cacheBytesPerPlane = 32ull << 20; // each plane's resident budget
    BackendFactory backendFactory;            // default: RAII temp files
};

struct StateStoreEstimate {
    uint64_t scratchBytes = 0;  // both generations + radius + extrema planes
    uint64_t residentBytes = 0; // upper bound: every plane's cache + 1 page
};
// Pure arithmetic (checked); allocates nothing.
StateStoreEstimate estimateStateStoreBytes(const CellDomain& d, int pageEdge,
                                           uint64_t cacheBytesPerPlane);

class VoronoiStateStore {
public:
    VoronoiStateStore(const CellDomain& domain, int slots,
                      const StateStoreConfig& cfg = {});
    VoronoiStateStore(const VoronoiStateStore&) = delete;
    VoronoiStateStore& operator=(const VoronoiStateStore&) = delete;

    const CellDomain& domain() const { return domain_; }
    int slots() const { return slots_; }

    // Read-only view of the generation being iterated. The reference is
    // stable across swapGenerations(): it always reads the current one.
    const SiteAccessor& current() const { return currentView_; }

    // Procedural start state written into the current generation: slot 0 of
    // every cell is initialSite(), other slots inactive. Streams page by
    // page; nothing proportional to the grid is held in RAM.
    void fillInitial(const SolverParams& p);

    // Writes one cell of the NEXT generation (any order; each cell exactly
    // once per generation). Invisible to current() until swapGenerations().
    void writeNext(CellId c, const CellState& state);
    // Makes the written generation current. O(1); throws std::logic_error
    // unless every cell of the domain was written since the last swap.
    void swapGenerations();

    // Final dot radii (separate plane, not part of either generation).
    void writeRadii(CellId c, const CellRadii& r);
    CellRadii radii(CellId c) const;

    // Source luma extrema per cell (feeds DensityAccessor::cellExtrema).
    void setCellExtrema(CellId c, float mn, float mx);
    bool cellExtrema(CellId c, float* mn, float* mx) const;

    // Visits every cell in page-blocked order (cache friendly). Use this,
    // not row-major loops, for sweeps over large domains.
    void forEachCellPageBlocked(const std::function<void(CellId)>& fn) const;

    uint64_t residentBytes() const;
    uint64_t backingBytes() const;

private:
    class CurrentView final : public SiteAccessor {
    public:
        explicit CurrentView(const VoronoiStateStore& s) : store_(s) {}
        bool hasCell(CellId c) const override { return store_.domain_.contains(c); }
        SiteState site(CellId c, int slot) const override;
        bool activeBounds(CellId c, double* minX, double* minY, double* maxX,
                          double* maxY) const override;

    private:
        const VoronoiStateStore& store_;
    };

    // Decoded copy of a current-generation cell from a small per-thread
    // cache. The current generation is immutable between swaps, and every
    // swap/fill takes a new process-unique epoch, so entries can never go
    // stale. Purely an accelerator: same bytes, same decoding.
    CellState currentCell(CellId c) const;
    static uint64_t nextEpoch();

    CellPlane& currentPlane() const { return *gen_[cur_]; }
    CellPlane& nextPlane() const { return *gen_[1 - cur_]; }

    CellDomain domain_;
    int slots_;
    StateStoreConfig cfg_;
    std::unique_ptr<CellPlane> gen_[2];
    int cur_ = 0;
    std::unique_ptr<CellPlane> radii_, extrema_;
    std::atomic<uint64_t> nextWrites_{0};
    std::atomic<uint64_t> epoch_{0};
    uint64_t cellCount_ = 0;
    CurrentView currentView_;
};

// DensityAccessor over the store's persisted extrema plus a supplied global
// density function (the source-image sampler; owned by the caller).
class PagedDensity final : public DensityAccessor {
public:
    PagedDensity(const VoronoiStateStore& store,
                 std::function<double(double, double)> densityFn)
        : store_(store), densityFn_(std::move(densityFn)) {}
    double density(double gx, double gy) const override { return densityFn_(gx, gy); }
    bool cellExtrema(CellId c, float* mn, float* mx) const override {
        return store_.cellExtrema(c, mn, mx);
    }

private:
    const VoronoiStateStore& store_;
    std::function<double(double, double)> densityFn_;
};

} // namespace grain::voronoi
