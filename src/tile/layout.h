// Tiled-poster layout solver.
//
// The poster plane — the assembled artwork at device resolution — is the
// master coordinate system. Every sheet is an axis-aligned crop of it, so
// grain and screening (both pure functions of plane coordinates) are
// continuous across sheet seams, and the overlap zone shared by two
// adjacent sheets is the *same* plane pixels printed twice: bit-identical
// by construction.
//
// All physical arithmetic happens in millimetres (double) and is snapped
// exactly once to whole device pixels (sheet printable size and overlap);
// everything downstream is integer pixel math, so tiles can never gain or
// lose a row. Snapped physical sizes are reported back in the layout.
//
// The DECLARED PAGE is snapped too (see PosterSpec::snapPage). Standard
// paper sizes are not whole numbers of device pixels — A4's 210 mm is
// 9921.26 px at 1200 dpi — so a page declared at its nominal size puts
// every edge derived from it on a fractional pixel, and the renderer
// downstream resamples all of them. Measured through the real CUPS filter
// chain at 1200 dpi (2026-07-25, docs/lre-plan.md): the pixelgrid target on
// an as-declared A4 came back with 4 distinct raster values and 13.94%
// blended pixels — a symmetric pair either side of mid-grey with equal
// counts, the signature of a constant sub-pixel phase. The same page with
// its size snapped to whole pixels came back with 2 values and 0.0000%
// blending, i.e. exactly the dots we screened. The snap costs a few tens of
// microns of page size and, at 1200 dpi, not one pixel of printable area.
#pragma once
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace grain::tile {

struct Rect64 {
    int64_t x = 0, y = 0, w = 0, h = 0;
    int64_t right() const { return x + w; }
    int64_t bottom() const { return y + h; }
};

// One physical sheet of paper as the printer sees it.
struct SheetSpec {
    // Portrait paper dimensions, mm. A4 by default.
    double paperW = 210.0;
    double paperH = 297.0;
    bool landscape = false;
    // Unprintable border the engine physically cannot reach (Brother
    // HL-L2xxx reports 4.32mm via IPP media-*-margin). ABSOLUTE: this
    // alone sets the maximum printable
    // area, and the tiling geometry is built on it. User margins never
    // touch it — they inset the image inside it (see PosterSpec.margin*).
    double hardwareMargin = 4.32;

    double orientedW() const { return landscape ? paperH : paperW; }
    double orientedH() const { return landscape ? paperW : paperH; }
    // Maximum printable area = paper minus the hardware border, per sheet.
    double printableW() const { return orientedW() - 2.0 * hardwareMargin; }
    double printableH() const { return orientedH() - 2.0 * hardwareMargin; }
};

enum class SheetOrder { RowMajor, ColumnMajor, Serpentine };

// Symmetric: both sheets print the shared zone; one is cut inside it and
// glued over. Flap: identical geometry, but marks treat the zone as a glue
// flap (labels/registration live there).
enum class OverlapStyle { Symmetric, Flap };

enum class SizeMode {
    Grid,  // gridCols x gridRows given; poster size follows
    Size,  // target physical size given; grid derived to cover it
    Scale, // source px -> print px factor given; grid derived
};

struct PosterSpec {
    SheetSpec sheet;
    int dpi = 600;

    SizeMode mode = SizeMode::Grid;
    int gridCols = 2, gridRows = 3;    // Grid mode
    double targetW = 0, targetH = 0;   // Size mode, mm (artwork box)
    double scale = 1.0;                // Scale mode, print px per source px

    double overlap = 10.0;             // mm, every interior edge
    OverlapStyle overlapStyle = OverlapStyle::Symmetric;
    // Margin around the IMAGE, per edge of the assembled poster, mm. The
    // artwork is inset this far from the maximum printable area; the
    // tiling (sheet count, poster size) does not change when these move —
    // they only shrink/position the image within the fixed printable
    // region. Edges are the oriented page's (left is left in landscape).
    double marginLeft = 0.0;
    double marginRight = 0.0;
    double marginTop = 0.0;
    double marginBottom = 0.0;

    SheetOrder order = SheetOrder::RowMajor;
    bool trimMarks = true;
    bool regMarks = true;
    bool labels = true;

    // Snap the DECLARED paper size and the hardware margin DOWN to whole
    // device pixels at `dpi` before solving anything (see the header note).
    // Every rect the solver derives is then an exact pixel count measured
    // from a page edge that is itself an exact pixel count, so no stage
    // downstream — PDF placement, the CUPS raster, the printer — has a
    // fractional edge to resample.
    //
    // DOWN, not nearest: rounding the paper up would declare a page larger
    // than the sheet the printer is fed — and a custom size that no longer
    // matches A4 risks the queue substituting a size, which is the scaling
    // this exists to prevent. Rounding the hardware margin up would shrink
    // the printable area, where rounding it down keeps it (at 1200 dpi the
    // A4 printable area stays bit-identical at 9513 x 13623 px; at 600 dpi
    // it gives up one pixel on each axis to the paper snap). The margin
    // itself moves by less than one device pixel — 2 microns on this
    // engine's 4.32 mm, four orders below its own registration tolerance.
    //
    // Default ON: it strictly improves fidelity and costs a few microns of
    // page. `--no-snap` turns it off for A/B comparison against a print
    // made before this existed.
    bool snapPage = true;
};

struct SheetTile {
    int row = 0, col = 0;
    int pageIndex = 0;     // position in the output page sequence
    Rect64 plane;          // plane pixels this sheet prints (printable area)
    // Overlap widths in px per edge; 0 on poster borders. The right/bottom
    // zones of a sheet are covered by its neighbours on assembly (later
    // sheets go on top), so marks and labels live there; the left/top zones
    // sit on top and carry the trim cut.
    int ovLeft = 0, ovRight = 0, ovTop = 0, ovBottom = 0;
    std::string label;     // "R2C1"
};

struct PosterLayout {
    int rows = 0, cols = 0;
    int dpi = 600;
    int64_t planeW = 0, planeH = 0; // poster plane, px
    int sheetPxW = 0, sheetPxH = 0; // printable area per sheet, px
    int overlapPx = 0;
    Rect64 artRect;                 // artwork placement inside the plane
    // Echo of the sheet geometry plus values snapped to device pixels.
    // THE PAGE SIZE TO DECLARE: already snapped when snapPage was on, so
    // every consumer — the PDF MediaBox, the CUPS custom media size, the
    // GUI's page preview — inherits the snap without asking for it. Read
    // this, never PosterSpec::sheet, when telling anyone how big the page is.
    double paperWmm = 0, paperHmm = 0;   // oriented
    // Top-left of the printed area on the page: hardware + user margin.
    double contentOriginXmm = 0;
    double contentOriginYmm = 0;
    // The page in whole device pixels, and whether it was snapped to get
    // there. paperPxW/H are the declared page (not the printable area) and
    // are exact when pageSnapped; when it is off they are the nearest whole
    // pixel and carry no promise. Reported by pageReport() so a page that
    // silently shrank by a few tens of microns is never a surprise.
    bool pageSnapped = false;
    int64_t paperPxW = 0, paperPxH = 0;  // oriented, device px
    int64_t hwMarginPx = 0;              // per edge, device px
    double hwMarginMm = 0;               // the margin actually used
    double assembledWmm = 0, assembledHmm = 0; // full plane, physical
    double artWmm = 0, artHmm = 0;
    double overlapMm = 0;
    // Sheets in output page order (pageIndex ascending).
    std::vector<SheetTile> sheets;

    const SheetTile& at(int row, int col) const; // throws if out of range
};

// Solves the layout for a source image of srcW x srcH pixels. The artwork
// keeps the source aspect ratio: Grid and Size modes fit it inside the
// available box and center it; Scale mode sizes it exactly. Throws
// std::runtime_error with a descriptive message on impossible specs.
PosterLayout solveLayout(const PosterSpec& spec, int64_t srcW, int64_t srcH);

// Human-readable layout summary for --dry-run and the GUI status line.
std::string layoutReport(const PosterLayout& lo);

// The declared page in mm and whole device pixels, and what the snap cost.
// Kept out of layoutReport() because that string is also the GUI's one-line
// status; this is the extra sentence --dry-run prints underneath it.
std::string pageReport(const PosterLayout& lo);

inline double mmToPx(double mm, int dpi) { return mm / 25.4 * dpi; }
inline double pxToMm(double px, int dpi) { return px * 25.4 / dpi; }

// Whole device pixels that fit inside `mm` — floor, except that a value
// already sitting on a pixel boundary stays there. The tolerance is what
// makes the snap IDEMPOTENT: snapped sizes are handed back as millimetres
// via pxToMm(), and re-snapping one must not shave a pixel off it every
// time a layout is re-solved (buildCalSheet and calSheetPageLayout each
// solve the same page independently, and the GUI re-solves on every edit).
inline int64_t floorPx(double mm, int dpi) {
    const double px = mmToPx(mm, dpi);
    const double lo = std::floor(px);
    // Within a nanopixel of the next boundary counts as being on it.
    return static_cast<int64_t>(px - lo > 1.0 - 1e-9 ? lo + 1.0 : lo);
}

// `sh` with its paper dimensions and hardware margin snapped down to whole
// device pixels at `dpi` (see PosterSpec::snapPage). Portrait paperW/paperH
// are snapped independently, so the result is correct in either orientation
// and for Letter or a custom WxH just as much as for A4. Pure: solveLayout
// calls it, and the GUI can call it to show the user the real page size.
SheetSpec snapSheetToPixels(const SheetSpec& sh, int dpi);

} // namespace grain::tile
