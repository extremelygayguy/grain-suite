#include "tilegui/cal_sheet_widget.h"

#include <QFocusEvent>
#include <QFont>
#include <QKeyEvent>
#include <QMetaMethod>
#include <QMouseEvent>
#include <QPainter>
#include <QPaintEvent>
#include <QScreen>
#include <QTimer>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <limits>

#include "core/color.h"
#include "gui/style_kit.h"
#include "tile/marks.h"

namespace grain {

namespace {

// --- the adjustment, in CIE L* ------------------------------------------
// Every step is uniform in L*, never in code or area (see the header). The
// fine step is a shade under the 0.5 dL* edge-match JND, so one press is
// felt as a step but not as a jump; the coarse step is the biggest move
// that still lands inside a null rather than past it.
constexpr double kFineLstar = 0.35;
constexpr double kCoarseLstar = 2.0;
constexpr double kDragLstarPerDevicePx = 0.12;
constexpr double kFlipLstar = 8.0;
constexpr double kStartMinLstar = 6.0;
constexpr double kStartMaxLstar = 14.0;
// Above this the two settles disagree by more than ordinary human
// performance and the cell is worth redoing (linearize.cpp's verdict bars).
constexpr double kSpreadAmberLstar = 8.0;

// --- chrome -------------------------------------------------------------
constexpr int kBarHeightPx = 24;   // logical px, one line of DIN
constexpr int kWarnHeightPx = 22;
// The mat, as a fraction of the shorter side, floored so a small window
// still parts the sheet from the window frame.
constexpr double kMatFrac = 0.03;
constexpr double kMatMinPx = 8.0;

// The one duplicated millimetre constant in this file. cal_sheet.h:186-194
// states the rule ("every furniture line starts 2.0 mm in from the
// printable area's left edge") but the layout carries no field for it, so
// it is spelled here rather than re-derived from a text width. Same for
// the caption stack's rule height and leading (cal_sheet.cpp:33-34): the
// layout gives the stack's TOP and the cap heights, and the two gaps
// inside it are the renderer's own.
constexpr double kTextInsetMm = 2.0;
constexpr double kCaptionRuleMm = 0.8;
constexpr double kCaptionLeadMm = 0.3;

double clampd(double v, double lo, double hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

// The blue-noise threshold matrix, phased against the DEVICE pixel grid so
// every field on the surface is cut out of one continuous pattern. Split
// row/column so the row base is hoisted out of the inner loop, exactly as
// PlaneScreener does.
struct MaskTap {
    const std::vector<float>* m = nullptr;
    int phaseX = 0, phaseY = 0;
    size_t row(int y) const {
        const int n = screen::kBlueNoiseSize;
        return static_cast<size_t>((phaseY + y) % n) * static_cast<size_t>(n);
    }
    float at(size_t base, int x) const {
        const int n = screen::kBlueNoiseSize;
        return (*m)[base + static_cast<size_t>((phaseX + x) % n)];
    }
};

double nan() { return std::numeric_limits<double>::quiet_NaN(); }

// L*50, as a flat sRGB code.
//
// The mat is a viewing-condition control, not a measurement: it exists so
// the sheet is not judged against a #252525 window, and nothing is ever
// nulled against it. So a flat code is enough here — exactness is required
// only of the patch and of the paper field immediately around it.
QColor matColor() {
    const double y = screen::lstarInv(50.0);
    const int v = static_cast<int>(
        std::lround(linearToSrgb(static_cast<float>(y)) * 255.0f));
    return QColor(v, v, v);
}

// Sheet furniture ink. Toner on paper is not jet black either, and a pure
// #000 glyph two millimetres from a highlight patch is a harder local
// contrast than the print's, so the marks are softened a shade. They carry
// no tone, so nothing is measured against them.
QColor furnitureInk() { return QColor(30, 30, 30); }

} // namespace

// -------------------------------------------------------------- lifetime

CalSheetWidget::CalSheetWidget(QWidget* parent) : QWidget(parent) {
    // StrongFocus, because the whole surface is driven from the keyboard
    // and a click must not hand focus to whatever button sits behind it.
    setFocusPolicy(Qt::StrongFocus);
    // Every branch of paintEvent fills the widget (mat, or the paper field
    // in overlay mode), so Qt need not pre-clear it.
    setAttribute(Qt::WA_OpaquePaintEvent, true);
    setAutoFillBackground(false);
    setMinimumSize(480, 360);
    // The seed is arbitrary and deliberately NOT the printer's screen seed:
    // the print's dots are 600 dpi ink and these are display pixels, so a
    // shared seed would correlate nothing. Any full threshold permutation
    // gives an exact area per tile, which is all the method asks for.
    mask_ = screen::blueNoiseMask(1);
    rng_.seed(0x5EEDCA15u);
    cache_.reserve(8);
    typeClock_.start();
}

// ----------------------------------------------------------------- sheet

void CalSheetWidget::setSheet(const tile::CalSheetLayout& lo) {
    lo_ = lo;
    hasSheet_ = !lo_.patches.empty();
    cells_.assign(lo_.patches.size(), Cell{});
    order_ = lo_.matchOrder();
    cache_.clear();
    // Deterministic per sheet: two sessions on the same serial roll the
    // same start offsets, which is what makes a reported session
    // reproducible when a user says "it went wrong on C3".
    rng_.seed(static_cast<uint32_t>(lo_.permutationSeed ^
                                    (lo_.permutationSeed >> 32)));
    active_ = order_.empty() ? -1 : order_.front();
    if (active_ >= 0) randomizeActiveStart();
    emit activeChanged(active_);
    emitProgress();
    updateGeometry();
    update();
}

void CalSheetWidget::setMatchMode(screen::MatchMode m) {
    if (mode_ == m) return;
    mode_ = m;
    // Every recorded value is in the old mode's units and CalRound carries
    // exactly one `mode`, so the round cannot mix them. Converting the
    // settles at equal luminance would look kinder and would be a forgery:
    // a FlatGray settle inherits the display model's error and an AreaMix
    // one does not.
    for (Cell& c : cells_) {
        const bool skipped = c.skipped;
        c = Cell{};
        c.skipped = skipped;
    }
    cache_.clear();
    if (validPatch(active_)) randomizeActiveStart();
    emitProgress();
    update();
}

void CalSheetWidget::setDisplay(const screen::DisplayModel& d) {
    display_ = d;
    cache_.clear();
    update();
}

// ---------------------------------------------------------------- values

bool CalSheetWidget::validPatch(int i) const {
    return i >= 0 && static_cast<size_t>(i) < cells_.size();
}

double CalSheetWidget::value(int patch) const {
    if (!validPatch(patch)) return nan();
    const Cell& c = cells_[static_cast<size_t>(patch)];
    return c.has ? c.value : nan();
}

double CalSheetWidget::lightLimit() const {
    return mode_ == screen::MatchMode::AreaMix ? 0.0 : 255.0;
}

double CalSheetWidget::darkLimit() const {
    return mode_ == screen::MatchMode::AreaMix ? 1.0 : 0.0;
}

void CalSheetWidget::setValueEdited(int patch, double v, bool markTouched) {
    if (!validPatch(patch)) return;
    const double lo = std::min(lightLimit(), darkLimit());
    const double hi = std::max(lightLimit(), darkLimit());
    v = clampd(v, lo, hi);
    Cell& c = cells_[static_cast<size_t>(patch)];
    const bool same = c.has && std::abs(c.value - v) < 1e-12;
    c.value = v;
    c.has = true;
    if (markTouched) c.touched = true;
    if (same) return;
    update();
    // The direction is the side the CURRENT settle was started on, so the
    // wizard can label the settle asc/desc without tracking the bracket
    // itself. 0 when the cell was set from outside any bracket.
    emit valueChanged(patch, v, patch == active_ ? -c.startSide : 0);
}

void CalSheetWidget::setValue(int patch, double v) {
    setValueEdited(patch, v, true);
}

bool CalSheetWidget::touched(int patch) const {
    return validPatch(patch) && cells_[static_cast<size_t>(patch)].touched;
}

bool CalSheetWidget::skipped(int patch) const {
    return validPatch(patch) && cells_[static_cast<size_t>(patch)].skipped;
}

void CalSheetWidget::setSkipped(int patch, bool s) {
    if (!validPatch(patch)) return;
    // The c==0 and c==1 cells are the two measurements that give every
    // other one meaning (linearize.h:6-13); skipping one does not degrade
    // the round, it destroys it.
    if (s && lo_.patches[static_cast<size_t>(patch)].required) return;
    Cell& c = cells_[static_cast<size_t>(patch)];
    if (c.skipped == s) return;
    c.skipped = s;
    update();
    emit skipToggled(patch, s);
    emitProgress();
}

int CalSheetWidget::untouchedCount() const {
    int n = 0;
    for (const Cell& c : cells_)
        if (!c.touched && !c.skipped) ++n;
    return n;
}

int CalSheetWidget::settleCount(int patch) const {
    return validPatch(patch) ? cells_[static_cast<size_t>(patch)].settles : 0;
}

int CalSheetWidget::completedCount() const {
    const int need = settlesRequired();
    int n = 0;
    for (const Cell& c : cells_)
        if (c.skipped || c.settles >= need) ++n;
    return n;
}

void CalSheetWidget::emitProgress() {
    emit progressChanged(completedCount(), static_cast<int>(cells_.size()));
}

void CalSheetWidget::resetPatch(int patch) {
    if (!validPatch(patch)) return;
    cells_[static_cast<size_t>(patch)] = Cell{};
    if (patch == active_) randomizeActiveStart();
    emitProgress();
    update();
}

// ------------------------------------------------------------------ tone
//
// One pair of functions carries the whole two-mode split, and everything
// else in this file steps in L* through them. AreaMix is exact by
// construction — the reference IS a mixture of display black and display
// white, so its luminance is the area fraction, with the panel's transfer
// curve algebraically absent. FlatGray goes through DisplayModel and
// inherits its model error, which is the entire reason it is the
// cross-check path and not the default.
//
// Flare appears in both, and only as a normalization: it is common-mode
// and cancels in the endpoint normalization the fit performs. It is here
// so that a step near black is a real perceptual step rather than a step
// on a luminance the panel cannot deliver.

double CalSheetWidget::luminanceOf(double v) const {
    if (mode_ == screen::MatchMode::FlatGray) return display_.luminance(v);
    const double a = clampd(v, 0.0, 1.0);
    const double f = clampd(display_.flare, 0.0, 1.0);
    return (1.0 - a + f) / (1.0 + f);
}

double CalSheetWidget::valueForLuminance(double y) const {
    if (mode_ == screen::MatchMode::FlatGray) return display_.codeFor(y);
    const double f = clampd(display_.flare, 0.0, 1.0);
    return clampd(1.0 + f - y * (1.0 + f), 0.0, 1.0);
}

double CalSheetWidget::lstarOf(double v) const {
    return screen::lstar(luminanceOf(v));
}

double CalSheetWidget::valueForLstar(double l) const {
    return valueForLuminance(screen::lstarInv(clampd(l, 0.0, 100.0)));
}

double CalSheetWidget::valueForCoverage(double c) const {
    c = clampd(c, 0.0, 1.0);
    // AreaMix: the reference is a dot field, so a perfect printer's
    // coverage IS the area fraction — no display term enters at all.
    if (mode_ == screen::MatchMode::AreaMix) return c;
    // FlatGray: the code whose panel output is the reflectance 1 - c.
    // codeFor() removes the flare term the same way luminanceOf() adds it,
    // so the two modes name the same luminance for the same coverage.
    const double f = clampd(display_.flare, 0.0, 1.0);
    return display_.codeFor((1.0 - c + f) / (1.0 + f));
}

double CalSheetWidget::idealValue(int patch) const {
    if (!validPatch(patch)) return lightLimit();
    return valueForCoverage(
        lo_.patches[static_cast<size_t>(patch)].actualCoverage);
}

void CalSheetWidget::nudgeLstar(double deltaLstar) {
    if (!validPatch(active_)) return;
    Cell& c = cells_[static_cast<size_t>(active_)];
    if (c.skipped) return;
    const double base = c.has ? c.value : idealValue(active_);
    setValueEdited(active_, valueForLstar(lstarOf(base) + deltaLstar), true);
}

// --------------------------------------------------------- the bracket

int CalSheetWidget::orderPos(int patch) const {
    for (size_t i = 0; i < order_.size(); ++i)
        if (order_[i] == patch) return static_cast<int>(i);
    return -1;
}

void CalSheetWidget::setActive(int patch) {
    if (!validPatch(patch) || patch == active_) return;
    active_ = patch;
    dragging_ = false;
    Cell& c = cells_[static_cast<size_t>(patch)];
    // A cell arrived at for the first time gets its randomized start here,
    // so the widget is correct on its own; the wizard calling
    // randomizeActiveStart() straight afterwards simply re-rolls it.
    if (!c.has && c.settles == 0 && !c.skipped) randomizeActiveStart();
    emit activeChanged(patch);
    update();
}

void CalSheetWidget::randomizeActiveStart() {
    if (!validPatch(active_)) return;
    Cell& c = cells_[static_cast<size_t>(active_)];
    c.settles = 0;
    c.dir[0] = c.dir[1] = 0;
    c.touched = false;   // a fresh bracket has not been worked yet
    const tile::CalPatch& p = lo_.patches[static_cast<size_t>(active_)];

    // The side alternates cell to cell, so a directional bias in the
    // observer averages out across the sheet as well as within a cell.
    int side = (orderPos(active_) % 2 == 0) ? 1 : -1;
    // The two endpoints sit ON a limit: paper white cannot be approached
    // from lighter than display white, nor solid black from darker than
    // display black. Forcing the only usable side keeps the start a real
    // offset instead of a clamp back onto the ideal.
    if (p.actualCoverage <= 0.0) side = -1;
    if (p.actualCoverage >= 1.0) side = 1;

    std::uniform_real_distribution<double> mag(kStartMinLstar,
                                               kStartMaxLstar);
    c.startSide = side;
    const double l = lstarOf(idealValue(active_)) +
                     static_cast<double>(side) * mag(rng_);
    setValueEdited(active_, valueForLstar(l), false);
    update();
}

void CalSheetWidget::flipActiveBracket() {
    if (!validPatch(active_)) return;
    Cell& c = cells_[static_cast<size_t>(active_)];
    if (c.settles < 1) return;
    // dir[0] is the approach direction (+1 from darker), so the side the
    // first settle STARTED on is its negation. The second start goes the
    // other way, kFlipLstar off the value the observer just chose.
    const int firstSide = c.dir[0] >= 0 ? -1 : 1;
    c.startSide = -firstSide;
    c.touched = false;
    setValueEdited(active_,
                   valueForLstar(lstarOf(c.settled[0]) -
                                 kFlipLstar * static_cast<double>(firstSide)),
                   false);
    update();
}

void CalSheetWidget::setTwoSettle(bool on) {
    if (twoSettle_ == on) return;
    twoSettle_ = on;
    emitProgress();   // the completion bar moved under everyone's feet
    update();
}

void CalSheetWidget::setAutoSettleFlow(bool on) { autoFlow_ = on; }

double CalSheetWidget::spreadLstar(int patch) const {
    if (!validPatch(patch)) return nan();
    const Cell& c = cells_[static_cast<size_t>(patch)];
    if (c.settles < 2) return nan();
    return std::abs(lstarOf(c.settled[0]) - lstarOf(c.settled[1]));
}

screen::PatchMeasurement CalSheetWidget::measurement(int patch) const {
    screen::PatchMeasurement m;
    if (!validPatch(patch)) return m;
    const tile::CalPatch& p = lo_.patches[static_cast<size_t>(patch)];
    const Cell& c = cells_[static_cast<size_t>(patch)];
    m.index = p.index;
    m.gray = p.grayByte;
    // The EXACT pre-LUT coverage, straight off the layout — which computed
    // it as coverageForGray(grayByte, grayGamma), never as the nominal
    // ladder percentage (linearize.h:100-103).
    m.coverage = p.actualCoverage;
    m.duplicateOf = p.duplicateOf;
    m.skipped = c.skipped;
    for (int k = 0; k < c.settles && k < 2; ++k) {
        if (c.dir[k] >= 0)
            m.matchAsc = c.settled[k];   // arrived from darker
        else
            m.matchDesc = c.settled[k];
    }
    // Two settles taken from the SAME side overwrite each other here on
    // purpose. Reporting them as a bracket would hand the fit a precision
    // estimate that measures nothing but the observer's repeatability of
    // one approach, and |asc - desc| / 2 becomes the patch's weight.
    return m;
}

std::vector<screen::PatchMeasurement> CalSheetWidget::measurements() const {
    std::vector<screen::PatchMeasurement> out;
    out.reserve(cells_.size());
    for (size_t i = 0; i < cells_.size(); ++i)
        out.push_back(measurement(static_cast<int>(i)));
    return out;
}

void CalSheetWidget::recordSettle() {
    if (!validPatch(active_)) return;
    Cell& c = cells_[static_cast<size_t>(active_)];
    if (c.skipped || !c.has) return;
    if (c.settles < 2) {
        c.settled[c.settles] = c.value;
        c.dir[c.settles] = -c.startSide;
        ++c.settles;
    }
    // Emitted whether or not this widget is sequencing the bracket: the
    // wizard's own state machine hangs off it.
    emit settleRequested(active_);

    if (c.settles >= settlesRequired()) {
        const double sp = spreadLstar(active_);
        if (std::isfinite(sp)) emit spreadChanged(active_, sp);
        emit patchMeasured(measurement(active_));
        emitProgress();
        if (autoFlow_) advanceToNextIncomplete();
    } else if (autoFlow_) {
        flipActiveBracket();
    }
    update();
}

void CalSheetWidget::stepActive(int delta) {
    if (order_.empty()) return;
    const int n = static_cast<int>(order_.size());
    int pos = orderPos(active_);
    if (pos < 0) pos = 0;
    pos = ((pos + delta) % n + n) % n;
    setActive(order_[static_cast<size_t>(pos)]);
}

void CalSheetWidget::advanceToNextIncomplete() {
    if (order_.empty()) return;
    const int n = static_cast<int>(order_.size());
    const int need = settlesRequired();
    int pos = orderPos(active_);
    if (pos < 0) pos = 0;
    for (int k = 1; k <= n; ++k) {
        const int cand = order_[static_cast<size_t>((pos + k) % n)];
        const Cell& c = cells_[static_cast<size_t>(cand)];
        if (!c.skipped && c.settles < need) {
            setActive(cand);
            return;
        }
    }
    // Nothing left to match: stay put rather than wrap onto a finished
    // cell, so the last Enter of a sheet does not look like a restart.
}

// -------------------------------------------------------------- geometry
//
// Resolved in DEVICE pixels first, divided by the ratio only at the moment
// of painting. Every rectangle on the sheet comes out of tile::normRectPx()
// against the sheet's device-pixel span — the same call the BitPlane
// renderer makes against the printer's — so screen and paper round
// identically and abutting rects abut on both.

bool CalSheetWidget::integerScale() const {
    const double dpr = devicePixelRatioF();
    return dpr >= 0.5 &&
           std::abs(dpr - static_cast<double>(std::lround(dpr))) < 1e-6;
}

bool CalSheetWidget::exactnessOk() const {
    // FlatGray paints a uniform code, so a fractional scale costs it
    // nothing: there is no dither for the compositor to filter away.
    return mode_ == screen::MatchMode::FlatGray || integerScale();
}

QString CalSheetWidget::exactnessProblem() const {
    if (exactnessOk()) return QString();
    return tr("Display scale is %1x, which is not a whole number. The "
              "reference dither cannot be drawn one image pixel per screen "
              "pixel, and the compositor filters it into a flat grey whose "
              "value depends on the panel — the measurement would look fine "
              "and be wrong. Switch the reference to Solid grey, or set this "
              "display to a 100% or 200% scale.")
        .arg(devicePixelRatioF(), 0, 'f', 2);
}

void CalSheetWidget::checkExactness() {
    if (exactnessOk()) {
        warnedDpr_ = 0.0;
        return;
    }
    const double dpr = devicePixelRatioF();
    if (std::abs(warnedDpr_ - dpr) < 1e-6) return;
    warnedDpr_ = dpr;
    // Never emitted straight out of paintEvent: a listener that answers
    // with a QMessageBox would spin a nested event loop underneath the
    // active QPainter.
    const QString why = exactnessProblem();
    QTimer::singleShot(0, this,
                       [this, why] { emit exactnessCompromised(why); });
}

// The area the sheet is fitted into: the widget less the status bar and,
// when the scale is fractional, less the warning strip. Both bands are
// OUTSIDE the comparison zone by construction — which is also why turning
// chrome on or off, or falling back to FlatGray on a fractionally scaled
// display, re-fits the sheet and moves every patch a few pixels. That is
// the right trade: a band overlapping the surround would be a measurement
// error, where a re-fit is only a redraw.
QRectF CalSheetWidget::matchZone() const {
    QRectF r(0.0, 0.0, static_cast<double>(width()),
             static_cast<double>(height()));
    if (chrome_) r.setBottom(r.bottom() - kBarHeightPx);
    if (!exactnessOk()) r.setTop(r.top() + kWarnHeightPx);
    return r;
}

QRect CalSheetWidget::sheetDevRect() const {
    if (!hasSheet_ || !(lo_.printableWmm > 0.0) || !(lo_.printableHmm > 0.0))
        return QRect();
    const double dpr = devicePixelRatioF();
    const QRectF z = matchZone();
    QRect dev(qRound(z.x() * dpr), qRound(z.y() * dpr),
              qRound(z.width() * dpr), qRound(z.height() * dpr));
    if (dev.width() <= 0 || dev.height() <= 0) return QRect();
    const int mat = static_cast<int>(std::lround(
        std::max(kMatMinPx * dpr,
                 kMatFrac * std::min(dev.width(), dev.height()))));
    dev.adjust(mat, mat, -mat, -mat);
    if (dev.width() <= 0 || dev.height() <= 0) return QRect();

    // The PRINTABLE area, not the paper: every normalized coordinate the
    // layout carries is relative to it, and the hardware margin is a strip
    // of paper carrying nothing to compare.
    const double aspect = lo_.printableWmm / lo_.printableHmm;
    int w = dev.width();
    int h = static_cast<int>(std::lround(static_cast<double>(w) / aspect));
    if (h > dev.height()) {
        h = dev.height();
        w = static_cast<int>(std::lround(static_cast<double>(h) * aspect));
    }
    return QRect(dev.x() + (dev.width() - w) / 2,
                 dev.y() + (dev.height() - h) / 2, w, h);
}

QRectF CalSheetWidget::devToLogical(const QRect& dev) const {
    const double dpr = devicePixelRatioF();
    return QRectF(dev.x() / dpr, dev.y() / dpr, dev.width() / dpr,
                  dev.height() / dpr);
}

QRectF CalSheetWidget::sheetRect() const {
    return devToLogical(sheetDevRect());
}

QRect CalSheetWidget::normDevRect(double nx, double ny, double nw,
                                  double nh) const {
    const QRect sd = sheetDevRect();
    if (sd.isEmpty()) return QRect();
    const tile::PxRect r = tile::normRectPx(nx, ny, nw, nh, sd.width(),
                                            sd.height());
    return QRect(sd.x() + static_cast<int>(r.x), sd.y() + static_cast<int>(r.y),
                 static_cast<int>(r.w), static_cast<int>(r.h));
}

QRect CalSheetWidget::patchDevRect(int i) const {
    if (!validPatch(i)) return QRect();
    // Overlay mode moves the cell in play to a fixed anchor at true
    // physical size; the rest of the sheet is not on screen at all, so
    // asking for another cell's rectangle is answered with nothing.
    if (overlay_) {
        if (i != active_) return QRect();
        const double dpr = devicePixelRatioF();
        const QRectF r = overlayPatchRect();
        return QRect(qRound(r.x() * dpr), qRound(r.y() * dpr),
                     qRound(r.width() * dpr), qRound(r.height() * dpr));
    }
    const tile::CalPatch& p = lo_.patches[static_cast<size_t>(i)];
    return normDevRect(p.nx, p.ny, p.nw, p.nh);
}

QRectF CalSheetWidget::patchRect(int i) const {
    return devToLogical(patchDevRect(i));
}

double CalSheetWidget::pxPerMmX() const {
    const QRect sd = sheetDevRect();
    if (sd.isEmpty() || !(lo_.printableWmm > 0.0)) return 0.0;
    return static_cast<double>(sd.width()) / lo_.printableWmm;
}

double CalSheetWidget::pxPerMmY() const {
    const QRect sd = sheetDevRect();
    if (sd.isEmpty() || !(lo_.printableHmm > 0.0)) return 0.0;
    return static_cast<double>(sd.height()) / lo_.printableHmm;
}

QRectF CalSheetWidget::overlayPatchRect() const {
    const QRectF z = matchZone();
    if (!validPatch(active_)) return QRectF(z.center(), QSizeF(0, 0));
    const tile::CalPatch& p = lo_.patches[static_cast<size_t>(active_)];
    // True physical size, so the printed patch laid on the glass abuts an
    // on-screen patch of the same dimensions. QScreen::physicalDotsPerInch
    // is EDID-derived and does occasionally lie; a few per cent of size
    // error costs a juxtaposed null nothing, which is why overlay mode can
    // afford to trust it where nothing else in this file does.
    const QScreen* s = screen();
    const double dpiX = s && s->physicalDotsPerInchX() > 1.0
                            ? s->physicalDotsPerInchX()
                            : 96.0;
    const double dpiY = s && s->physicalDotsPerInchY() > 1.0
                            ? s->physicalDotsPerInchY()
                            : 96.0;
    const double wMm = p.nw * lo_.printableWmm;
    const double hMm = p.nh * lo_.printableHmm;
    double w = wMm / 25.4 * dpiX;
    double h = hMm / 25.4 * dpiY;
    // A window too small for the true size gets the largest rectangle that
    // fits, keeping the aspect: a clipped patch has no shared edge to null
    // against, which would be worse than a scaled one.
    const double fit = std::min(1.0, std::min((z.width() - 16.0) / w,
                                              (z.height() - 16.0) / h));
    if (fit < 1.0 && fit > 0.0) {
        w *= fit;
        h *= fit;
    }
    return QRectF(z.center().x() - w * 0.5, z.center().y() - h * 0.5, w, h);
}

int CalSheetWidget::patchAtWidget(const QPointF& pos) const {
    if (!hasSheet_) return -1;
    if (overlay_)
        return overlayPatchRect().contains(pos) ? active_ : -1;
    const QRectF sr = sheetRect();
    if (sr.isEmpty() || !sr.contains(pos)) return -1;
    return lo_.patchAt((pos.x() - sr.x()) / sr.width(),
                       (pos.y() - sr.y()) / sr.height());
}

QSize CalSheetWidget::sizeHint() const {
    const double aspect = hasSheet_ && lo_.printableHmm > 0.0
                              ? lo_.printableWmm / lo_.printableHmm
                              : 297.0 / 210.0;
    const int w = 960;
    const int h = static_cast<int>(std::lround(w / aspect)) +
                  (chrome_ ? kBarHeightPx : 0);
    return QSize(w, h);
}

// ---------------------------------------------------------- the dither

const QImage& CalSheetWidget::fieldImage(const QRect& dev,
                                         double value) const {
    const double dpr = devicePixelRatioF();
    const int N = screen::kBlueNoiseSize;
    // The phase is taken from the rectangle's position on the DEVICE grid,
    // so a patch and the paper field around it are cut out of one
    // continuous pattern rather than each restarting the tile — a restart
    // would put a visible seam exactly where the null is made.
    const int phaseX = ((dev.x() % N) + N) % N;
    const int phaseY = ((dev.y() % N) + N) % N;

    for (const Cached& c : cache_)
        if (c.w == dev.width() && c.h == dev.height() && c.phaseX == phaseX &&
            c.phaseY == phaseY && c.mode == mode_ &&
            std::abs(c.dpr - dpr) < 1e-9 && std::abs(c.value - value) < 1e-12)
            return c.img;

    Cached entry;
    entry.w = dev.width();
    entry.h = dev.height();
    entry.phaseX = phaseX;
    entry.phaseY = phaseY;
    entry.value = value;
    entry.dpr = dpr;
    entry.mode = mode_;
    // RGB32 rather than Grayscale8: a grayscale image is a colour-space
    // conversion away from the framebuffer on some platforms, and this
    // image must reach the panel byte for byte.
    QImage img(dev.width(), dev.height(), QImage::Format_RGB32);
    // The one line the whole exactness claim rests on: with an integer
    // ratio Qt blits an image whose devicePixelRatio matches the painter's
    // 1:1, untouched and unfiltered.
    img.setDevicePixelRatio(dpr);

    const bool haveMask =
        mask_ && mask_->size() == static_cast<size_t>(N) * N;
    if (mode_ == screen::MatchMode::FlatGray) {
        const double code = clampd(value, 0.0, 255.0);
        const int lo = static_cast<int>(std::floor(code));
        const int hi = std::min(255, lo + 1);
        const double frac = code - static_cast<double>(lo);
        // A fractional scale is filtered by the compositor, so on such a
        // display the fractional code is rounded away rather than dithered:
        // that keeps exactnessOk()'s promise that FlatGray has nothing for
        // the compositor to destroy, at the price of one code step (~0.35
        // dL*) of quantization in a path that already carries the display
        // model's error.
        if (frac <= 1e-9 || !haveMask || !integerScale()) {
            const int v = static_cast<int>(std::lround(code));
            img.fill(qRgb(v, v, v));
        } else {
            // A fractional code is dithered between the two neighbouring
            // codes at exactly its fraction, so the FlatGray cross-check
            // is not quantized coarser than the L* step it is nudged by.
            const QRgb a = qRgb(hi, hi, hi), b = qRgb(lo, lo, lo);
            const MaskTap tap{mask_.get(), phaseX, phaseY};
            for (int y = 0; y < dev.height(); ++y) {
                QRgb* row = reinterpret_cast<QRgb*>(img.scanLine(y));
                const size_t base = tap.row(y);
                for (int x = 0; x < dev.width(); ++x)
                    row[x] =
                        frac > static_cast<double>(tap.at(base, x)) ? a : b;
            }
        }
    } else {
        const double a = clampd(value, 0.0, 1.0);
        const QRgb black = qRgb(0, 0, 0), white = qRgb(255, 255, 255);
        if (a <= 0.0 || !haveMask) {
            img.fill(a > 0.5 ? black : white);
        } else if (a >= 1.0) {
            img.fill(black);
        } else {
            // Ink where a > threshold: the PlaneScreener's own rule
            // (screen.cpp:526), against the same mask, so a tile of this
            // dither carries exactly the area fraction the printer's
            // screen would have inked.
            const MaskTap tap{mask_.get(), phaseX, phaseY};
            for (int y = 0; y < dev.height(); ++y) {
                QRgb* row = reinterpret_cast<QRgb*>(img.scanLine(y));
                const size_t base = tap.row(y);
                for (int x = 0; x < dev.width(); ++x)
                    row[x] = a > static_cast<double>(tap.at(base, x)) ? black
                                                                     : white;
            }
        }
    }
    entry.img = std::move(img);

    // Round-robin over a reserved eight: the paper field is a megapixel and
    // constant, the active patch changes on every nudge, and the reserve
    // means no reallocation can invalidate a reference handed out earlier
    // in the same paint.
    if (cache_.size() < 8) {
        cache_.push_back(std::move(entry));
        return cache_.back().img;
    }
    cacheNext_ = (cacheNext_ + 1) % cache_.size();
    cache_[cacheNext_] = std::move(entry);
    return cache_[cacheNext_].img;
}

void CalSheetWidget::paintPatch(QPainter& p, const QRectF& r,
                                double value) const {
    const double dpr = devicePixelRatioF();
    const QRect dev(qRound(r.x() * dpr), qRound(r.y() * dpr),
                    qRound(r.width() * dpr), qRound(r.height() * dpr));
    if (dev.width() <= 0 || dev.height() <= 0) return;
    p.drawImage(QPointF(dev.x() / dpr, dev.y() / dpr), fieldImage(dev, value));
}

double CalSheetWidget::paperValue() const {
    const int w = hasSheet_ ? lo_.whiteIndex() : -1;
    // While the paper-white cell is the one being adjusted, the field falls
    // back to the light limit: a field painted at the value under the
    // observer's hands would make that patch invisible, and it is the one
    // patch that must be nulled before any other has a surround at all.
    if (validPatch(w) && w != active_) {
        const Cell& c = cells_[static_cast<size_t>(w)];
        if (c.has && c.settles > 0) return c.value;
    }
    return lightLimit();
}

// -------------------------------------------------------------- painting

namespace {

// Fill a rectangle given in device pixels. Hairlines on this surface are
// furniture, so they are placed on whole device pixels and never
// antialiased into a grey smear that reads as tone.
void fillDev(QPainter& p, double dpr, int64_t x, int64_t y, int64_t w,
             int64_t h, const QColor& c) {
    if (w <= 0 || h <= 0) return;
    p.fillRect(QRectF(static_cast<double>(x) / dpr,
                      static_cast<double>(y) / dpr,
                      static_cast<double>(w) / dpr,
                      static_cast<double>(h) / dpr),
               c);
}

int64_t markTextWidthPx(const std::string& s, int scale) {
    return 6LL * scale * static_cast<int64_t>(s.size());
}

} // namespace

void CalSheetWidget::drawMarkText(QPainter& p, const std::string& s,
                                  int64_t devX, int64_t devY, double capMm,
                                  const QColor& ink) const {
    // EVERY string goes through the sheet's own sanitizer, for the same
    // reason the printed sheet does: the 5x7 font silently advances the pen
    // for a glyph it lacks, so an unsupported character would be blank here
    // and blank on paper in different places.
    const std::string t = tile::sanitizeLabel(s);
    if (t.empty() || capMm <= 0.0) return;
    const double perMm = pxPerMmY();
    if (perMm <= 0.0) return;
    // marks.cpp:155-156's physical-sizing idiom, at the screen's own
    // effective resolution instead of the printer's.
    const int scale =
        std::max(1, static_cast<int>(std::lround(capMm * perMm / 7.0)));
    const int64_t w = markTextWidthPx(t, scale);
    const int64_t h = 7LL * scale;
    if (w <= 0 || h <= 0 || w > 1 << 15 || h > 1 << 15) return;

    // The same bitmap font the sheet is stamped with, so a glyph is the
    // same shape on both — a cell code read off the screen and off the
    // paper must be the same picture, not two different typefaces.
    QImage img(static_cast<int>(w), static_cast<int>(h),
               QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    const QRgb rgb = qRgba(ink.red(), ink.green(), ink.blue(), 255);
    tile::drawText(t.c_str(), 0, 0, scale,
                   [&img, rgb, w, h](int64_t x, int64_t y) {
                       if (x < 0 || y < 0 || x >= w || y >= h) return;
                       reinterpret_cast<QRgb*>(
                           img.scanLine(static_cast<int>(y)))[x] = rgb;
                   });
    const double dpr = devicePixelRatioF();
    img.setDevicePixelRatio(dpr);
    p.drawImage(QPointF(static_cast<double>(devX) / dpr,
                        static_cast<double>(devY) / dpr),
                img);
}

void CalSheetWidget::drawMarkTextCentred(QPainter& p, const std::string& s,
                                         int64_t boxDevX, int64_t boxDevW,
                                         int64_t devY, double capMm,
                                         const QColor& ink) const {
    // renderCalSheet's textCentred (cal_sheet.cpp:837-846), at the screen's
    // resolution instead of the printer's. The layout hands both renderers
    // the same normalized BOX and each solves the origin itself, because a
    // pre-solved origin would carry one of the two glyph pitches and be
    // wrong on the other surface.
    const std::string t = tile::sanitizeLabel(s);
    if (t.empty() || !(capMm > 0.0)) return;
    const double perMm = pxPerMmY();
    if (perMm <= 0.0) return;
    const int scale =
        std::max(1, static_cast<int>(std::lround(capMm * perMm / 7.0)));
    const int64_t tw = markTextWidthPx(t, scale);
    // Clamped into the sheet the way the printer clamps into the plane: a
    // label wider than its column is shifted rather than shaved, and the
    // layout has already shrunk the cap to make that rare (capToFit).
    const QRect sd = sheetDevRect();
    const int64_t left = sd.x();
    const int64_t right = std::max<int64_t>(left, sd.x() + sd.width() - tw);
    const int64_t tx =
        std::clamp<int64_t>(boxDevX + (boxDevW - tw) / 2, left, right);
    drawMarkText(p, t, tx, devY, capMm, ink);
}

void CalSheetWidget::drawTick(QPainter& p, const tile::CalPatch& cp,
                              const QColor& ink) const {
    // The BOUNDARY tick, exactly as renderCalSheet stamps it
    // (cal_sheet.cpp:888-892): one vertical stroke at the swatch's left
    // edge, in the clear air of the label band, plus a closing stroke at
    // the right edge when the swatch ends its row. Swatches abut, so one
    // stroke per left edge is one stroke per boundary — a stroke on both
    // sides of every swatch would double the ink on every shared edge and
    // read as a keyline. It is a tick and not a keyline for the same reason
    // the corner marks were: the c == 0 swatch is entirely unprinted, and a
    // box round it would put a contrast edge against the one field that has
    // to stay pure paper.
    const QRect t = normDevRect(cp.nx, cp.tickNy, cp.nw, cp.tickNh);
    if (t.height() <= 0 || t.width() <= 0) return;
    const double dpr = devicePixelRatioF();
    const int64_t thick =
        std::max<int64_t>(1, std::llround(lo_.tickThickMm * pxPerMmX()));
    fillDev(p, dpr, t.x(), t.y(), thick, t.height(), ink);
    if (cp.rowEnd)
        fillDev(p, dpr, t.x() + t.width() - thick, t.y(), thick, t.height(),
                ink);
}

void CalSheetWidget::drawHatch(QPainter& p, const QRectF& r,
                               bool cross) const {
    if (r.isEmpty()) return;
    p.save();
    p.setClipRect(r);
    // A 45-degree hairline hatch, light enough to read as "no value here"
    // rather than as a tone. Skipped cells get both diagonals so the two
    // states cannot be confused across a glance at the whole sheet.
    p.setPen(QPen(QColor(0xb4, 0xb4, 0xb4), 1.0));
    const double step = 9.0;
    const double span = r.width() + r.height();
    for (double o = 0.0; o < span; o += step) {
        p.drawLine(QPointF(r.left() + o, r.top()),
                   QPointF(r.left(), r.top() + o));
        if (cross)
            p.drawLine(QPointF(r.right() - o, r.top()),
                       QPointF(r.right(), r.top() + o));
    }
    p.restore();
}

void CalSheetWidget::drawFurniture(QPainter& p) const {
    const QRect sd = sheetDevRect();
    if (sd.isEmpty()) return;
    p.save();
    // Text runs off the printable area on paper only by being clipped at
    // the imaging boundary; the same must be true here.
    p.setClipRect(sheetRect());
    const QColor ink = furnitureInk();
    const double H = static_cast<double>(sd.height());
    const int64_t insetX = std::llround(kTextInsetMm * pxPerMmX());
    const int64_t textX = sd.x() + insetX;

    drawMarkText(p, lo_.titleText, textX,
                 sd.y() + std::llround(lo_.titleNy * H), lo_.titleCapMm, ink);
    drawMarkText(p, lo_.setupText, textX,
                 sd.y() + std::llround(lo_.setupNy * H), lo_.setupCapMm, ink);
    drawMarkText(p, lo_.footerText, textX,
                 sd.y() + std::llround(lo_.footerNy * H), lo_.footerCapMm, ink);

    for (size_t i = 0; i < lo_.patches.size(); ++i) {
        const tile::CalPatch& cp = lo_.patches[i];
        const int idx = static_cast<int>(i);
        // FOCUS MODE BLANKS THE WHOLE LABEL BAND, not just the swatches.
        // Leaving the numbers up while the fields are hidden would hand the
        // observer the ladder they cannot see — "this is rung 9 of 16" is
        // enough to interpolate from — and the strip is monotone precisely
        // so the paper reads as a ladder. The tick goes with it: a tick
        // with no swatch above it marks nothing.
        if (focus_ && idx != active_) continue;
        // The swatch in play is marked in the house accent, and marked ONLY
        // on its tick and its step number — both of which sit clear of the
        // field by tickOffsetMm, so the marker cannot bias the null it
        // labels.
        const QColor markInk = idx == active_ ? accent() : ink;
        drawTick(p, cp, markInk);
        // The label box, through normRectPx, so the number is centred on
        // the same column the printer centred it in.
        const QRect lb = normDevRect(cp.labelNx, cp.labelNy, cp.labelNw, 0.0);
        drawMarkTextCentred(p, cp.label, lb.x(), lb.width(),
                            sd.y() + std::llround(cp.labelNy * H),
                            cp.labelCapMm, markInk);
        // The printed nominal coverage is on the paper by request, and it
        // is an anchor: a swatch captioned "50 PCT" invites matching what
        // 50 pct ought to look like instead of matching the swatch. On
        // paper that trade is worth it — a sheet nobody can read back a
        // week later is worse. On screen it is not: the observer is holding
        // the paper, so the number is already available to them, and here
        // it would sit in the surround of the null being made. So it is
        // drawn only when the whole sheet is on show, never in focus mode,
        // and never in the accent that would draw the eye to it.
        if (!focus_ && !cp.valueText.empty() && cp.valueCapMm > 0.0)
            drawMarkTextCentred(p, cp.valueText, lb.x(), lb.width(),
                                sd.y() + std::llround(cp.valueNy * H),
                                cp.valueCapMm, ink);
    }

    drawMetaBlock(p);
    p.restore();
}

void CalSheetWidget::drawMetaBlock(QPainter& p) const {
    // The job record the sheet prints into labelled fields: what we already
    // know is pre-filled, and what only a human can supply is a ruled
    // blank. It is drawn in both focus and review mode — it lives at the
    // foot of the page with the footer and the title, carries no tone, and
    // is never in the surround of a swatch — but it is chrome, so H hides
    // it along with everything else.
    const QRect sd = sheetDevRect();
    if (sd.isEmpty()) return;
    const double dpr = devicePixelRatioF();
    const double H = static_cast<double>(sd.height());
    const QColor ink = furnitureInk();
    // The rule is a horizontal hairline, so its thickness is a Y span.
    const int64_t ruleH =
        std::max<int64_t>(1, std::llround(lo_.metaRuleThickMm * pxPerMmY()));

    if (lo_.metaDividerNy > 0.0) {
        const QRect d =
            normDevRect(lo_.metaNx, lo_.metaDividerNy, lo_.metaNw, 0.0);
        fillDev(p, dpr, d.x(), d.y(), d.width(), ruleH, ink);
    }
    for (const tile::CalInfoField& f : lo_.infoFields) {
        // One rect for the field: its rule IS the box, and the label sits
        // above it and the value on it (cal_sheet.h:116-118).
        const QRect box = normDevRect(f.nx, f.ruleNy, f.nw, 0.0);
        drawMarkText(p, f.label, box.x(),
                     sd.y() + std::llround(f.labelNy * H), f.labelCapMm, ink);
        // A write-in field prints its label and its rule and nothing else:
        // the blank IS the point.
        if (!f.value.empty())
            drawMarkText(p, f.value, box.x(),
                         sd.y() + std::llround(f.valueNy * H), f.valueCapMm,
                         ink);
        fillDev(p, dpr, box.x(), box.y(), box.width(), ruleH, ink);
    }
    if (!lo_.notesLabel.empty()) {
        const QRect n = normDevRect(lo_.metaNx, lo_.notesNy, lo_.metaNw, 0.0);
        drawMarkText(p, lo_.notesLabel, n.x(),
                     sd.y() + std::llround(lo_.notesNy * H), lo_.notesCapMm,
                     ink);
    }
    for (double ny : lo_.noteRuleNy) {
        const QRect n = normDevRect(lo_.metaNx, ny, lo_.metaNw, 0.0);
        fillDev(p, dpr, n.x(), n.y(), n.width(), ruleH, ink);
    }
}

void CalSheetWidget::paintRamp(QPainter& p, const QRect& dev) const {
    if (dev.isEmpty()) return;
    const double dpr = devicePixelRatioF();
    const int N = screen::kBlueNoiseSize;
    const bool haveMask =
        mask_ && mask_->size() == static_cast<size_t>(N) * N;
    QImage img(dev.width(), dev.height(), QImage::Format_RGB32);
    img.setDevicePixelRatio(dpr);
    const int phaseX = ((dev.x() % N) + N) % N;
    const int phaseY = ((dev.y() % N) + N) % N;
    const QRgb black = qRgb(0, 0, 0), white = qRgb(255, 255, 255);

    // One column per device pixel, coverage rising exactly as the printed
    // ramp's does (cal_sheet.cpp's rampRow), so the on-screen band is the
    // IDEAL the paper's band is judged against rather than a second render
    // of the same imperfection.
    std::vector<double> col(static_cast<size_t>(dev.width()), 0.0);
    for (int x = 0; x < dev.width(); ++x)
        col[static_cast<size_t>(x)] =
            dev.width() > 1 ? static_cast<double>(x) /
                                  static_cast<double>(dev.width() - 1)
                            : 0.0;
    const MaskTap tap{mask_.get(), phaseX, phaseY};
    for (int y = 0; y < dev.height(); ++y) {
        QRgb* row = reinterpret_cast<QRgb*>(img.scanLine(y));
        const size_t base = haveMask ? tap.row(y) : 0;
        for (int x = 0; x < dev.width(); ++x) {
            const double v = valueForCoverage(col[static_cast<size_t>(x)]);
            if (mode_ == screen::MatchMode::FlatGray) {
                const int c = static_cast<int>(
                    std::lround(clampd(v, 0.0, 255.0)));
                row[x] = qRgb(c, c, c);
                continue;
            }
            if (!haveMask) {
                const int c = static_cast<int>(std::lround(
                    linearToSrgb(static_cast<float>(1.0 - v)) * 255.0f));
                row[x] = qRgb(c, c, c);
                continue;
            }
            row[x] = v > static_cast<double>(tap.at(base, x)) ? black : white;
        }
    }
    p.drawImage(QPointF(dev.x() / dpr, dev.y() / dpr), img);
}

void CalSheetWidget::drawProof(QPainter& p) const {
    if (!(lo_.proofNh > 0.0)) return;
    const QRect sd = sheetDevRect();
    if (sd.isEmpty()) return;
    p.save();
    p.setClipRect(sheetRect());
    const double dpr = devicePixelRatioF();

    const QRect ramp =
        normDevRect(lo_.proofNx, lo_.proofNy, lo_.proofNw, lo_.rampNh);
    paintRamp(p, ramp);

    // 21 ABUTTING cells, and the shared edge is derived from ONE
    // expression per boundary exactly as the renderer does it, so the comb
    // has no seams and no double-covered columns.
    if (lo_.combCells > 0 && lo_.combNh > 0.0) {
        const double n = static_cast<double>(lo_.combCells);
        for (int k = 0; k < lo_.combCells; ++k) {
            const double x0 = lo_.proofNx + lo_.proofNw * (k / n);
            const double x1 = lo_.proofNx + lo_.proofNw * ((k + 1) / n);
            const QRect cell = normDevRect(x0, lo_.proofNy + lo_.rampNh,
                                           x1 - x0, lo_.combNh);
            const double c =
                lo_.combCells > 1 ? static_cast<double>(k) /
                                        static_cast<double>(lo_.combCells - 1)
                                  : 0.0;
            paintPatch(p, devToLogical(cell), valueForCoverage(c));
        }
    }

    // The caption stack: tick rule, tick number, caption sentence, walking
    // downward from proofCaptionNy (cal_sheet.h:203-208).
    if (!ramp.isEmpty() && lo_.proofCaptionCapMm > 0.0) {
        const QColor ink = furnitureInk();
        const double H = static_cast<double>(sd.height());
        const int64_t capY = sd.y() + std::llround(lo_.proofCaptionNy * H);
        const int64_t ruleH =
            std::max<int64_t>(1, std::llround(kCaptionRuleMm * pxPerMmY()));
        const int64_t lead =
            std::max<int64_t>(1, std::llround(kCaptionLeadMm * pxPerMmY()));
        const int64_t thick =
            std::max<int64_t>(1, std::llround(lo_.tickThickMm * pxPerMmX()));
        const double tickCapMm = lo_.proofCaptionCapMm * 0.8;
        const int tickScale = std::max(
            1, static_cast<int>(std::lround(tickCapMm * pxPerMmY() / 7.0)));
        const int64_t numY = capY + ruleH + lead;
        for (int i = 0; i <= 4; ++i) {
            const double f = static_cast<double>(i) / 4.0;
            const double span = static_cast<double>(ramp.width() - 1);
            const int64_t x = ramp.x() + std::llround(f * span);
            fillDev(p, dpr, x - thick / 2, capY, thick, ruleH, ink);
            const std::string num = std::to_string(i * 25);
            const int64_t tw = markTextWidthPx(num, tickScale);
            int64_t tx = x - tw / 2;
            if (i == 0) tx = x;
            if (i == 4) tx = x - tw;
            drawMarkText(p, num, tx, numY, tickCapMm, ink);
        }
        drawMarkText(p, lo_.proofCaption,
                     sd.x() + std::llround(kTextInsetMm * pxPerMmX()),
                     numY + 7LL * tickScale + lead, lo_.proofCaptionCapMm, ink);
    }
    p.restore();
}

void CalSheetWidget::drawStatusBar(QPainter& p) const {
    const QRectF bar(0.0, static_cast<double>(height() - kBarHeightPx),
                     static_cast<double>(width()),
                     static_cast<double>(kBarHeightPx));
    // On the matched-white field, not on the mat: the bar is the only
    // chrome allowed near the comparison zone, so it is at least made of
    // the same field the sheet is.
    paintPatch(p, bar, paperValue());
    QFont f = font();
    f.setPixelSize(12);
    p.setFont(f);

    QString left;
    if (validPatch(active_)) {
        const Cell& c = cells_[static_cast<size_t>(active_)];
        left = QString::fromStdString(
            lo_.patches[static_cast<size_t>(active_)].label);
        left += QStringLiteral("   %1 / %2")
                    .arg(completedCount())
                    .arg(static_cast<int>(cells_.size()));
        if (twoSettle_ && c.settles < 2)
            left += QStringLiteral("   settle %1 of 2").arg(c.settles + 1);
        if (c.skipped) left += QStringLiteral("   skipped");
    }
    const double sp = spreadLstar(active_);
    if (std::isfinite(sp))
        left += QStringLiteral("   spread %1 dL*").arg(sp, 0, 'f', 1);
    if (reveal_ && validPatch(active_) &&
        cells_[static_cast<size_t>(active_)].has) {
        const double v = cells_[static_cast<size_t>(active_)].value;
        left += mode_ == screen::MatchMode::AreaMix
                    ? QStringLiteral("   area %1").arg(v, 0, 'f', 4)
                    : QStringLiteral("   code %1").arg(v, 0, 'f', 1);
        left += QStringLiteral("  L* %1").arg(lstarOf(v), 0, 'f', 1);
    }

    // Low contrast on purpose: a bright number beside a patch being nulled
    // is both a local adaptation change and an anchor for the judgment.
    const QColor quiet(0x8a, 0x8a, 0x8a);
    const bool hot = std::isfinite(sp) && sp > kSpreadAmberLstar;
    p.setPen(hot ? statusColor(StatusLight::Amber) : quiet);
    p.drawText(bar.adjusted(8, 0, -8, 0),
               static_cast<int>(Qt::AlignVCenter | Qt::AlignLeft), left);
    p.setPen(quiet);
    p.drawText(bar.adjusted(8, 0, -8, 0),
               static_cast<int>(Qt::AlignVCenter | Qt::AlignRight),
               QStringLiteral("serial %1")
                   .arg(QString::fromStdString(lo_.serial)));
}

void CalSheetWidget::drawWarning(QPainter& p) const {
    const QRectF strip(0.0, 0.0, static_cast<double>(width()),
                       static_cast<double>(kWarnHeightPx));
    // Chrome, and deliberately OUTSIDE the comparison zone (matchZone()
    // gives up the space): a lying measurement is worse than a banner, but
    // a banner inside the surround would be a second error.
    p.fillRect(strip, QColor(0x20, 0x20, 0x20));
    QFont f = font();
    f.setPixelSize(12);
    p.setFont(f);
    p.setPen(statusColor(StatusLight::Amber));
    p.drawText(strip.adjusted(8, 0, -8, 0),
               static_cast<int>(Qt::AlignVCenter | Qt::AlignLeft),
               tr("Fractional display scale %1x — the dither is not exact. "
                  "Switch to Solid grey.")
                   .arg(devicePixelRatioF(), 0, 'f', 2));
}

void CalSheetWidget::paintEvent(QPaintEvent*) {
    checkExactness();
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, false);
    // If this were ever on, a patch whose rect landed off the device grid
    // would be resampled and the dither would average to a flat grey.
    p.setRenderHint(QPainter::SmoothPixmapTransform, false);

    if (!hasSheet_) {
        p.fillRect(rect(), matColor());
        p.setPen(QColor(0x3c, 0x3c, 0x3c));
        p.drawText(rect(), Qt::AlignCenter,
                   tr("Print a calibration sheet to begin matching."));
        return;
    }

    if (overlay_) {
        // The sheet is laid ON the glass: there is no mat, the whole
        // surface is the matched paper field, and only the cell in play is
        // drawn — juxtaposed fields null to about 1 pct Weber, separated
        // ones to 5-10 pct, and that factor is the reason this mode exists.
        paintPatch(p, QRectF(rect()), paperValue());
        const QRectF r = overlayPatchRect();
        if (validPatch(active_)) {
            const Cell& c = cells_[static_cast<size_t>(active_)];
            if (c.skipped)
                drawHatch(p, r, true);
            else if (c.has)
                paintPatch(p, r, c.value);
            else
                drawHatch(p, r, false);
        }
    } else {
        p.fillRect(rect(), matColor());
        paintPatch(p, sheetRect(), paperValue());
        for (size_t i = 0; i < cells_.size(); ++i) {
            const int idx = static_cast<int>(i);
            // Focus mode leaves every other cell as bare paper. Nothing
            // else in the surround, because any second field in view is a
            // simultaneous-contrast term on the one being judged.
            if (focus_ && idx != active_) continue;
            const Cell& c = cells_[i];
            const QRectF r = patchRect(idx);
            if (c.skipped)
                drawHatch(p, r, true);
            else if (c.has)
                paintPatch(p, r, c.value);
            else
                drawHatch(p, r, false);
        }
        if (proof_) drawProof(p);
        if (chrome_) drawFurniture(p);
    }

    if (chrome_) drawStatusBar(p);
    if (!exactnessOk()) drawWarning(p);
}

// -------------------------------------------------------- presentation

void CalSheetWidget::setFocusMode(bool on) {
    if (focus_ == on) return;
    focus_ = on;
    update();
}

void CalSheetWidget::setOverlayMode(bool on) {
    if (overlay_ == on) return;
    overlay_ = on;
    update();
}

void CalSheetWidget::setRevealValue(bool on) {
    if (reveal_ == on) return;
    reveal_ = on;
    update();
}

void CalSheetWidget::setChromeVisible(bool on) {
    if (chrome_ == on) return;
    chrome_ = on;
    // The bar's 24 px come out of the match zone, so the sheet is re-fitted
    // and every cached field is the wrong size now.
    cache_.clear();
    updateGeometry();
    update();
}

void CalSheetWidget::setProofVisible(bool on) {
    if (proof_ == on) return;
    proof_ = on;
    update();
}

// --------------------------------------------------------------- input

void CalSheetWidget::jumpToLabel(const QString& code) {
    for (size_t i = 0; i < lo_.patches.size(); ++i) {
        if (QString::fromStdString(lo_.patches[i].label)
                .compare(code, Qt::CaseInsensitive) == 0) {
            setActive(static_cast<int>(i));
            typeAhead_.clear();
            return;
        }
    }
}

void CalSheetWidget::keyPressEvent(QKeyEvent* e) {
    const bool shift = (e->modifiers() & Qt::ShiftModifier) != 0;
    const double step = shift ? kCoarseLstar : kFineLstar;
    switch (e->key()) {
    // Right/Up are LIGHTER in both modes. The two modes run in opposite
    // numeric directions (more area is darker, a higher code is lighter),
    // which is precisely why the step is expressed in L* and the sign lives
    // in exactly one place.
    case Qt::Key_Right:
    case Qt::Key_Up:
        nudgeLstar(step);
        return;
    case Qt::Key_Left:
    case Qt::Key_Down:
        nudgeLstar(-step);
        return;
    case Qt::Key_Return:
    case Qt::Key_Enter:
        recordSettle();
        return;
    case Qt::Key_Backtab:
        stepActive(-1);
        return;
    case Qt::Key_Tab:
        stepActive(1);
        return;
    case Qt::Key_F:
        setFocusMode(!focus_);
        return;
    case Qt::Key_O:
        setOverlayMode(!overlay_);
        return;
    case Qt::Key_H:
        setChromeVisible(!chrome_);
        return;
    case Qt::Key_R:
        // Hold, never toggle: a number left on screen is an anchor for
        // every subsequent judgment on the sheet.
        if (!e->isAutoRepeat()) setRevealValue(true);
        return;
    case Qt::Key_S:
        if (validPatch(active_))
            setSkipped(active_, !cells_[static_cast<size_t>(active_)].skipped);
        return;
    case Qt::Key_F11: {
        // Handled here only when nobody upstream wants it: the wizard owns
        // its own chrome and may need to hide more than this widget.
        const bool listening = isSignalConnected(
            QMetaMethod::fromSignal(&CalSheetWidget::fullScreenRequested));
        emit fullScreenRequested();
        if (!listening) {
            if (QWidget* w = window()) {
                if (w->isFullScreen())
                    w->showNormal();
                else
                    w->showFullScreen();
            }
        }
        return;
    }
    case Qt::Key_Escape:
        setRevealValue(false);
        if (QWidget* w = window())
            if (w->isFullScreen()) w->showNormal();
        emit escapePressed();
        return;
    default:
        break;
    }

    // Type-ahead: "12" jumps to rung 12. DIGITS ONLY, because the strip's
    // labels are "1".."N" for the ladder and "R1".."Rk" for the repeat
    // strip, and R is already hold-to-reveal — a binding worth more than a
    // shortcut to four swatches, since a number left on screen anchors
    // every judgement after it. The repeat strip is reached by Tab (it is
    // in the match order like everything else) or by clicking it.
    const QString t = e->text();
    if (t.size() == 1 && t.at(0).isDigit()) {
        if (!typeClock_.isValid() || typeClock_.elapsed() > 1500)
            typeAhead_.clear();
        typeClock_.restart();
        typeAhead_ += t;
        // Longer than any label the ladder can carry: keep the newest digit
        // rather than a prefix that can never match again.
        if (typeAhead_.size() > 3) typeAhead_ = t;
        jumpToLabel(typeAhead_);
        return;
    }
    QWidget::keyPressEvent(e);
}

void CalSheetWidget::keyReleaseEvent(QKeyEvent* e) {
    if (e->key() == Qt::Key_R && !e->isAutoRepeat()) {
        setRevealValue(false);
        return;
    }
    QWidget::keyReleaseEvent(e);
}

void CalSheetWidget::focusOutEvent(QFocusEvent* e) {
    // A held R plus a click elsewhere would otherwise leave the value on
    // screen for the rest of the sheet.
    setRevealValue(false);
    dragging_ = false;
    QWidget::focusOutEvent(e);
}

bool CalSheetWidget::focusNextPrevChild(bool next) {
    // Tab reaches here before keyPressEvent (QWidget::event routes it), so
    // this is where patch stepping has to be taken or Tab would walk out of
    // the match surface altogether.
    stepActive(next ? 1 : -1);
    return true;
}

void CalSheetWidget::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) {
        QWidget::mousePressEvent(e);
        return;
    }
    const int i = patchAtWidget(e->position());
    if (i >= 0 && i != active_) {
        setActive(i);
        return;
    }
    if (i >= 0 && i == active_ && !cells_[static_cast<size_t>(i)].skipped) {
        // Absolute, not incremental: the value is re-derived from the L*
        // the drag started at, so a long drag cannot accumulate rounding
        // drift and releasing at the start point restores the start value.
        dragging_ = true;
        dragStartY_ = e->position().y();
        const Cell& c = cells_[static_cast<size_t>(i)];
        dragStartLstar_ = lstarOf(c.has ? c.value : idealValue(i));
    }
}

void CalSheetWidget::mouseMoveEvent(QMouseEvent* e) {
    if (!dragging_ || !(e->buttons() & Qt::LeftButton)) {
        dragging_ = false;
        QWidget::mouseMoveEvent(e);
        return;
    }
    // Up is lighter, and the rate is per DEVICE pixel so the same physical
    // hand movement is the same tonal movement on a 1x and a 2x panel.
    const double dyDev =
        (dragStartY_ - e->position().y()) * devicePixelRatioF();
    setValueEdited(active_,
                   valueForLstar(dragStartLstar_ +
                                 kDragLstarPerDevicePx * dyDev),
                   true);
}

void CalSheetWidget::wheelEvent(QWheelEvent* e) {
    // Only over the cell in play: a wheel notch that changed a cell the
    // pointer merely passed over would be an unnoticed edit to a settled
    // measurement.
    if (patchAtWidget(e->position()) != active_ || !validPatch(active_)) {
        e->ignore();
        return;
    }
    const double notches = e->angleDelta().y() / 120.0;
    if (std::abs(notches) < 1e-9) {
        e->ignore();
        return;
    }
    // Carried, so a trackpad's stream of small deltas still moves in whole
    // fine steps rather than in fractions of one.
    wheelCarry_ += notches;
    const double whole = std::trunc(wheelCarry_);
    if (std::abs(whole) >= 1.0) {
        wheelCarry_ -= whole;
        nudgeLstar(whole * kFineLstar);
    }
    e->accept();
}

} // namespace grain
