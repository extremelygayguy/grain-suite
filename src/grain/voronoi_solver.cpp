#include "grain/voronoi_solver.h"

#include <algorithm>
#include <cmath>

#include "core/color.h"
#include "core/rng.h"

namespace grain::voronoi {

namespace {

// Global tie-break key of a site: (homeY, homeX, slot), lexicographic.
struct SiteKey {
    int64_t y = 0, x = 0;
    int slot = 0;
};
inline bool keyLess(const SiteKey& a, const SiteKey& b) {
    if (a.y != b.y) return a.y < b.y;
    if (a.x != b.x) return a.x < b.x;
    return a.slot < b.slot;
}
inline bool keyEqual(const SiteKey& a, const SiteKey& b) {
    return a.y == b.y && a.x == b.x && a.slot == b.slot;
}

struct SiteStats {
    double mass = 0.0, cx = 0.0, cy = 0.0, area = 0.0;
    double mxx = 0.0, mxy = 0.0, myy = 0.0;
};

// Pure-paper regions (encoded luma pinned at 1 over every source cell near
// the site) skip their Monte-Carlo work outright: the computed result there
// is always "no mass, no move, no dot".
bool blankAround(double x, double y, const DensityAccessor& src,
                 const SolverParams& p) {
    const double s = p.spacing;
    const int64_t pcx = static_cast<int64_t>(std::floor(x / s));
    const int64_t pcy = static_cast<int64_t>(std::floor(y / s));
    for (int64_t cy = pcy - 2; cy <= pcy + 2; ++cy) {
        for (int64_t cx = pcx - 2; cx <= pcx + 2; ++cx) {
            float mn = 1.0f, mx = 0.0f;
            if (!src.cellExtrema(CellId{cx, cy}, &mn, &mx)) continue;
            if (p.invertTone ? mx > 0.0f : mn < 1.0f) return false;
        }
    }
    return true;
}

// One Monte-Carlo pass over a site's sample disc: density mass, weighted
// centroid, owned-area estimate, and second central moments (for the LBG
// split axis). Sample sequence is coordinate-hashed -- pure -- and distinct
// per (iteration, slot).
SiteStats sitePass(CellId cell, int slot, uint64_t stream,
                   const SiteAccessor& acc, const DensityAccessor& src,
                   const SolverParams& p) {
    const double s = p.spacing;
    const double sampleR = kSampleReach * s;
    const double discArea = kPi * sampleR * sampleR;
    const int N = p.samples;
    const int slots = p.slots;
    const int64_t gcx = cell.x, gcy = cell.y;
    const SiteState self = acc.site(cell, slot);
    const SiteKey selfKey{gcy, gcx, slot};

    SiteStats st;
    st.cx = self.x;
    st.cy = self.y;
    if (blankAround(self.x, self.y, src, p)) return st; // pure paper
    double wsum = 0.0, xsum = 0.0, ysum = 0.0;
    double xx = 0.0, xy = 0.0, yy = 0.0;
    int hits = 0;
    for (int k = 0; k < N; ++k) {
        const uint64_t hsh =
            hashCoords(p.seed, gcx, gcy, sampleStreamId(stream, slot, k));
        const double rad = sampleR * std::sqrt(u01(hsh));
        const double ang = 2.0 * kPi * u01(splitmix64(hsh));
        const double sx = self.x + rad * std::cos(ang);
        const double sy = self.y + rad * std::sin(ang);
        const int64_t pcx = static_cast<int64_t>(std::floor(sx / s));
        const int64_t pcy = static_cast<int64_t>(std::floor(sy / s));
        // Nearest site with cell-level pruning: the own ring first, then
        // cells whose live-site bounding box could still beat bestD.
        // Strictly-greater pruning can never discard an equal-distance
        // candidate, and argmin with the lowest-key tie-break is
        // order-independent -- so the winner is bit-identical to the
        // exhaustive scan.
        static constexpr int kOff[25][2] = {
            {0, 0},  {-1, -1}, {0, -1}, {1, -1}, {-1, 0}, {1, 0},
            {-1, 1}, {0, 1},   {1, 1},  {-2, -2}, {-1, -2}, {0, -2},
            {1, -2}, {2, -2},  {-2, -1}, {2, -1}, {-2, 0}, {2, 0},
            {-2, 1}, {2, 1},   {-2, 2}, {-1, 2}, {0, 2}, {1, 2},
            {2, 2}};
        bool haveBest = false;
        SiteKey best;
        double bestD = 1e300;
        // Seed with this site's own distance when its home cell is in the
        // candidate window (almost always): the sample lies within 1.6
        // spacings of the site, so the bound starts tight and the bbox
        // pruning bites immediately. Re-encountering the same candidate
        // later can never displace it (not strictly closer, not a lower
        // key), so the argmin is unchanged.
        if (gcx >= pcx - 2 && gcx <= pcx + 2 && gcy >= pcy - 2 &&
            gcy <= pcy + 2) {
            const double dx0 = self.x - sx, dy0 = self.y - sy;
            bestD = dx0 * dx0 + dy0 * dy0;
            best = selfKey;
            haveBest = true;
        }
        for (int o = 0; o < 25; ++o) {
            const int64_t cx = pcx + kOff[o][0];
            const int64_t cy = pcy + kOff[o][1];
            const CellId c{cx, cy};
            if (!acc.hasCell(c)) continue;
            double bMinX, bMinY, bMaxX, bMaxY;
            if (!acc.activeBounds(c, &bMinX, &bMinY, &bMaxX, &bMaxY)) continue;
            if (o > 0) {
                const double ddx = std::max(std::max(bMinX - sx, sx - bMaxX), 0.0);
                const double ddy = std::max(std::max(bMinY - sy, sy - bMaxY), 0.0);
                if (ddx * ddx + ddy * ddy > bestD) continue;
            }
            for (int sl = 0; sl < slots; ++sl) {
                const SiteState cand = acc.site(c, sl);
                if (!cand.active) continue;
                const double dx = cand.x - sx, dy = cand.y - sy;
                const double d = dx * dx + dy * dy;
                const SiteKey key{cy, cx, sl};
                if (d < bestD || (d == bestD && haveBest && keyLess(key, best))) {
                    bestD = d;
                    best = key;
                    haveBest = true;
                }
            }
        }
        if (!haveBest || !keyEqual(best, selfKey)) continue;
        ++hits;
        const double d = src.density(sx, sy);
        wsum += d;
        xsum += d * sx;
        ysum += d * sy;
        xx += d * sx * sx;
        xy += d * sx * sy;
        yy += d * sy * sy;
    }
    st.mass = wsum / N * discArea;
    st.area = static_cast<double>(hits) / N * discArea;
    if (wsum > 1e-9) {
        st.cx = xsum / wsum;
        st.cy = ysum / wsum;
        st.mxx = xx / wsum - st.cx * st.cx;
        st.mxy = xy / wsum - st.cx * st.cy;
        st.myy = yy / wsum - st.cy * st.cy;
    }
    return st;
}

void clampMove(double fromX, double fromY, double toX, double toY, double s,
               double* oX, double* oY) {
    double dx = toX - fromX, dy = toY - fromY;
    const double len = std::sqrt(dx * dx + dy * dy);
    const double lim = kMoveClamp * s;
    if (len > lim) {
        dx *= lim / len;
        dy *= lim / len;
    }
    *oX = fromX + dx;
    *oY = fromY + dy;
}

// Ink capacity of the dot a cell's mass would earn, with clamps -- the LBG
// thresholds hang off this (mass ~ capacity is self-consistent for
// unclamped dots, so split/remove trip at the caps).
double dotCapacity(double mass, const SolverParams& p) {
    double rad = p.dotScale * std::sqrt(std::max(mass, 0.0) / kPi);
    rad = std::clamp(rad, double(p.minRadius), double(p.maxRadius));
    return kPi * rad * rad;
}

} // namespace

double densityOfLuma(float v, const SolverParams& p) {
    double d = 1.0 - srgbToLinear(std::clamp(v, 0.0f, 1.0f));
    if (p.invertTone) d = 1.0 - d;
    return p.gamma == 1.0f ? d : std::pow(d, double(p.gamma));
}

SiteState initialSite(CellId c, const SolverParams& p) {
    const double s = p.spacing;
    const double jx = (u01(hashCoords(p.seed, c.x, c.y, 900)) - 0.5) * p.jitter;
    const double jy = (u01(hashCoords(p.seed, c.x, c.y, 901)) - 0.5) * p.jitter;
    SiteState st;
    st.x = (static_cast<double>(c.x) + 0.5 + jx) * s;
    st.y = (static_cast<double>(c.y) + 0.5 + jy) * s;
    st.active = true;
    return st;
}

CellState solveCell(int iteration, CellId cell, const SiteAccessor& old,
                    const DensityAccessor& src, const SolverParams& p) {
    const double s = p.spacing;
    const int slots = p.slots;
    CellState next;
    const double band =
        p.hysteresis / 2.0 + p.hysteresisDelta * (iteration - 1);
    for (int sl = 0; sl < slots; ++sl) {
        const SiteState cur = old.site(cell, sl);
        if (!cur.active) continue;
        const SiteStats st = sitePass(cell, sl, static_cast<uint64_t>(iteration),
                                      old, src, p);
        if (p.adaptive) {
            const double cap = dotCapacity(st.mass, p);
            if (st.mass < (1.0 - band) * cap || st.area <= 0.0) // starved: remove
                continue;
            if (st.mass > (1.0 + band) * cap) {
                // Split along the cell's principal axis at 0.5*sqrt(area/pi)
                // from the centroid; claim the lowest slot free in BOTH
                // states (prev and this pass) of the parent's cell.
                int freeSl = -1;
                for (int f = 0; f < slots; ++f) {
                    if (!old.site(cell, f).active && !next.slot[f].active) {
                        freeSl = f;
                        break;
                    }
                }
                if (freeSl >= 0) {
                    const double theta =
                        0.5 * std::atan2(2.0 * st.mxy, st.mxx - st.myy);
                    const double off = std::min(0.5 * std::sqrt(st.area / kPi),
                                                kMoveClamp * s * 0.9);
                    const double ox = std::cos(theta) * off;
                    const double oy = std::sin(theta) * off;
                    clampMove(cur.x, cur.y, st.cx + ox, st.cy + oy, s,
                              &next.slot[sl].x, &next.slot[sl].y);
                    next.slot[sl].active = true;
                    clampMove(cur.x, cur.y, st.cx - ox, st.cy - oy, s,
                              &next.slot[freeSl].x, &next.slot[freeSl].y);
                    next.slot[freeSl].active = true;
                    continue;
                } // no free slot: fall through to a move
            }
        }
        clampMove(cur.x, cur.y, st.cx, st.cy, s, &next.slot[sl].x,
                  &next.slot[sl].y);
        next.slot[sl].active = true;
    }
    return next;
}

CellRadii finalMassForCell(CellId cell, const SiteAccessor& settled,
                           const DensityAccessor& src, const SolverParams& p) {
    CellRadii out;
    for (int sl = 0; sl < p.slots; ++sl) {
        if (!settled.site(cell, sl).active) continue;
        const SiteStats st = sitePass(cell, sl, finalMassStream(p.iterations),
                                      settled, src, p);
        double rad = p.dotScale * std::sqrt(st.mass / kPi);
        if (rad < p.minRadius) rad = 0.0; // highlights stay open
        out.radius[sl] = static_cast<float>(std::min(rad, double(p.maxRadius)));
    }
    return out;
}

// ---- In-memory region-local adapter --------------------------------------

namespace {

class RegionField final : public SiteAccessor, public DensityAccessor {
public:
    RegionField(const SolverParams& p, const RegionGeometry& g) : p_(p), g_(g) {
        const double s = p.spacing;
        const int m = g.margin;
        px0_ = g.x0 - m;
        py0_ = g.y0 - m;
        pw_ = g.w + 2 * m;
        ph_ = g.h + 2 * m;
        // Site cells covering the padded window (global cell indices).
        cx0_ = static_cast<int64_t>(std::floor(px0_ / s)) - 1;
        cy0_ = static_cast<int64_t>(std::floor(py0_ / s)) - 1;
        cx1_ = static_cast<int64_t>(std::floor((px0_ + pw_) / s)) + 1;
        cy1_ = static_cast<int64_t>(std::floor((py0_ + ph_) / s)) + 1;
        cw_ = static_cast<int>(cx1_ - cx0_ + 1);
        ch_ = static_cast<int>(cy1_ - cy0_ + 1);
        nCells_ = static_cast<size_t>(cw_) * ch_;
        const size_t nSites = nCells_ * p.slots;

        // Initial state: slot 0 of every cell holds a hashed-jitter site.
        X_.assign(nSites, 0.0);
        Y_.assign(nSites, 0.0);
        A_.assign(nSites, 0);
        for (int cy = 0; cy < ch_; ++cy)
            for (int cx = 0; cx < cw_; ++cx) {
                const SiteState st = initialSite(CellId{cx0_ + cx, cy0_ + cy}, p);
                const size_t i = (static_cast<size_t>(cy) * cw_ + cx) * p.slots;
                X_[i] = st.x;
                Y_[i] = st.y;
                A_[i] = 1;
            }

        // Per-cell extrema of encoded luma.
        cellMin_.assign(nCells_, 1.0f);
        cellMax_.assign(nCells_, 0.0f);
        for (int y = 0; y < ph_; ++y) {
            const double gy = static_cast<double>(py0_ + y);
            int64_t cy = static_cast<int64_t>(std::floor(gy / s));
            cy = std::clamp(cy, cy0_, cy1_);
            const float* lrow = g.lumaEnc + static_cast<size_t>(y) * g.stride;
            float* mnRow = cellMin_.data() + static_cast<size_t>(cy - cy0_) * cw_;
            float* mxRow = cellMax_.data() + static_cast<size_t>(cy - cy0_) * cw_;
            for (int x = 0; x < pw_; ++x) {
                const double gx = static_cast<double>(px0_ + x);
                int64_t cx = static_cast<int64_t>(std::floor(gx / s));
                cx = std::clamp(cx, cx0_, cx1_);
                const float v = std::clamp(lrow[x], 0.0f, 1.0f);
                mnRow[cx - cx0_] = std::min(mnRow[cx - cx0_], v);
                mxRow[cx - cx0_] = std::max(mxRow[cx - cx0_], v);
            }
        }
        bbMinX_.assign(nCells_, 0.0);
        bbMinY_.assign(nCells_, 0.0);
        bbMaxX_.assign(nCells_, 0.0);
        bbMaxY_.assign(nCells_, 0.0);
        bbAny_.assign(nCells_, 0);
    }

    int64_t cx0() const { return cx0_; }
    int64_t cy0() const { return cy0_; }
    int cw() const { return cw_; }
    int ch() const { return ch_; }
    size_t nSites() const { return X_.size(); }

    // Cell bounding boxes over the CURRENT live positions: the pruning
    // bound for nearest-site scans, rebuilt before every pass.
    void rebuildBounds() {
        const int slots = p_.slots;
        for (size_t c = 0; c < nCells_; ++c) {
            const size_t base = c * slots;
            bool any = false;
            double mnx = 0.0, mny = 0.0, mxx = 0.0, mxy = 0.0;
            for (int sl = 0; sl < slots; ++sl) {
                const size_t j = base + sl;
                if (!A_[j]) continue;
                if (!any) {
                    mnx = mxx = X_[j];
                    mny = mxy = Y_[j];
                    any = true;
                } else {
                    mnx = std::min(mnx, X_[j]);
                    mxx = std::max(mxx, X_[j]);
                    mny = std::min(mny, Y_[j]);
                    mxy = std::max(mxy, Y_[j]);
                }
            }
            bbAny_[c] = any ? 1 : 0;
            if (any) {
                bbMinX_[c] = mnx;
                bbMaxX_[c] = mxx;
                bbMinY_[c] = mny;
                bbMaxY_[c] = mxy;
            }
        }
    }

    void setCell(size_t cellIndex, const CellState& cs, std::vector<double>& nx,
                 std::vector<double>& ny, std::vector<uint8_t>& na) const {
        for (int sl = 0; sl < p_.slots; ++sl) {
            const size_t i = cellIndex * p_.slots + sl;
            na[i] = cs.slot[sl].active ? 1 : 0;
            nx[i] = cs.slot[sl].x;
            ny[i] = cs.slot[sl].y;
        }
    }
    void swapIn(std::vector<double>& nx, std::vector<double>& ny,
                std::vector<uint8_t>& na) {
        X_.swap(nx);
        Y_.swap(ny);
        A_.swap(na);
    }
    void copyOut(RegionSolution& out) const {
        out.posX = X_;
        out.posY = Y_;
        out.act = A_;
    }

    // SiteAccessor
    bool hasCell(CellId c) const override {
        return c.y >= cy0_ && c.y <= cy1_ && c.x >= cx0_ && c.x <= cx1_;
    }
    SiteState site(CellId c, int slot) const override {
        const size_t j = cellIndex(c) * p_.slots + slot;
        return SiteState{X_[j], Y_[j], A_[j] != 0};
    }
    bool activeBounds(CellId c, double* mnx, double* mny, double* mxx,
                      double* mxy) const override {
        const size_t i = cellIndex(c);
        if (!bbAny_[i]) return false;
        *mnx = bbMinX_[i];
        *mny = bbMinY_[i];
        *mxx = bbMaxX_[i];
        *mxy = bbMaxY_[i];
        return true;
    }

    // DensityAccessor. Samples are taken at integer pixel centers; the cone
    // bound keeps every *used* sample inside the window (the clamp only
    // fires for discarded far sites and at true image borders, where
    // edge-clamping is globally consistent).
    double density(double gx, double gy) const override {
        const int64_t ix = std::clamp<int64_t>(
            static_cast<int64_t>(std::floor(gx)) - px0_, 0, pw_ - 1);
        const int64_t iy = std::clamp<int64_t>(
            static_cast<int64_t>(std::floor(gy)) - py0_, 0, ph_ - 1);
        return densityOfLuma(g_.lumaEnc[iy * g_.stride + ix], p_);
    }
    bool cellExtrema(CellId c, float* mn, float* mx) const override {
        if (!hasCell(c)) return false;
        const size_t i = cellIndex(c);
        *mn = cellMin_[i];
        *mx = cellMax_[i];
        return true;
    }

private:
    size_t cellIndex(CellId c) const {
        return static_cast<size_t>(c.y - cy0_) * cw_ + (c.x - cx0_);
    }

    SolverParams p_;
    RegionGeometry g_;
    int64_t px0_ = 0, py0_ = 0;
    int pw_ = 0, ph_ = 0;
    int64_t cx0_ = 0, cy0_ = 0, cx1_ = 0, cy1_ = 0;
    int cw_ = 0, ch_ = 0;
    size_t nCells_ = 0;
    std::vector<double> X_, Y_;
    std::vector<uint8_t> A_;
    std::vector<float> cellMin_, cellMax_;
    std::vector<double> bbMinX_, bbMinY_, bbMaxX_, bbMaxY_;
    std::vector<uint8_t> bbAny_;
};

} // namespace

RegionSolution solveRegionLocal(const SolverParams& p, const RegionGeometry& g) {
    RegionField field(p, g);
    const size_t nSites = field.nSites();
    std::vector<double> nextX(nSites), nextY(nSites);
    std::vector<uint8_t> nextAct(nSites);
    for (int it = 1; it <= p.iterations; ++it) {
        field.rebuildBounds();
        std::fill(nextAct.begin(), nextAct.end(), 0);
        for (int cy = 0; cy < field.ch(); ++cy)
            for (int cx = 0; cx < field.cw(); ++cx) {
                const CellId cell{field.cx0() + cx, field.cy0() + cy};
                const CellState cs = solveCell(it, cell, field, field, p);
                field.setCell(static_cast<size_t>(cy) * field.cw() + cx, cs,
                              nextX, nextY, nextAct);
            }
        field.swapIn(nextX, nextY, nextAct);
    }

    // Final mass pass at the settled positions -> dot radii.
    field.rebuildBounds();
    RegionSolution out;
    out.cx0 = field.cx0();
    out.cy0 = field.cy0();
    out.cw = field.cw();
    out.ch = field.ch();
    out.slots = p.slots;
    out.radius.assign(nSites, 0.0f);
    for (int cy = 0; cy < field.ch(); ++cy)
        for (int cx = 0; cx < field.cw(); ++cx) {
            const CellId cell{field.cx0() + cx, field.cy0() + cy};
            const CellRadii r = finalMassForCell(cell, field, field, p);
            const size_t base = (static_cast<size_t>(cy) * field.cw() + cx) * p.slots;
            for (int sl = 0; sl < p.slots; ++sl) out.radius[base + sl] = r.radius[sl];
        }
    field.copyOut(out);
    return out;
}

} // namespace grain::voronoi
