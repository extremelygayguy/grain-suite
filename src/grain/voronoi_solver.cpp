#include "grain/voronoi_solver.h"

#include <algorithm>
#include <cmath>

#include "core/color.h"
#include "core/rng.h"

namespace grain {

namespace {

constexpr double kPi = kVoronoiPi;
constexpr double kSampleReach = kVoronoiSampleReach;
constexpr double kMoveClamp = kVoronoiMoveClamp;
constexpr uint64_t kMaxSlots = static_cast<uint64_t>(kVoronoiMaxSlots);

// Nearest-site ties resolve to the lexicographically smallest
// (homeY, homeX, slot) — the original row-major flattened-index order.
bool lexLess(CellId a, int sa, CellId b, int sb) {
    if (a.y != b.y) return a.y < b.y;
    if (a.x != b.x) return a.x < b.x;
    return sa < sb;
}

void clampMove(const VoronoiSolverParams& p, double fromX, double fromY,
               double toX, double toY, double* oX, double* oY) {
    double dx = toX - fromX, dy = toY - fromY;
    const double len = std::sqrt(dx * dx + dy * dy);
    const double lim = kMoveClamp * p.spacing;
    if (len > lim) {
        dx *= lim / len;
        dy *= lim / len;
    }
    *oX = fromX + dx;
    *oY = fromY + dy;
}

// Ink capacity of the dot a cell's mass would earn, with clamps.
double dotCapacity(const VoronoiSolverParams& p, double mass) {
    double rad = p.dotScale * std::sqrt(std::max(mass, 0.0) / kPi);
    rad = std::clamp(rad, double(p.minRadius), double(p.maxRadius));
    return kPi * rad * rad;
}

bool blankAround(const VoronoiSolverParams& p, double x, double y,
                 const SiteAccessor& sites, const DensityAccessor& density) {
    const double s = p.spacing;
    const int64_t pcx = static_cast<int64_t>(std::floor(x / s));
    const int64_t pcy = static_cast<int64_t>(std::floor(y / s));
    for (int64_t cy = pcy - 2; cy <= pcy + 2; ++cy)
        for (int64_t cx = pcx - 2; cx <= pcx + 2; ++cx) {
            const CellId c{cx, cy};
            if (!sites.hasCell(c)) continue;
            if (density.cellHasInk(c)) return false;
        }
    return true;
}

} // namespace

bool SiteAccessor::cellBounds(CellId c, CellBounds* out) const {
    bool any = false;
    double mnx = 0.0, mny = 0.0, mxx = 0.0, mxy = 0.0;
    for (int sl = 0; sl < kVoronoiMaxSlots; ++sl) {
        const SiteState st = site(c, sl);
        if (!st.active) continue;
        if (!any) {
            mnx = mxx = st.x;
            mny = mxy = st.y;
            any = true;
        } else {
            mnx = std::min(mnx, st.x);
            mxx = std::max(mxx, st.x);
            mny = std::min(mny, st.y);
            mxy = std::max(mxy, st.y);
        }
    }
    if (any) *out = {mnx, mny, mxx, mxy};
    return any;
}

CellState initialCellState(const VoronoiSolverParams& p, CellId cell) {
    CellState st;
    const double s = p.spacing;
    const double jx =
        (u01(hashCoords(p.seed, cell.x, cell.y, 900)) - 0.5) * p.jitter;
    const double jy =
        (u01(hashCoords(p.seed, cell.x, cell.y, 901)) - 0.5) * p.jitter;
    st.slot[0].x = (static_cast<double>(cell.x) + 0.5 + jx) * s;
    st.slot[0].y = (static_cast<double>(cell.y) + 0.5 + jy) * s;
    st.slot[0].active = true;
    return st;
}

SiteStats evaluateSite(const VoronoiSolverParams& p, CellId home, int slot,
                       uint64_t stream, const SiteAccessor& old,
                       const DensityAccessor& density) {
    const double s = p.spacing;
    const double sampleR = kSampleReach * s;
    const double discArea = kPi * sampleR * sampleR;
    const int N = p.samples;
    const SiteState self = old.site(home, slot);

    SiteStats st;
    st.cx = self.x;
    st.cy = self.y;
    if (blankAround(p, self.x, self.y, old, density)) return st; // pure paper
    double wsum = 0.0, xsum = 0.0, ysum = 0.0;
    double xx = 0.0, xy = 0.0, yy = 0.0;
    int hits = 0;
    for (int k = 0; k < N; ++k) {
        const uint64_t hsh = hashCoords(
            p.seed, home.x, home.y,
            (stream * kMaxSlots + static_cast<uint64_t>(slot)) * 1024 +
                static_cast<uint64_t>(k));
        const double rad = sampleR * std::sqrt(u01(hsh));
        const double ang = 2.0 * kPi * u01(splitmix64(hsh));
        const double sx = self.x + rad * std::cos(ang);
        const double sy = self.y + rad * std::sin(ang);
        const int64_t pcx = static_cast<int64_t>(std::floor(sx / s));
        const int64_t pcy = static_cast<int64_t>(std::floor(sy / s));
        // Nearest site with cell-level pruning: the own ring first, then
        // cells whose live-site bounding box could still beat bestD.
        // Strictly-greater pruning never discards an equal-distance
        // candidate, and the argmin with the lexicographic tie-break is
        // order-independent.
        static constexpr int kOff[25][2] = {
            {0, 0},  {-1, -1}, {0, -1}, {1, -1}, {-1, 0}, {1, 0},
            {-1, 1}, {0, 1},   {1, 1},  {-2, -2}, {-1, -2}, {0, -2},
            {1, -2}, {2, -2},  {-2, -1}, {2, -1}, {-2, 0}, {2, 0},
            {-2, 1}, {2, 1},   {-2, 2}, {-1, 2}, {0, 2}, {1, 2},
            {2, 2}};
        bool bestSet = false;
        CellId bestCell;
        int bestSlot = 0;
        double bestD = 1e300;
        // Seed with this site's own distance when its home cell is in the
        // candidate window (almost always).
        if (home.x >= pcx - 2 && home.x <= pcx + 2 && home.y >= pcy - 2 &&
            home.y <= pcy + 2) {
            const double dx0 = self.x - sx, dy0 = self.y - sy;
            bestD = dx0 * dx0 + dy0 * dy0;
            bestSet = true;
            bestCell = home;
            bestSlot = slot;
        }
        for (int o = 0; o < 25; ++o) {
            const CellId c{pcx + kOff[o][0], pcy + kOff[o][1]};
            if (!old.hasCell(c)) continue;
            CellBounds bb;
            if (!old.cellBounds(c, &bb)) continue;
            if (o > 0) {
                const double ddx =
                    std::max(std::max(bb.minX - sx, sx - bb.maxX), 0.0);
                const double ddy =
                    std::max(std::max(bb.minY - sy, sy - bb.maxY), 0.0);
                if (ddx * ddx + ddy * ddy > bestD) continue;
            }
            for (int sl = 0; sl < p.slots(); ++sl) {
                const SiteState cand = old.site(c, sl);
                if (!cand.active) continue;
                const double dx = cand.x - sx, dy = cand.y - sy;
                const double d = dx * dx + dy * dy;
                if (d < bestD ||
                    (d == bestD && bestSet &&
                     lexLess(c, sl, bestCell, bestSlot))) {
                    bestD = d;
                    bestSet = true;
                    bestCell = c;
                    bestSlot = sl;
                }
            }
        }
        if (!(bestSet && bestCell == home && bestSlot == slot)) continue;
        ++hits;
        const double d = density.density(sx, sy);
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

CellState solveCell(const VoronoiSolverParams& p, int iteration, CellId cell,
                    const SiteAccessor& old, const DensityAccessor& density) {
    CellState next; // every slot inactive, as the original per-pass reset
    const int slots = p.slots();
    const double band =
        p.hysteresis / 2.0 + p.hysteresisDelta * (iteration - 1);
    for (int sl = 0; sl < slots; ++sl) {
        const SiteState cur = old.site(cell, sl);
        if (!cur.active) continue;
        const SiteStats st = evaluateSite(
            p, cell, sl, static_cast<uint64_t>(iteration), old, density);
        if (p.adaptive) {
            const double cap = dotCapacity(p, st.mass);
            if (st.mass < (1.0 - band) * cap ||
                st.area <= 0.0) // starved cell: remove
                continue;
            if (st.mass > (1.0 + band) * cap) {
                // Split along the cell's principal axis at
                // 0.5*sqrt(area/pi) from the centroid; claim the lowest slot
                // free in BOTH states (prev and this pass) of the parent's
                // cell.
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
                    const double off = std::min(
                        0.5 * std::sqrt(st.area / kPi),
                        kMoveClamp * p.spacing * 0.9);
                    const double ox = std::cos(theta) * off;
                    const double oy = std::sin(theta) * off;
                    clampMove(p, cur.x, cur.y, st.cx + ox, st.cy + oy,
                              &next.slot[sl].x, &next.slot[sl].y);
                    next.slot[sl].active = true;
                    clampMove(p, cur.x, cur.y, st.cx - ox, st.cy - oy,
                              &next.slot[freeSl].x, &next.slot[freeSl].y);
                    next.slot[freeSl].active = true;
                    continue;
                } // no free slot: fall through to a move
            }
        }
        clampMove(p, cur.x, cur.y, st.cx, st.cy, &next.slot[sl].x,
                  &next.slot[sl].y);
        next.slot[sl].active = true;
    }
    return next;
}

CellRadii finalMassForCell(const VoronoiSolverParams& p, int iterations,
                           CellId cell, const SiteAccessor& settled,
                           const DensityAccessor& density) {
    CellRadii out;
    for (int sl = 0; sl < p.slots(); ++sl) {
        if (!settled.site(cell, sl).active) continue;
        const SiteStats st = evaluateSite(
            p, cell, sl, static_cast<uint64_t>(iterations) + 1, settled,
            density);
        double rad = p.dotScale * std::sqrt(st.mass / kPi);
        if (rad < p.minRadius) rad = 0.0; // highlights stay open
        out.radius[sl] = static_cast<float>(std::min(rad, double(p.maxRadius)));
    }
    return out;
}

// --- in-memory adapters -----------------------------------------------------

WindowSiteField::WindowSiteField(WindowGeometry g)
    : g_(g), cells_(g.cellCount()), bounds_(g.cellCount()),
      boundsAny_(g.cellCount(), 0) {}

void WindowSiteField::rebuildBounds(int slots) {
    for (size_t c = 0; c < cells_.size(); ++c) {
        bool any = false;
        double mnx = 0.0, mny = 0.0, mxx = 0.0, mxy = 0.0;
        for (int sl = 0; sl < slots; ++sl) {
            const SiteState& st = cells_[c].slot[sl];
            if (!st.active) continue;
            if (!any) {
                mnx = mxx = st.x;
                mny = mxy = st.y;
                any = true;
            } else {
                mnx = std::min(mnx, st.x);
                mxx = std::max(mxx, st.x);
                mny = std::min(mny, st.y);
                mxy = std::max(mxy, st.y);
            }
        }
        boundsAny_[c] = any ? 1 : 0;
        if (any) bounds_[c] = {mnx, mny, mxx, mxy};
    }
}

bool WindowSiteField::cellBounds(CellId c, CellBounds* out) const {
    const size_t i = g_.index(c);
    if (!boundsAny_[i]) return false;
    *out = bounds_[i];
    return true;
}

LumaWindowDensity::LumaWindowDensity(const LumaWindow& w,
                                     const WindowGeometry& g, double s,
                                     float gamma, bool invertTone)
    : w_(w), g_(g), gamma_(gamma), invert_(invertTone),
      cellMin_(g.cellCount(), 1.0f), cellMax_(g.cellCount(), 0.0f) {
    const int64_t cx1 = g.cx0 + g.cw - 1, cy1 = g.cy0 + g.ch - 1;
    for (int y = 0; y < w.ph; ++y) {
        const double gy = static_cast<double>(w.py0 + y);
        int64_t cy = static_cast<int64_t>(std::floor(gy / s));
        cy = std::clamp(cy, g.cy0, cy1);
        const float* lrow = w.luma + static_cast<size_t>(y) * w.stride;
        float* mnRow = cellMin_.data() + static_cast<size_t>(cy - g.cy0) * g.cw;
        float* mxRow = cellMax_.data() + static_cast<size_t>(cy - g.cy0) * g.cw;
        for (int x = 0; x < w.pw; ++x) {
            const double gx = static_cast<double>(w.px0 + x);
            int64_t cx = static_cast<int64_t>(std::floor(gx / s));
            cx = std::clamp(cx, g.cx0, cx1);
            const float v = std::clamp(lrow[x], 0.0f, 1.0f);
            mnRow[cx - g.cx0] = std::min(mnRow[cx - g.cx0], v);
            mxRow[cx - g.cx0] = std::max(mxRow[cx - g.cx0], v);
        }
    }
}

double LumaWindowDensity::density(double gx, double gy) const {
    const int64_t ix = std::clamp<int64_t>(
        static_cast<int64_t>(std::floor(gx)) - w_.px0, 0, w_.pw - 1);
    const int64_t iy = std::clamp<int64_t>(
        static_cast<int64_t>(std::floor(gy)) - w_.py0, 0, w_.ph - 1);
    const float v = w_.luma[iy * w_.stride + ix];
    double d = 1.0 - srgbToLinear(std::clamp(v, 0.0f, 1.0f));
    if (invert_) d = 1.0 - d;
    return gamma_ == 1.0f ? d : std::pow(d, double(gamma_));
}

bool LumaWindowDensity::cellHasInk(CellId c) const {
    const size_t i = g_.index(c);
    return invert_ ? cellMax_[i] > 0.0f : cellMin_[i] < 1.0f;
}

WindowSiteField initialWindowState(const VoronoiSolverParams& p,
                                   const WindowGeometry& g) {
    WindowSiteField f(g);
    for (int cy = 0; cy < g.ch; ++cy)
        for (int cx = 0; cx < g.cw; ++cx) {
            const CellId c{g.cx0 + cx, g.cy0 + cy};
            f.cell(c) = initialCellState(p, c);
        }
    f.rebuildBounds(p.slots());
    return f;
}

WindowSiteField solveWindowIteration(const VoronoiSolverParams& p,
                                     int iteration, const WindowSiteField& old,
                                     const DensityAccessor& density) {
    const WindowGeometry& g = old.geometry();
    WindowSiteField next(g);
    for (int cy = 0; cy < g.ch; ++cy)
        for (int cx = 0; cx < g.cw; ++cx) {
            const CellId c{g.cx0 + cx, g.cy0 + cy};
            next.cell(c) = solveCell(p, iteration, c, old, density);
        }
    next.rebuildBounds(p.slots());
    return next;
}

WindowSiteField solveWindow(const VoronoiSolverParams& p,
                            const WindowGeometry& g, int iterations,
                            const DensityAccessor& density) {
    WindowSiteField f = initialWindowState(p, g);
    for (int it = 1; it <= iterations; ++it)
        f = solveWindowIteration(p, it, f, density);
    return f;
}

std::vector<CellRadii> finalWindowRadii(const VoronoiSolverParams& p,
                                        int iterations,
                                        const WindowSiteField& settled,
                                        const DensityAccessor& density) {
    const WindowGeometry& g = settled.geometry();
    std::vector<CellRadii> out(g.cellCount());
    for (int cy = 0; cy < g.ch; ++cy)
        for (int cx = 0; cx < g.cw; ++cx) {
            const CellId c{g.cx0 + cx, g.cy0 + cy};
            out[g.index(c)] = finalMassForCell(p, iterations, c, settled, density);
        }
    return out;
}

} // namespace grain
