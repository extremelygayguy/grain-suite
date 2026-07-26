#include "tile/layout.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace grain::tile {

namespace {

int64_t snapPx(double mm, int dpi) {
    return static_cast<int64_t>(std::llround(mmToPx(mm, dpi)));
}

// Sheets needed along one axis so that (n-1)*stride + sheet >= span.
int sheetsToCover(int64_t span, int64_t sheet, int64_t stride) {
    if (span <= sheet) return 1;
    return static_cast<int>((span - sheet + stride - 1) / stride) + 1;
}

int pageIndexFor(SheetOrder order, int row, int col, int rows, int cols) {
    switch (order) {
    case SheetOrder::RowMajor:
        return row * cols + col;
    case SheetOrder::ColumnMajor:
        return col * rows + row;
    case SheetOrder::Serpentine: {
        int c = (row % 2 == 0) ? col : cols - 1 - col;
        return row * cols + c;
    }
    }
    return row * cols + col;
}

} // namespace

SheetSpec snapSheetToPixels(const SheetSpec& sh, int dpi) {
    SheetSpec out = sh;
    if (dpi <= 0) return out;   // solveLayout rejects it a moment later
    out.paperW = pxToMm(static_cast<double>(floorPx(sh.paperW, dpi)), dpi);
    out.paperH = pxToMm(static_cast<double>(floorPx(sh.paperH, dpi)), dpi);
    out.hardwareMargin =
        pxToMm(static_cast<double>(floorPx(sh.hardwareMargin, dpi)), dpi);
    return out;
}

const SheetTile& PosterLayout::at(int row, int col) const {
    for (const SheetTile& s : sheets)
        if (s.row == row && s.col == col) return s;
    throw std::runtime_error("no sheet at R" + std::to_string(row + 1) + "C" +
                             std::to_string(col + 1));
}

PosterLayout solveLayout(const PosterSpec& spec, int64_t srcW, int64_t srcH) {
    if (srcW <= 0 || srcH <= 0)
        throw std::runtime_error("source image has no pixels");
    if (spec.dpi < 72 || spec.dpi > 2400)
        throw std::runtime_error("dpi out of range (72..2400)");
    // Snap the declared page to whole device pixels FIRST, so every check
    // and every derived rect below sees the page the printer will actually
    // be given rather than a nominal size it cannot address (see
    // PosterSpec::snapPage). Everything after this line is unchanged.
    const SheetSpec sh =
        spec.snapPage ? snapSheetToPixels(spec.sheet, spec.dpi) : spec.sheet;
    if (sh.printableW() < 20.0 || sh.printableH() < 20.0)
        throw std::runtime_error("printable area under 20mm — check margins");
    if (spec.overlap < 0)
        throw std::runtime_error("overlap must be >= 0");
    if (spec.marginLeft < 0 || spec.marginRight < 0 || spec.marginTop < 0 ||
        spec.marginBottom < 0)
        throw std::runtime_error("margins must be >= 0");

    PosterLayout lo;
    lo.dpi = spec.dpi;
    lo.paperWmm = sh.orientedW();
    lo.paperHmm = sh.orientedH();
    // The printed content fills the whole printable area of every sheet;
    // it always begins at the hardware margin. User margins live inside
    // the poster plane (they inset the artwork, below), never here.
    lo.contentOriginXmm = sh.hardwareMargin;
    lo.contentOriginYmm = sh.hardwareMargin;
    lo.pageSnapped = spec.snapPage;
    lo.hwMarginMm = sh.hardwareMargin;
    lo.hwMarginPx = floorPx(sh.hardwareMargin, spec.dpi);
    lo.paperPxW = floorPx(sh.orientedW(), spec.dpi);
    lo.paperPxH = floorPx(sh.orientedH(), spec.dpi);

    // The single mm -> px snap: sheet printable size and overlap. The
    // sheet printable size depends only on paper and the hardware margin,
    // so the tiling never shifts when user margins change.
    //
    // When the page is snapped the printable area is a DIFFERENCE OF WHOLE
    // PIXEL COUNTS, not a re-rounded millimetre span. Both routes agree to
    // well under a pixel, but only the subtraction guarantees that
    // margin + printable + margin == the declared page exactly — and that
    // identity is the entire point of snapping: a page whose parts do not
    // sum to the whole leaves a sliver for the renderer to resample.
    const int64_t p = spec.snapPage ? lo.paperPxW - 2 * lo.hwMarginPx
                                    : snapPx(sh.printableW(), spec.dpi);
    const int64_t q = spec.snapPage ? lo.paperPxH - 2 * lo.hwMarginPx
                                    : snapPx(sh.printableH(), spec.dpi);
    const int64_t v = snapPx(spec.overlap, spec.dpi);
    if (p < 1 || q < 1)
        throw std::runtime_error("printable area is under one device pixel");
    if (v >= std::min(p, q))
        throw std::runtime_error("overlap must be smaller than the sheet");
    const int64_t sx = p - v, sy = q - v;

    // User margins in plane pixels: the image's inset from the maximum
    // printable area, per edge.
    const int64_t mL = snapPx(spec.marginLeft, spec.dpi);
    const int64_t mR = snapPx(spec.marginRight, spec.dpi);
    const int64_t mT = snapPx(spec.marginTop, spec.dpi);
    const int64_t mB = snapPx(spec.marginBottom, spec.dpi);

    // Grid dimensions. Size/Scale must cover the artwork plus its margins.
    int cols = 0, rows = 0;
    switch (spec.mode) {
    case SizeMode::Grid:
        cols = spec.gridCols;
        rows = spec.gridRows;
        if (cols < 1 || rows < 1)
            throw std::runtime_error("grid must be at least 1x1");
        break;
    case SizeMode::Size: {
        if (spec.targetW <= 0 || spec.targetH <= 0)
            throw std::runtime_error("size mode needs a target W x H");
        const int64_t tw = snapPx(spec.targetW, spec.dpi) + mL + mR;
        const int64_t th = snapPx(spec.targetH, spec.dpi) + mT + mB;
        cols = sheetsToCover(tw, p, sx);
        rows = sheetsToCover(th, q, sy);
        break;
    }
    case SizeMode::Scale: {
        if (spec.scale <= 0)
            throw std::runtime_error("scale must be > 0");
        const int64_t tw =
            static_cast<int64_t>(std::llround(srcW * spec.scale)) + mL + mR;
        const int64_t th =
            static_cast<int64_t>(std::llround(srcH * spec.scale)) + mT + mB;
        cols = sheetsToCover(tw, p, sx);
        rows = sheetsToCover(th, q, sy);
        break;
    }
    }
    if (static_cast<int64_t>(cols) * rows > 200)
        throw std::runtime_error("layout exceeds 200 sheets — check the spec");

    lo.cols = cols;
    lo.rows = rows;
    lo.sheetPxW = static_cast<int>(p);
    lo.sheetPxH = static_cast<int>(q);
    lo.overlapPx = static_cast<int>(v);
    lo.planeW = (cols - 1) * sx + p;
    lo.planeH = (rows - 1) * sy + q;

    // Artwork placement: fit within the printable area inset by the user
    // margins, keeping the source aspect, then center inside that box.
    const int64_t availW = lo.planeW - mL - mR;
    const int64_t availH = lo.planeH - mT - mB;
    if (availW <= 0 || availH <= 0)
        throw std::runtime_error("margins leave no room for the image");
    int64_t artW = 0, artH = 0;
    if (spec.mode == SizeMode::Scale) {
        artW = static_cast<int64_t>(std::llround(srcW * spec.scale));
        artH = static_cast<int64_t>(std::llround(srcH * spec.scale));
        if (artW > availW || artH > availH)
            throw std::runtime_error("scaled artwork exceeds the poster plane");
    } else {
        int64_t boxW = availW, boxH = availH;
        if (spec.mode == SizeMode::Size) {
            boxW = std::min(boxW, snapPx(spec.targetW, spec.dpi));
            boxH = std::min(boxH, snapPx(spec.targetH, spec.dpi));
        }
        const double k = std::min(
            static_cast<double>(boxW) / static_cast<double>(srcW),
            static_cast<double>(boxH) / static_cast<double>(srcH));
        artW = std::max<int64_t>(1, static_cast<int64_t>(std::floor(srcW * k)));
        artH = std::max<int64_t>(1, static_cast<int64_t>(std::floor(srcH * k)));
    }
    // Center within [mL, planeW-mR] x [mT, planeH-mB]: equal margins put
    // the art dead center; asymmetric margins push it accordingly.
    lo.artRect = {mL + (availW - artW) / 2, mT + (availH - artH) / 2, artW,
                  artH};

    lo.assembledWmm = pxToMm(static_cast<double>(lo.planeW), spec.dpi);
    lo.assembledHmm = pxToMm(static_cast<double>(lo.planeH), spec.dpi);
    lo.artWmm = pxToMm(static_cast<double>(artW), spec.dpi);
    lo.artHmm = pxToMm(static_cast<double>(artH), spec.dpi);
    lo.overlapMm = pxToMm(static_cast<double>(v), spec.dpi);

    // Sheets, then sort into output page order.
    lo.sheets.reserve(static_cast<size_t>(cols) * rows);
    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
            SheetTile t;
            t.row = r;
            t.col = c;
            t.pageIndex = pageIndexFor(spec.order, r, c, rows, cols);
            t.plane = {c * sx, r * sy, p, q};
            t.ovLeft = c > 0 ? static_cast<int>(v) : 0;
            t.ovRight = c < cols - 1 ? static_cast<int>(v) : 0;
            t.ovTop = r > 0 ? static_cast<int>(v) : 0;
            t.ovBottom = r < rows - 1 ? static_cast<int>(v) : 0;
            t.label = "R" + std::to_string(r + 1) + "C" + std::to_string(c + 1);
            lo.sheets.push_back(std::move(t));
        }
    }
    std::sort(lo.sheets.begin(), lo.sheets.end(),
              [](const SheetTile& a, const SheetTile& b) {
                  return a.pageIndex < b.pageIndex;
              });
    return lo;
}

std::string layoutReport(const PosterLayout& lo) {
    char buf[512];
    std::snprintf(
        buf, sizeof(buf),
        "%d x %d sheets (%zu pages), poster %.1f x %.1f mm "
        "(%.1f x %.1f in), artwork %.1f x %.1f mm, overlap %.1f mm, "
        "%lld x %lld px @ %d dpi, sheet printable %d x %d px",
        lo.cols, lo.rows, lo.sheets.size(), lo.assembledWmm, lo.assembledHmm,
        lo.assembledWmm / 25.4, lo.assembledHmm / 25.4, lo.artWmm, lo.artHmm,
        lo.overlapMm, static_cast<long long>(lo.planeW),
        static_cast<long long>(lo.planeH), lo.dpi, lo.sheetPxW, lo.sheetPxH);
    return buf;
}

std::string pageReport(const PosterLayout& lo) {
    char buf[512];
    // The snapped page is what gets DECLARED, so it is stated in both units
    // and the margin is stated in pixels too — a whole-pixel margin is the
    // half of the snap that keeps the content origin on the grid, and it is
    // the half a reader would otherwise never see.
    if (lo.pageSnapped) {
        std::snprintf(buf, sizeof(buf),
                      "page %.4f x %.4f mm = %lld x %lld px @ %d dpi "
                      "(snapped to whole pixels), hardware margin %.4f mm "
                      "= %lld px, printable %d x %d px",
                      lo.paperWmm, lo.paperHmm,
                      static_cast<long long>(lo.paperPxW),
                      static_cast<long long>(lo.paperPxH), lo.dpi,
                      lo.hwMarginMm, static_cast<long long>(lo.hwMarginPx),
                      lo.sheetPxW, lo.sheetPxH);
    } else {
        // Say what it costs, because --no-snap is the option that reinstates
        // the resampling the snap exists to remove.
        std::snprintf(buf, sizeof(buf),
                      "page %.4f x %.4f mm = %.3f x %.3f px @ %d dpi "
                      "(NOT snapped: fractional page edges will be "
                      "resampled), hardware margin %.4f mm, "
                      "printable %d x %d px",
                      lo.paperWmm, lo.paperHmm, mmToPx(lo.paperWmm, lo.dpi),
                      mmToPx(lo.paperHmm, lo.dpi), lo.dpi, lo.hwMarginMm,
                      lo.sheetPxW, lo.sheetPxH);
    }
    return buf;
}

} // namespace grain::tile
