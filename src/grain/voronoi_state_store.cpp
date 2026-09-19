#include "grain/voronoi_state_store.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <limits>
#include <string>
#include <stdexcept>

#include "core/render_budget.h"

namespace grain::voronoi {

namespace {

// ---- explicit little-endian scalar serialization ------------------------

void putU64(uint8_t* p, uint64_t v) {
    for (int i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}
uint64_t getU64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i) v |= static_cast<uint64_t>(p[i]) << (8 * i);
    return v;
}
void putU32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}
uint32_t getU32(const uint8_t* p) {
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= static_cast<uint32_t>(p[i]) << (8 * i);
    return v;
}
void putF64(uint8_t* p, double v) { putU64(p, std::bit_cast<uint64_t>(v)); }
double getF64(const uint8_t* p) { return std::bit_cast<double>(getU64(p)); }
void putF32(uint8_t* p, float v) { putU32(p, std::bit_cast<uint32_t>(v)); }
float getF32(const uint8_t* p) { return std::bit_cast<float>(getU32(p)); }

constexpr size_t kSlotBytes = 17; // f64 x, f64 y, u8 active

void putSlot(uint8_t* rec, int slot, const SiteState& s) {
    uint8_t* p = rec + static_cast<size_t>(slot) * kSlotBytes;
    putF64(p, s.x);
    putF64(p + 8, s.y);
    p[16] = s.active ? 1 : 0;
}
SiteState getSlot(const uint8_t* rec, int slot) {
    const uint8_t* p = rec + static_cast<size_t>(slot) * kSlotBytes;
    return SiteState{getF64(p), getF64(p + 8), p[16] != 0};
}

uint64_t diffU(int64_t hi, int64_t lo) {
    return static_cast<uint64_t>(hi) - static_cast<uint64_t>(lo); // hi >= lo
}

uint64_t ceilDiv(uint64_t a, uint64_t b) { return a / b + (a % b != 0 ? 1 : 0); }

} // namespace

// ---- CellDomain ---------------------------------------------------------

uint64_t CellDomain::width() const {
    if (cx1 < cx0) throw std::invalid_argument("CellDomain: empty");
    const uint64_t d = diffU(cx1, cx0);
    if (d == std::numeric_limits<uint64_t>::max())
        throw std::overflow_error("CellDomain: width overflow");
    return d + 1;
}
uint64_t CellDomain::height() const {
    if (cy1 < cy0) throw std::invalid_argument("CellDomain: empty");
    const uint64_t d = diffU(cy1, cy0);
    if (d == std::numeric_limits<uint64_t>::max())
        throw std::overflow_error("CellDomain: height overflow");
    return d + 1;
}
uint64_t CellDomain::cellCount() const { return budgetMul(width(), height()); }

// ---- CellPlane ----------------------------------------------------------

uint64_t CellPlane::backingBytesFor(const CellDomain& d, size_t recordBytes,
                                    int pageEdge) {
    if (pageEdge <= 0) throw std::invalid_argument("CellPlane: pageEdge must be positive");
    const uint64_t e = static_cast<uint64_t>(pageEdge);
    const uint64_t pages = budgetMul(ceilDiv(d.width(), e), ceilDiv(d.height(), e));
    const uint64_t pageBytes = budgetMul(budgetMul(e, e), recordBytes);
    return budgetMul(pages, pageBytes);
}

CellPlane::CellPlane(const CellDomain& domain, size_t recordBytes, int pageEdge,
                     uint64_t cacheBudgetBytes,
                     std::unique_ptr<RasterStoreBackend> backend)
    : domain_(domain), recordBytes_(recordBytes), pageEdge_(pageEdge),
      cacheBudgetBytes_(cacheBudgetBytes), backend_(std::move(backend)) {
    if (!backend_) throw std::invalid_argument("CellPlane: backend must not be null");
    if (recordBytes_ == 0) throw std::invalid_argument("CellPlane: empty record");
    backingBytes_ = backingBytesFor(domain_, recordBytes_, pageEdge_); // validates
    const uint64_t e = static_cast<uint64_t>(pageEdge_);
    pagesX_ = ceilDiv(domain_.width(), e);
    pagesY_ = ceilDiv(domain_.height(), e);
    pageBytes_ = budgetMul(budgetMul(e, e), recordBytes_);
    backend_->resize(backingBytes_); // logical size only; never allocates it
}

CellPlane::Location CellPlane::locate(CellId c) const {
    if (!domain_.contains(c)) throw std::out_of_range("CellPlane: cell outside the domain");
    const uint64_t e = static_cast<uint64_t>(pageEdge_);
    const uint64_t dx = diffU(c.x, domain_.cx0), dy = diffU(c.y, domain_.cy0);
    const uint64_t pageIndex = budgetAdd(budgetMul(dy / e, pagesX_), dx / e);
    const uint64_t inCell = (dy % e) * e + (dx % e);
    return {pageIndex, budgetMul(inCell, recordBytes_)};
}

CellPlane::Page& CellPlane::fetch(uint64_t pageIndex) const {
    auto it = cache_.find(pageIndex);
    if (it != cache_.end()) {
        lru_.erase(it->second.lruIt);
        lru_.push_front(pageIndex);
        it->second.lruIt = lru_.begin();
        return it->second;
    }
    Page page;
    page.bytes.resize(static_cast<size_t>(pageBytes_));
    backend_->readAt(budgetMul(pageIndex, pageBytes_), page.bytes.data(), pageBytes_);
    lru_.push_front(pageIndex);
    page.lruIt = lru_.begin();
    auto ins = cache_.emplace(pageIndex, std::move(page));
    residentBytes_ = budgetAdd(residentBytes_, pageBytes_);
    return ins.first->second;
}

void CellPlane::evictIfOverBudget() const {
    // Keep at least the most recently used page (the documented "plus one
    // page"); a dirty victim is written back before it is dropped, and a
    // failed write-back leaves it resident and propagates.
    while (residentBytes_ > cacheBudgetBytes_ && lru_.size() > 1) {
        const uint64_t victim = lru_.back();
        auto it = cache_.find(victim);
        if (it->second.dirty) {
            backend_->writeAt(budgetMul(victim, pageBytes_), it->second.bytes.data(),
                              pageBytes_);
            it->second.dirty = false;
        }
        lru_.pop_back();
        cache_.erase(it);
        residentBytes_ -= pageBytes_;
    }
}

void CellPlane::read(CellId c, uint8_t* record) const {
    const Location loc = locate(c);
    std::lock_guard<std::mutex> lock(mu_);
    Page& page = fetch(loc.pageIndex);
    std::memcpy(record, page.bytes.data() + loc.inner, recordBytes_);
    evictIfOverBudget();
}

void CellPlane::write(CellId c, const uint8_t* record) {
    const Location loc = locate(c);
    std::lock_guard<std::mutex> lock(mu_);
    Page& page = fetch(loc.pageIndex);
    std::memcpy(page.bytes.data() + loc.inner, record, recordBytes_);
    page.dirty = true;
    evictIfOverBudget();
}

void CellPlane::flush() {
    std::lock_guard<std::mutex> lock(mu_);
    for (auto& [index, page] : cache_) {
        if (!page.dirty) continue;
        backend_->writeAt(budgetMul(index, pageBytes_), page.bytes.data(), pageBytes_);
        page.dirty = false;
    }
}

uint64_t CellPlane::residentBytes() const {
    std::lock_guard<std::mutex> lock(mu_);
    return residentBytes_;
}

// ---- estimate ---------------------------------------------------------------

StateStoreEstimate estimateStateStoreBytes(const CellDomain& d, int pageEdge,
                                           uint64_t cacheBytesPerPlane) {
    StateStoreEstimate e;
    const uint64_t gen = CellPlane::backingBytesFor(d, kStateRecordBytes, pageEdge);
    const uint64_t rad = CellPlane::backingBytesFor(d, kRadiusRecordBytes, pageEdge);
    const uint64_t ext = CellPlane::backingBytesFor(d, kExtremaRecordBytes, pageEdge);
    e.scratchBytes = budgetAdd(budgetAdd(budgetMul(gen, 2), rad), ext);
    const uint64_t edge2 = budgetMul(static_cast<uint64_t>(pageEdge),
                                     static_cast<uint64_t>(pageEdge));
    // Two generations + radius + extrema, each cache bounded by its budget
    // plus one in-flight page.
    uint64_t resident = 0;
    for (size_t rec : {kStateRecordBytes, kStateRecordBytes, kRadiusRecordBytes,
                       kExtremaRecordBytes})
        resident = budgetAdd(resident,
                             budgetAdd(cacheBytesPerPlane, budgetMul(edge2, rec)));
    e.residentBytes = resident;
    return e;
}

// ---- VoronoiStateStore ------------------------------------------------------

VoronoiStateStore::VoronoiStateStore(const CellDomain& domain, int slots,
                                     const StateStoreConfig& cfg)
    : domain_(domain), slots_(slots), cfg_(cfg), currentView_(*this) {
    epoch_.store(nextEpoch());
    if (slots_ < 1 || slots_ > kMaxSlots)
        throw std::invalid_argument("VoronoiStateStore: slots must be 1..kMaxSlots");
    cellCount_ = domain_.cellCount(); // validates the domain
    auto makeBackend = [&]() -> std::unique_ptr<RasterStoreBackend> {
        return cfg_.backendFactory ? cfg_.backendFactory()
                                   : std::make_unique<TempFileBackend>();
    };
    auto plane = [&](size_t rec) {
        return std::make_unique<CellPlane>(domain_, rec, cfg_.pageEdge,
                                           cfg_.cacheBytesPerPlane, makeBackend());
    };
    gen_[0] = plane(kStateRecordBytes);
    gen_[1] = plane(kStateRecordBytes);
    radii_ = plane(kRadiusRecordBytes);
    extrema_ = plane(kExtremaRecordBytes);
}

void VoronoiStateStore::forEachCellPageBlocked(
    const std::function<void(CellId)>& fn) const {
    const uint64_t e = static_cast<uint64_t>(cfg_.pageEdge);
    const uint64_t w = domain_.width(), h = domain_.height();
    for (uint64_t by = 0; by < h; by += e)
        for (uint64_t bx = 0; bx < w; bx += e)
            for (uint64_t iy = by; iy < std::min(by + e, h); ++iy)
                for (uint64_t ix = bx; ix < std::min(bx + e, w); ++ix)
                    fn(CellId{static_cast<int64_t>(static_cast<uint64_t>(domain_.cx0) + ix),
                              static_cast<int64_t>(static_cast<uint64_t>(domain_.cy0) + iy)});
}

void VoronoiStateStore::fillInitial(const SolverParams& p) {
    if (p.slots != slots_)
        throw std::invalid_argument("fillInitial: params.slots differs from the store");
    forEachCellPageBlocked([&](CellId c) {
        CellState cs;
        cs.slot[0] = initialSite(c, p);
        uint8_t rec[kStateRecordBytes] = {};
        for (int sl = 0; sl < kMaxSlots; ++sl) putSlot(rec, sl, cs.slot[sl]);
        currentPlane().write(c, rec);
    });
    epoch_.store(nextEpoch(), std::memory_order_release);
}

void VoronoiStateStore::writeNext(CellId c, const CellState& state) {
    uint8_t rec[kStateRecordBytes] = {};
    for (int sl = 0; sl < kMaxSlots; ++sl) {
        if (sl >= slots_ && state.slot[sl].active)
            throw std::invalid_argument("writeNext: active site beyond the store's slots");
        putSlot(rec, sl, state.slot[sl]);
    }
    nextPlane().write(c, rec);
    nextWrites_.fetch_add(1, std::memory_order_relaxed);
}

void VoronoiStateStore::swapGenerations() {
    if (nextWrites_.load() != cellCount_)
        throw std::logic_error(
            "swapGenerations: the next generation was not fully written (" +
            std::to_string(nextWrites_.load()) + " of " + std::to_string(cellCount_) +
            " cells)");
    cur_ = 1 - cur_;
    epoch_.store(nextEpoch(), std::memory_order_release);
    nextWrites_.store(0);
}

uint64_t VoronoiStateStore::nextEpoch() {
    static std::atomic<uint64_t> counter{0};
    return counter.fetch_add(1, std::memory_order_relaxed) + 1;
}

CellState VoronoiStateStore::currentCell(CellId c) const {
    struct Entry {
        const VoronoiStateStore* owner = nullptr;
        uint64_t epoch = 0;
        CellId cell;
        CellState state;
    };
    thread_local Entry table[4096];
    const uint64_t h = (static_cast<uint64_t>(c.x) * 0x9E3779B97F4A7C15ull) ^
                       (static_cast<uint64_t>(c.y) * 0xC2B2AE3D27D4EB4Full);
    Entry& e = table[(h >> 32) & 4095];
    const uint64_t epoch = epoch_.load(std::memory_order_acquire);
    if (e.owner == this && e.epoch == epoch && e.cell == c) return e.state;
    uint8_t rec[kStateRecordBytes];
    currentPlane().read(c, rec); // throws for cells outside the domain
    CellState cs;
    for (int sl = 0; sl < kMaxSlots; ++sl) cs.slot[sl] = getSlot(rec, sl);
    e.owner = this;
    e.epoch = epoch;
    e.cell = c;
    e.state = cs;
    return cs;
}

SiteState VoronoiStateStore::CurrentView::site(CellId c, int slot) const {
    if (slot < 0 || slot >= store_.slots_)
        throw std::out_of_range("site: slot out of range");
    return store_.currentCell(c).slot[slot];
}

bool VoronoiStateStore::CurrentView::activeBounds(CellId c, double* mnx, double* mny,
                                                  double* mxx, double* mxy) const {
    const CellState cell = store_.currentCell(c);
    // Same fold, in the same order, as the legacy per-pass bounding boxes.
    bool any = false;
    double minX = 0.0, minY = 0.0, maxX = 0.0, maxY = 0.0;
    for (int sl = 0; sl < store_.slots_; ++sl) {
        const SiteState s = cell.slot[sl];
        if (!s.active) continue;
        if (!any) {
            minX = maxX = s.x;
            minY = maxY = s.y;
            any = true;
        } else {
            minX = std::min(minX, s.x);
            maxX = std::max(maxX, s.x);
            minY = std::min(minY, s.y);
            maxY = std::max(maxY, s.y);
        }
    }
    if (!any) return false;
    *mnx = minX;
    *mny = minY;
    *mxx = maxX;
    *mxy = maxY;
    return true;
}

void VoronoiStateStore::writeRadii(CellId c, const CellRadii& r) {
    uint8_t rec[kRadiusRecordBytes];
    for (int sl = 0; sl < kMaxSlots; ++sl) putF32(rec + 4 * sl, r.radius[sl]);
    radii_->write(c, rec);
}

CellRadii VoronoiStateStore::radii(CellId c) const {
    uint8_t rec[kRadiusRecordBytes];
    radii_->read(c, rec);
    CellRadii r;
    for (int sl = 0; sl < kMaxSlots; ++sl) r.radius[sl] = getF32(rec + 4 * sl);
    return r;
}

void VoronoiStateStore::setCellExtrema(CellId c, float mn, float mx) {
    uint8_t rec[kExtremaRecordBytes];
    rec[0] = 1;
    putF32(rec + 1, mn);
    putF32(rec + 5, mx);
    extrema_->write(c, rec);
}

bool VoronoiStateStore::cellExtrema(CellId c, float* mn, float* mx) const {
    if (!domain_.contains(c)) return false; // not part of the source: skipped
    uint8_t rec[kExtremaRecordBytes];
    extrema_->read(c, rec);
    if (rec[0] == 0) { // no pixels recorded: the legacy accumulator's start
        *mn = 1.0f;
        *mx = 0.0f;
    } else {
        *mn = getF32(rec + 1);
        *mx = getF32(rec + 5);
    }
    return true;
}

uint64_t VoronoiStateStore::residentBytes() const {
    return budgetAdd(budgetAdd(gen_[0]->residentBytes(), gen_[1]->residentBytes()),
                     budgetAdd(radii_->residentBytes(), extrema_->residentBytes()));
}

uint64_t VoronoiStateStore::backingBytes() const {
    return budgetAdd(budgetAdd(gen_[0]->backingBytes(), gen_[1]->backingBytes()),
                     budgetAdd(radii_->backingBytes(), extrema_->backingBytes()));
}

} // namespace grain::voronoi
