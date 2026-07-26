// The calibration sheet, described ONCE.
//
// CalSheetLayout is a pure geometry description. renderCalSheet() turns it
// into a screened 1-bit BitPlane for the printer; the GUI's CalSheetWidget
// paints the SAME CalSheetLayout on screen. Both call normRectPx() for
// every rectangle, so the printed sheet and its on-screen twin cannot
// drift apart — not in patch count, not in reading order, not in relative
// position, not even in rounding.
//
// Landscape is FORCED. The sheet is one page: no trim marks, no
// registration marks, no sheet labels.
//
// WHY THE MEASUREMENT SWATCHES ARE A CONTIGUOUS, ASCENDING STRIP
//
// This layout replaced a scattered 5x4 grid of separated cells whose patch
// order was a seeded scramble. Two things the strip buys that the grid
// structurally could not:
//
//   * A JUXTAPOSED NULL. Swatches abut edge to edge with zero gutter, so
//     the observer compares a printed swatch against the swatch beside it
//     across a SHARED EDGE. A shared edge is the most sensitive comparison
//     the visual system can make; two isolated cells with paper between
//     them are two separate absolute judgements, which is several times
//     noisier. The sheet is also held up beside the screen, so each printed
//     swatch nulls against its on-screen twin at the same pitch.
//   * BANDING AND TONE REVERSALS BECOME VISIBLE. A monotone ladder makes a
//     non-monotone printer obvious: one step bigger than its neighbours, or
//     a pair that goes the wrong way, reads instantly along a continuous
//     ladder and is invisible when the two cells sit in different corners
//     of the page. This is exactly the argument the proof band's 21
//     abutting comb cells were already built on; it governs the measurement
//     swatches too.
//
// THE TRADE, HONESTLY. Monotone order does invite "just smooth it out" —
// the observer knows rung 9 must fall between rung 8 and rung 10 and can
// interpolate instead of matching. The scramble existed to block that, and
// the strip gives it up. Two things recover it:
//
//   * THE WIDGET'S FOCUS MODE, not the paper. The on-screen CalSheetWidget
//     shows ONE swatch at a time while nulling, so the observer cannot read
//     the whole ladder off the screen and interpolate along it. The bias
//     control moved from the geometry of the print to the state of the
//     display, which is where it belongs: it costs the paper nothing, and
//     the paper is the thing that has to stay contiguous.
//   * THE REPEAT STRIP. The hidden duplicates are the check on whether a
//     match was made or guessed, and they are the reason the repeatability
//     figure is not a tautology. They live in their OWN short strip
//     (a duplicate placed beside its twin in a monotone ladder is visually
//     redundant and wastes an adjacency) and are labelled R1, R2, ... only,
//     never with the rung they repeat.
//
// Both endpoints are duplicated by default, because their error propagates
// into every other patch through the normalization, and the two paper-white
// swatches additionally read sheet illumination uniformity free.
//
// LABELS LIVE OUTSIDE THE SWATCH. The reference chart this layout is
// modelled on prints the value INSIDE each patch at maximum contrast. That
// is wrong twice over: it puts ink inside the measurement area, and it
// lands a near-black numeral on a mid-grey field, which drags the local
// adaptation the null is made against. Here every label sits in a band
// BENEATH its strip row, tied to its swatch by a thin boundary tick set
// clear of the field — which is also what makes the c == 0 swatch, entirely
// unprinted, locatable without putting a contrast edge against any field.
//
// The nominal coverage IS printed under the step number when
// showPatchValues is on (the default: the user asked for the information to
// be on the sheet). It is a real bias — a sheet that says "50" invites
// matching what 50 pct ought to look like — accepted deliberately, because
// a sheet nobody can read back a week later is worse.
#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "screen/screen.h"
#include "tile/layout.h"

namespace grain::tile {

struct CalPatch {
    int index = 0;               // 0-based, stable, PRINT order
    // Position in the strip. Main-strip rows are 0..stripRows-1 in
    // ASCENDING coverage order; the repeat strip, when there is one, is row
    // stripRows. stripCol counts from the left within the row.
    int stripRow = 0, stripCol = 0;
    bool isRepeat = false;       // lives in the repeat strip
    bool rowEnd = false;         // last swatch of its row (closing tick)
    std::string label;           // "1".."N", or "R1".."Rk" for a repeat
    std::string valueText;       // "50 PCT", or "" — never set on a repeat
    int ladderPos = 0;           // rung in the ascending coverage ladder
    double nominalCoverage = 0;  // what was asked for, display only
    uint8_t grayByte = 255;      // what is pushed at PlaneScreener
    double actualCoverage = 0;   // coverageForGray(grayByte, grayGamma)
    bool required = false;       // the c==0 and c==1 swatches; never skippable
    int duplicateOf = -1;        // index of the swatch this repeats, or -1
    // Normalized to the printable area, 0..1, x right, y down.
    double nx = 0, ny = 0, nw = 0, nh = 0;   // swatch rect
    // The label band, directly beneath the swatch. labelNx/labelNw are the
    // swatch's own column: both renderers CENTRE the text in it, each at
    // its own resolution, so neither has to know the other's glyph metrics.
    double labelNx = 0, labelNw = 0;
    double labelNy = 0, labelCapMm = 0;      // step number
    double valueNy = 0, valueCapMm = 0;      // nominal coverage, may be unset
    // The boundary tick: a vertical stroke tickThickMm wide at the swatch's
    // LEFT edge, plus one at its right edge when rowEnd. It identifies which
    // swatch a label belongs to without touching the field.
    double tickNy = 0, tickNh = 0;
};

// One labelled field in the metadata block. A field with an empty value is
// a ruled blank for a human to write on; a field with a value is printed.
struct CalInfoField {
    std::string label;           // sanitized, e.g. "PRINTER"
    std::string value;           // sanitized; "" = write-in blank
    bool writeIn = false;        // came from CalSheetSpec::writeIn
    // The field's column, normalized to the printable area. The rule spans
    // nx..nx+nw; the label sits above it, the value ON it.
    double nx = 0, nw = 0;
    double labelNy = 0, labelCapMm = 0;
    double valueNy = 0, valueCapMm = 0;
    double ruleNy = 0;
};

struct CalSheetSpec {
    SheetSpec sheet;             // landscape forced on by buildCalSheet
    int dpi = 600;
    float grayGamma = 2.2f;
    // Primary rungs. Default kDefaultLadder (16 values, front-loaded into
    // the highlights where dot gain is steepest AND where the 8-bit plane
    // is coarsest, so the sampling matches where the information is).
    std::vector<double> coverages;
    // Ladder indices to repeat as hidden duplicates, in the repeat strip.
    // Default {0,5,10,15} = paper white, 0.15, 0.60, solid black.
    std::vector<int> duplicates;
    // The floor for a comfortable visual match. The strip wraps onto
    // another row rather than let a swatch go narrower than this, so the
    // row count is DERIVED: 16, 21 and 37 rungs all lay out sensibly on A4
    // and Letter landscape at 300, 600 and 1200 dpi without a second table.
    double minSwatchWmm = 12.0;
    // Print the nominal coverage under each step number. Default ON.
    bool showPatchValues = true;
    std::string serial;          // 6 chars [0-9A-F]; "" = derive from clock
    // Orders the REPEAT strip only (an ascending repeat strip would let the
    // observer read off which rungs it repeats). 0 = derive from serial.
    uint64_t permutationSeed = 0;
    int roundIndex = 0;          // 0-based; printed as ROUND N+1
    bool corrected = false;      // header reads CORRECTED vs UNCORRECTED
    std::string setupNote;       // queue/media/screen echo; sanitized
    bool showProof = true;       // ramp + step comb band
    // The metadata block, PRE-FILLED. graincore has no clock and no user
    // lookup, so the date, the time and the operator name are INPUTS: the
    // GUI and the CLI fill them, the engine only sets them. Nothing here is
    // hard-coded — the block renders whatever the caller passes, and lays
    // out gracefully from 0 to about 16 entries. Sensible content is
    // PRINTER, MEDIA, QUALITY, SOURCE, RESOLUTION, SCREEN, GRAY GAMMA,
    // CORRECTION, ROUND, SERIAL, DATE, TIME, OPERATOR.
    std::vector<std::pair<std::string, std::string>> info;  // label -> value
    // Labelled ruled blanks for what only a human can supply — MEASURED
    // DMAX, MEASURED DMIN, PAPER BATCH.
    std::vector<std::string> writeIn;
    int notesLines = 3;          // full-width ruled note lines
};

struct CalSheetLayout {
    int dpi = 600;
    float grayGamma = 2.2f;
    int64_t pxW = 0, pxH = 0;                 // printable area, device px
    double printableWmm = 0, printableHmm = 0;
    double paperWmm = 0, paperHmm = 0;        // oriented
    double contentOriginXmm = 0, contentOriginYmm = 0;

    std::vector<CalPatch> patches;            // in PRINT order

    // The strip, as solved. stripRows counts MAIN rows only; repeatCount is
    // the swatch count of the repeat strip (0 = none, and then there is no
    // row stripRows).
    int stripRows = 0;
    int repeatCount = 0;
    double swatchWmm = 0, swatchHmm = 0;      // narrowest main row
    double repeatSwatchHmm = 0;
    double labelBandMm = 0, repeatLabelBandMm = 0;
    double minSwatchWmm = 0;
    bool showPatchValues = true;

    // Fixed furniture, normalized to the printable area.
    //
    // Every *Ny is the TOP of a text box whose height is the matching
    // *CapMm, and every furniture line starts 2.0 mm in from the printable
    // area's left edge — one rule, so the widget reproduces the paper
    // without a second table of constants, and no glyph is shaved by the
    // imaging boundary. Text is set at
    // scale = max(1, lround(mmToPx(capMm, dpi) / 7)), the physical-sizing
    // idiom from marks.cpp:155-156.
    double titleNy = 0, titleCapMm = 0;
    double setupNy = 0, setupCapMm = 0;
    double proofNx = 0, proofNy = 0, proofNw = 0, proofNh = 0;
    double rampNh = 0;      // upper half of the proof band
    double combNh = 0;      // lower half; 21 ABUTTING cells, no gutter —
                            // an uneven step is far easier to see at a
                            // shared edge than between isolated patches
    int combCells = 21;
    // The caption band stacks three things downward from proofCaptionNy:
    // a short rule at each of 0/25/50/75/100 pct of the ramp, that tick's
    // number at 0.8x the caption cap, then the caption sentence itself at
    // proofCaptionCapMm. The sentence is far too long to share a line with
    // the ticks, and a tick number is only meaningful directly under the
    // ramp column it names.
    double proofCaptionNy = 0, proofCaptionCapMm = 0;
    double footerNy = 0, footerCapMm = 0;
    // Boundary-tick geometry. tickThickMm is the stroke width; tickArmMm
    // and tickOffsetMm are the arm length and the clear air under the
    // swatch that CalPatch::tickNy/tickNh were solved from, kept here so a
    // reader does not have to reverse them out of two normalized numbers.
    double tickArmMm = 0, tickThickMm = 0, tickOffsetMm = 0;

    // The metadata block. metaDividerNy is the rule that opens it; it is
    // 0 when the block is empty (no info, no write-ins, no note lines).
    // Fields are laid out in columns across metaNx..metaNx+metaNw, info
    // entries first and write-ins after, then notesLines full-width rules.
    std::vector<CalInfoField> infoFields;
    double metaNx = 0, metaNw = 0;
    double metaDividerNy = 0;
    double metaRuleThickMm = 0;
    std::string notesLabel;                 // "" when notesLines == 0
    double notesNy = 0, notesCapMm = 0;
    std::vector<double> noteRuleNy;         // TOP of each ruled note line

    std::string serial, titleText, setupText, proofCaption, footerText;
    uint64_t permutationSeed = 0;

    int whiteIndex() const;   // first patch with actualCoverage == 0
    int blackIndex() const;   // first patch with actualCoverage == 1
    // Wizard order: paper white first, solid black second (they bootstrap
    // the replica's surround AND anchor the normalization), then the
    // remainder SCRAMBLED from permutationSeed. The paper is a monotone
    // ladder now, but the order the observer is walked through it in need
    // not be, and a scrambled visit order is free.
    std::vector<int> matchOrder() const;
    int patchAt(double nx, double ny) const;  // hit test, -1 when none
};

// 16 rungs. Ascending; first exactly 0.0, last exactly 1.0.
// {0, .02, .04, .07, .10, .15, .20, .30, .40, .50, .60, .70, .80, .90,
//  .95, 1.00}
extern const double kDefaultLadder[16];

// Pure and deterministic for a fixed seed. Throws std::runtime_error
// naming a workable configuration when a swatch cannot meet the size floor
// (too narrow for spec.minSwatchWmm even at one swatch per row, too short
// once the label bands, the repeat strip and the metadata block have taken
// their millimetres, or a repeat strip wider than the page), and when two
// rungs collide on one gray byte. Guarantees the first coverage is exactly
// 0.0 and the last exactly 1.0.
CalSheetLayout buildCalSheet(const CalSheetSpec& spec);

// Solve the single LANDSCAPE page this sheet prints on.
PosterLayout calSheetPageLayout(const CalSheetSpec& spec);

// THE single rounding rule. Both edges are rounded then differenced, so
// adjacent rects abut exactly: never overlapping, never leaving a gap.
// The BitPlane renderer and the Qt widget both call this and nothing else.
struct PxRect { int64_t x = 0, y = 0, w = 0, h = 0; };
PxRect normRectPx(double nx, double ny, double nw, double nh,
                  int64_t W, int64_t H);
inline PxRect patchRectPx(const CalPatch& p, int64_t W, int64_t H) {
    return normRectPx(p.nx, p.ny, p.nw, p.nh, W, H);
}

// Screen the sheet with `sp` (whose lut is T_prev), then stamp the
// unscreened black marks — step labels, boundary ticks, title, setup line,
// proof caption, metadata block and footer — straight into the finished
// plane, the way the wedge does (tilerip/main.cpp:611-620) and
// drawSheetMarks does (sheet_raster.cpp:16-20), so text is solid regardless
// of the screen.
// Throws when sp.highlightCutoff > 0: the cutoff is a discontinuous floor
// applied AFTER the transfer (screen.cpp:354) and would crush exactly the
// highlights the transfer is raising; a measurement round runs at 0 and
// the cutoff is DERIVED from the fit afterwards. Also throws when `sp`
// screens at a different dpi or gray gamma than the sheet was laid out
// for — the patch gray bytes are chosen on that gamma's reachable grid, so
// a mismatch silently prints a different ladder than the layout records.
void renderCalSheet(const CalSheetLayout& lo, const PosterLayout& page,
                    const screen::ScreenParams& sp, screen::BitPlane& out,
                    int threads = 0);

// One-page PDF at the page layout's placement, 1 bit per component.
void writeCalSheetPdf(const PosterLayout& page, const screen::BitPlane& bits,
                      const std::string& path);

// Map a string onto the 5x7 mark font's set (0-9 A-Z / - . space):
// uppercase, '_' and anything unsupported -> '-', collapse runs.
// EVERY string reaching tile::drawText must pass through this. The font
// table (marks.cpp:17-59) has no '%', and drawText still advances the pen
// for an unknown glyph (marks.cpp:98-108) — which is why every band of the
// existing --target wedge prints "50 " instead of "50%". Use "PCT".
std::string sanitizeLabel(const std::string& s);

// 6 uppercase hex characters from a 64-bit value.
std::string calSerial(uint64_t v);

} // namespace grain::tile
