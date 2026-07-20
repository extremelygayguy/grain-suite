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
    const SheetSpec& sh = spec.sheet;
    if (sh.printableW() < 20.0 || sh.printableH() < 20.0)
        throw std::runtime_error("printable area under 20mm — check margins");
    if (spec.overlap < 0)
        throw std::runtime_error("overlap must be >= 0");
    if (spec.outerMargin < 0)
        throw std::runtime_error("outer margin must be >= 0");

    PosterLayout lo;
    lo.dpi = spec.dpi;
    lo.paperWmm = sh.orientedW();
    lo.paperHmm = sh.orientedH();
    lo.contentOriginMm = sh.hardwareMargin + sh.extraMargin;

    // The single mm -> px snap: sheet printable size and overlap.
    const int64_t p = snapPx(sh.printableW(), spec.dpi);
    const int64_t q = snapPx(sh.printableH(), spec.dpi);
    const int64_t v = snapPx(spec.overlap, spec.dpi);
    if (v >= std::min(p, q))
        throw std::runtime_error("overlap must be smaller than the sheet");
    const int64_t sx = p - v, sy = q - v;
    const int64_t outer = snapPx(spec.outerMargin, spec.dpi);

    // Grid dimensions.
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
        const int64_t tw = snapPx(spec.targetW, spec.dpi) + 2 * outer;
        const int64_t th = snapPx(spec.targetH, spec.dpi) + 2 * outer;
        cols = sheetsToCover(tw, p, sx);
        rows = sheetsToCover(th, q, sy);
        break;
    }
    case SizeMode::Scale: {
        if (spec.scale <= 0)
            throw std::runtime_error("scale must be > 0");
        const int64_t tw =
            static_cast<int64_t>(std::llround(srcW * spec.scale)) + 2 * outer;
        const int64_t th =
            static_cast<int64_t>(std::llround(srcH * spec.scale)) + 2 * outer;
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

    // Artwork placement: keep the source aspect.
    const int64_t availW = lo.planeW - 2 * outer;
    const int64_t availH = lo.planeH - 2 * outer;
    if (availW <= 0 || availH <= 0)
        throw std::runtime_error("outer margin leaves no room for the image");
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
    lo.artRect = {(lo.planeW - artW) / 2, (lo.planeH - artH) / 2, artW, artH};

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

} // namespace grain::tile
