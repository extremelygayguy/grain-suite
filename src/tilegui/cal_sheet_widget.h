// The on-screen twin of the printed sheet.
//
// It paints exactly the tile::CalSheetLayout it is given, at the sheet's
// own aspect ratio, calling tile::patchRectPx() / tile::normRectPx() for
// every rectangle — the same functions the BitPlane renderer calls. Same
// patch count, same strip rows, same abutting swatches, same label bands,
// same repeat strip, same metadata block, same rounding: the paper can be
// held against the monitor and compared swatch for swatch with no
// ambiguity. Nothing here re-derives a coordinate the sheet already
// carries, and no millimetre constant is duplicated except the 2.0 mm
// furniture inset the layout header states as a rule (cal_sheet.h:186-194).
//
// THE STRIP, AND WHY FOCUS MODE MATTERS MORE NOW. The measurement swatches
// are a CONTIGUOUS ASCENDING LADDER (cal_sheet.h:13-50): they abut edge to
// edge so a printed swatch can be nulled against its neighbour across a
// shared edge, and so banding and tone reversals read along the ladder.
// The price is that a monotone ladder invites interpolation — the observer
// knows rung 9 falls between 8 and 10 — and the paper can no longer block
// that, because blocking it is exactly what the scattered grid used to do
// with its scramble. The block moved HERE. Focus mode (on by default)
// shows one swatch at a time in its true relative position and, in that
// mode, suppresses every neighbour's boundary tick, step number and
// printed coverage: the ladder is not readable off the screen while a
// swatch is being nulled, and the one number that would name the answer —
// the "NN PCT" the paper prints under the swatch — is not on screen either.
// Turn focus off (F) and the widget goes back to being a faithful twin of
// the paper, every mark included, which is what the review pass wants.
//
// The sheet is drawn on the user's own MATCHED PAPER WHITE inside a
// neutral L*50 mat. This deliberately overrides applyStudioTheme's #252525
// window colour, and the reason is a viewing-condition one: simultaneous
// contrast is the largest single error source in visual patch matching,
// the printed patch's surround is paper, so the on-screen patch's surround
// must be the screen's rendition of paper. The paper-white cell is
// therefore matched FIRST and thereafter fills the background — until it
// has been settled once the field falls back to the light limit, because a
// field painted at the value the user is currently adjusting would make
// the patch they are adjusting invisible.
//
// AREA-MIX PAINTING (the default). paintPatch() lays a blue-noise dither
// of display black and display white at area fraction a, at DEVICE pixel
// resolution, into a QImage with setDevicePixelRatio() so the compositor
// blits it 1:1. The spatial average is exact in luminance whatever the
// panel does, which is the whole reason the measurement needs no
// instrument — see linearize.h. It reuses screen::blueNoiseMask(seed) with
// the screener's own thresholding rule (ink where a > mask), a full
// threshold permutation per 128x128 tile, so the area is exact per tile
// and the field is spatially uniform rather than clumped.
//
// FRACTIONAL-SCALE GUARD. setDevicePixelRatio handles integer DPR only.
// Under macOS scaled modes or Windows 125%/150% the backing store is
// rendered at a fractional scale and downsampled by the compositor, which
// filters the dither into a flat grey whose value depends on the panel
// transfer — the exactness claim evaporates with no visible symptom. The
// widget detects a non-integer effective scale, paints a visible warning
// in the mat (never inside the comparison zone) and emits
// exactnessCompromised(), so the wizard can fall back to FlatGray with a
// warning rather than lying.
//
// The two-settle bracket lives here as well as in the wizard: the widget
// owns the randomized start, the flip and the per-patch record, and emits
// a finished screen::PatchMeasurement. The wizard may still sequence the
// flow itself through settleRequested()/flipActiveBracket() — the record
// is written the same way either way, so the two cannot disagree. Set
// setAutoSettleFlow(true) to let the widget do the sequencing instead.
#pragma once
#include <QColor>
#include <QElapsedTimer>
#include <QImage>
#include <QRect>
#include <QString>
#include <QWidget>
#include <cstdint>
#include <memory>
#include <random>
#include <string>
#include <vector>

#include "screen/linearize.h"
#include "screen/screen.h"
#include "tile/cal_sheet.h"

namespace grain {

class CalSheetWidget : public QWidget {
    Q_OBJECT
public:
    explicit CalSheetWidget(QWidget* parent = nullptr);

    // ------------------------------------------------------------- sheet
    void setSheet(const tile::CalSheetLayout& lo); // resets all values
    const tile::CalSheetLayout& sheet() const { return lo_; }
    bool hasSheet() const { return hasSheet_; }
    // A mode change invalidates every match in the round: an area fraction
    // and an 8-bit code are different measurements of different things and
    // CalRound carries exactly one `mode`. So this resets values and
    // settles (skips survive — a cell the printer failed to render is
    // unmatchable in either mode).
    void setMatchMode(screen::MatchMode m);
    screen::MatchMode matchMode() const { return mode_; }
    // FlatGray needs it for the reference itself; AreaMix uses only its
    // `flare` term, and only to keep the nudge steps uniform in L* near
    // black. The measurement never consults it.
    void setDisplay(const screen::DisplayModel& d);
    const screen::DisplayModel& display() const { return display_; }

    // ------------------------------------------------------------ values
    // Value units follow the match mode: AreaMix 0..1 area, FlatGray
    // 0..255 code. NaN = not yet matched.
    double value(int patch) const;
    void setValue(int patch, double v);
    bool touched(int patch) const;
    bool skipped(int patch) const;
    void setSkipped(int patch, bool s);
    int untouchedCount() const;
    // The extremes of the reference in the current mode's units: AreaMix
    // 0 (display white) .. 1 (display black), FlatGray 255 .. 0. Spelled
    // as "light"/"dark" rather than min/max because the two modes run in
    // opposite numeric directions and every sign error in this file would
    // otherwise be invisible.
    double lightLimit() const;
    double darkLimit() const;

    // ------------------------------------------------------- the bracket
    int active() const { return active_; }
    void setActive(int patch);
    // Reset the active patch to a RANDOMIZED start offset of +/-(6..14)
    // dL* on a side that alternates patch to patch. Never seeded to the
    // ideal value: a pre-seeded control manufactures apparent convergence,
    // because a one-step nudge satisfies any "touched" requirement. The
    // offset is taken about what a PERFECTLY LINEAR printer would have
    // produced, which is emphatically not the answer being measured — the
    // printer's error is the quantity of interest and is up to 0.1 in
    // coverage, tens of times the fine step.
    void randomizeActiveStart();
    // Flip the active patch 8 dL* to the opposite side of its first
    // settle, for the descending half of the bracket.
    void flipActiveBracket();
    // Off = the wizard's quick mode: one settle per patch, precision taken
    // from CalRound::defaultSigma instead of |asc - desc| / 2.
    void setTwoSettle(bool on);
    bool twoSettle() const { return twoSettle_; }
    int settlesRequired() const { return twoSettle_ ? 2 : 1; }
    // On: Enter alone walks the whole bracket (settle -> flip -> settle ->
    // advance). Off (the default): the widget records the settle and emits
    // settleRequested(), and the wizard decides what happens next.
    void setAutoSettleFlow(bool on);
    bool autoSettleFlow() const { return autoFlow_; }

    int settleCount(int patch) const;
    // |L*(asc) - L*(desc)|, the figure the status bar shows. NaN until
    // both settles exist.
    double spreadLstar(int patch) const;
    screen::PatchMeasurement measurement(int patch) const;
    std::vector<screen::PatchMeasurement> measurements() const;
    void resetPatch(int patch);   // re-match one cell from scratch
    int completedCount() const;   // settled (or skipped) cells

    // ---------------------------------------------------- presentation
    // On (the default): every swatch but the active one is left as bare
    // paper AND its label band is left blank, so the ascending ladder
    // cannot be read off the screen and interpolated along. Off: the full
    // printed sheet, marks and all (F).
    void setFocusMode(bool);
    bool focusMode() const { return focus_; }
    void setOverlayMode(bool);   // anchor the active patch at a fixed
                                 // point with a clear matched-white field
                                 // beside it, so the sheet can be laid ON
                                 // the panel: juxtaposed fields null to
                                 // ~1% Weber, separated ones to 5-10% (O)
    bool overlayMode() const { return overlay_; }
    void setRevealValue(bool);   // hold R; hidden otherwise, because a
                                 // visible number is an anchor
    void setChromeVisible(bool); // H
    void setProofVisible(bool);  // draw the IDEAL ramp + step comb

    // False when the effective scale is fractional, i.e. when the dither
    // cannot be blitted 1:1 and the AreaMix exactness claim is void.
    bool exactnessOk() const;
    // The sentence exactnessCompromised() carries, or "" when fine.
    QString exactnessProblem() const;

signals:
    void activeChanged(int patch);
    // direction: +1 arrived from darker, -1 from lighter, 0 unknown.
    void valueChanged(int patch, double v, int direction);
    void settleRequested(int patch);        // Enter
    void exactnessCompromised(const QString& why);
    // A cell finished its bracket. This is the measurement the round wants
    // — index, gray byte, exact pre-LUT coverage, both settles.
    void patchMeasured(const screen::PatchMeasurement& m);
    void progressChanged(int done, int total);
    void spreadChanged(int patch, double spreadLstar);
    void skipToggled(int patch, bool skipped);
    void fullScreenRequested();             // F11, when anyone is listening
    void escapePressed();                   // back to the wizard chrome

protected:
    void paintEvent(QPaintEvent*) override;
    void keyPressEvent(QKeyEvent*) override;
    // Hold-to-reveal needs the release, and a lost focus must not leave
    // the value showing.
    void keyReleaseEvent(QKeyEvent*) override;
    void focusOutEvent(QFocusEvent*) override;
    // Tab reaches focusNextPrevChild() BEFORE keyPressEvent (QWidget's
    // own event() routes it there), so patch stepping has to be taken
    // here or Tab would leave the match surface entirely.
    bool focusNextPrevChild(bool next) override;
    void mousePressEvent(QMouseEvent*) override;
    void mouseMoveEvent(QMouseEvent*) override;
    // WheelGuard (style_kit.cpp:29-51) filters QComboBox, QAbstractSpinBox
    // and QSlider app-wide. A plain QWidget is not filtered, so the wheel
    // works here — one notch = one fine step.
    void wheelEvent(QWheelEvent*) override;
    QSize sizeHint() const override;

private:
    // One cell's match state. `settled`/`dir` are the bracket record the
    // PatchMeasurement is assembled from; `startSide` is which side the
    // CURRENT settle was started on (+1 lighter, -1 darker), which is what
    // makes the reported approach direction and the flip unambiguous.
    struct Cell {
        double value = 0.0;
        bool has = false;              // value is meaningful
        bool touched = false;
        bool skipped = false;
        int settles = 0;               // 0, 1 or 2
        double settled[2] = {0.0, 0.0};
        int dir[2] = {0, 0};           // +1 arrived from darker
        int startSide = 0;
    };

    // Geometry. Everything is resolved in DEVICE pixels first and divided
    // by the ratio only at the moment of painting, because the dither is
    // only exact if its rectangle lands on whole device pixels.
    QRectF sheetRect() const;
    QRect sheetDevRect() const;
    QRectF patchRect(int i) const;   // via tile::patchRectPx
    QRect patchDevRect(int i) const;
    QRect normDevRect(double nx, double ny, double nw, double nh) const;
    QRectF devToLogical(const QRect& dev) const;
    QRectF matchZone() const;        // widget minus the status bar
    QRectF overlayPatchRect() const; // the fixed anchor, true physical size
    double pxPerMmX() const;
    double pxPerMmY() const;
    int patchAtWidget(const QPointF& pos) const;

    // Tone. The reference's relative luminance, normalized so display
    // white is 1 — exact by construction in AreaMix, through DisplayModel
    // in FlatGray — and its inverse.
    double luminanceOf(double v) const;
    double valueForLuminance(double y) const;
    double lstarOf(double v) const;
    double valueForLstar(double l) const;
    // The value whose reference reproduces a PERFECT printer's coverage c.
    // Both modes name the same luminance for the same coverage, which is
    // what lets a round be re-matched in the other mode and still mean the
    // same thing.
    double valueForCoverage(double c) const;
    double idealValue(int patch) const;  // a perfectly linear printer's
    double paperValue() const;           // what the sheet field is painted at
    // The one funnel every value change goes through. `markTouched` is
    // false for the machine's own moves (the randomized start, the bracket
    // flip) so that "touched" keeps meaning "the observer worked this cell".
    void setValueEdited(int patch, double v, bool markTouched);

    // Steps are uniform in CIE L*, not in code or area: one 8-bit code
    // step is 0.355 dL* at code 200 and 0.525 dL* at code 51, so a
    // code-uniform step is a varying perceptual step already at or above
    // the JND for an edge match. Fine 0.35 dL*, coarse (Shift) 2.0 dL*,
    // drag 0.12 dL* per device pixel of vertical travel.
    void nudgeLstar(double deltaLstar);
    void paintPatch(QPainter&, const QRectF&, double value) const;
    void paintRamp(QPainter&, const QRect& dev) const;
    void drawFurniture(QPainter&) const;
    void drawProof(QPainter&) const;
    void drawStatusBar(QPainter&) const;
    void drawWarning(QPainter&) const;
    void drawMetaBlock(QPainter&) const;
    void drawMarkText(QPainter&, const std::string& s, int64_t devX,
                      int64_t devY, double capMm, const QColor& ink) const;
    // Centred in a DEVICE-pixel box, the way renderCalSheet's textCentred
    // is: the layout stores the label BOX, never a text origin, so each
    // renderer centres at its own resolution without knowing the other's
    // glyph metrics (cal_sheet.h:99-102).
    void drawMarkTextCentred(QPainter&, const std::string& s, int64_t boxDevX,
                             int64_t boxDevW, int64_t devY, double capMm,
                             const QColor& ink) const;
    void drawHatch(QPainter&, const QRectF&, bool cross) const;
    // ONE vertical stroke at the swatch's left edge, plus a closing stroke
    // at its right edge when the swatch ends its row — the boundary tick
    // the printer draws, not a keyline and not a corner crop.
    void drawTick(QPainter&, const tile::CalPatch&, const QColor& ink) const;

    // The dither, cached: the sheet field is a megapixel of it and does
    // not change between nudges, so rebuilding it per repaint would burn
    // milliseconds to produce the identical bytes.
    const QImage& fieldImage(const QRect& dev, double value) const;
    bool integerScale() const;
    void checkExactness();

    void recordSettle();
    void stepActive(int delta);       // Tab / Shift+Tab, in match order
    void advanceToNextIncomplete();   // autoSettleFlow's own advance
    int orderPos(int patch) const;
    void jumpToLabel(const QString& code);
    void emitProgress();
    bool validPatch(int i) const;

    tile::CalSheetLayout lo_;
    bool hasSheet_ = false;
    screen::MatchMode mode_ = screen::MatchMode::AreaMix;
    screen::DisplayModel display_;
    std::vector<Cell> cells_;
    std::vector<int> order_;          // matchOrder(): white, black, rest
    int active_ = -1;

    bool focus_ = true;               // one patch at a time, by default
    bool overlay_ = false;
    bool reveal_ = false;
    bool chrome_ = true;
    bool proof_ = false;
    bool twoSettle_ = true;
    bool autoFlow_ = false;

    std::shared_ptr<const std::vector<float>> mask_;
    std::mt19937 rng_;

    bool dragging_ = false;
    double dragStartLstar_ = 0.0;
    double dragStartY_ = 0.0;
    double wheelCarry_ = 0.0;
    QString typeAhead_;
    QElapsedTimer typeClock_;
    double warnedDpr_ = 0.0;          // exactness already reported for this

    // Small MRU of rendered dither tiles. Keyed on everything that can
    // change a pixel: size, the field's phase against the device grid
    // (so a patch and the field it sits in share one continuous pattern),
    // the value, the mode and the device ratio.
    struct Cached {
        int w = 0, h = 0, phaseX = 0, phaseY = 0;
        double value = 0.0, dpr = 0.0;
        screen::MatchMode mode = screen::MatchMode::AreaMix;
        QImage img;
    };
    mutable std::vector<Cached> cache_;
    mutable size_t cacheNext_ = 0;
};

} // namespace grain
