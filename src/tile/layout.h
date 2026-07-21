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
#pragma once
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
    // HL-L2xxx nominal 4.23mm; replace with the measured value from the
    // printer profile). ABSOLUTE: this alone sets the maximum printable
    // area, and the tiling geometry is built on it. User margins never
    // touch it — they inset the image inside it (see PosterSpec.margin*).
    double hardwareMargin = 4.23;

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
    double paperWmm = 0, paperHmm = 0;   // oriented
    // Top-left of the printed area on the page: hardware + user margin.
    double contentOriginXmm = 0;
    double contentOriginYmm = 0;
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

inline double mmToPx(double mm, int dpi) { return mm / 25.4 * dpi; }
inline double pxToMm(double px, int dpi) { return px * 25.4 / dpi; }

} // namespace grain::tile
