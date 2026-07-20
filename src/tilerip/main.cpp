// tilerip — tiled-poster RIP for mono laser printing (stages 1+2:
// layout, grain, screening, preflight, PDF; print submission is stage 3).
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "core/color.h"
#include "core/pipeline.h"
#include "core/stack.h"
#include "io/image_io.h"
#include "io/pdf_io.h"
#include "io/resample_reader.h"
#include "screen/plane_writer.h"
#include "screen/screen.h"
#include "tile/layout.h"
#include "tile/sheet_raster.h"

namespace {

using namespace grain;

const char* kUsage = R"(tilerip — tiled poster RIP for mono laser printers

Usage:
  tilerip <input image> -o <poster.pdf> [options]
  tilerip --target pixelgrid|wedge -o <target.pdf> [--dpi N] [screen opts]

Geometry (pick one):
  --grid CxR            sheets across x down (default 2x3)
  --size WxH            target artwork size in mm; grid derived
  --scale F             print pixels per source pixel; grid derived

Sheet:
  --sheet A4|letter|WxH paper size (default A4; WxH in mm)
  --landscape           rotate the sheet
  --hw-margin MM        printer's unprintable border (default 4.23)
  --margin MM           extra margin inside the printable area (default 0)

Poster:
  --overlap MM          interior-edge overlap (default 10)
  --outer-margin MM     border of the assembled poster (default 0)
  --order row|column|serpentine   page output order (default row)
  --no-trim --no-reg --no-labels  suppress individual marks
  --dpi N               device resolution (default 600)

Rendering:
  -p, --preset FILE     grain stack JSON (same schema as graingen)
  --screen bluenoise|clustered|ed|threshold|gray   (default bluenoise)
  --lpi N --angle DEG   clustered-dot frequency/angle (default 106/45)
  --threshold F         threshold-mode level (default 0.5)
  --cutoff F            highlight coverage cutoff, no-dot floor (default 0)
  --tile N --threads N  pipeline knobs

Output:
  -o, --output FILE     multi-page PDF (required unless --dry-run)
  --preflight FILE.png  whole-poster contact sheet with sheet boundaries
  --dry-run             print the resolved layout and exit
)";

struct Args {
    std::string input, output, preset, preflight, target;
    tile::PosterSpec spec;
    screen::ScreenParams sp;
    bool gray = false;
    bool dryRun = false;
    int tileSize = 512, threads = 0;
};

bool parsePair(const std::string& s, char sep, double& a, double& b) {
    const size_t i = s.find(sep);
    if (i == std::string::npos) return false;
    a = std::stod(s.substr(0, i));
    b = std::stod(s.substr(i + 1));
    return true;
}

Args parseArgs(int argc, char** argv) {
    Args a;
    a.spec.mode = tile::SizeMode::Grid;
    for (int i = 1; i < argc; ++i) {
        std::string k = argv[i];
        auto need = [&]() -> std::string {
            if (i + 1 >= argc)
                throw std::runtime_error("missing value for " + k);
            return argv[++i];
        };
        if (k == "-o" || k == "--output") a.output = need();
        else if (k == "-p" || k == "--preset") a.preset = need();
        else if (k == "--preflight") a.preflight = need();
        else if (k == "--target") a.target = need();
        else if (k == "--grid") {
            double c, r;
            if (!parsePair(need(), 'x', c, r))
                throw std::runtime_error("--grid wants CxR, e.g. 2x3");
            a.spec.mode = tile::SizeMode::Grid;
            a.spec.gridCols = static_cast<int>(c);
            a.spec.gridRows = static_cast<int>(r);
        } else if (k == "--size") {
            if (!parsePair(need(), 'x', a.spec.targetW, a.spec.targetH))
                throw std::runtime_error("--size wants WxH in mm");
            a.spec.mode = tile::SizeMode::Size;
        } else if (k == "--scale") {
            a.spec.scale = std::stod(need());
            a.spec.mode = tile::SizeMode::Scale;
        } else if (k == "--sheet") {
            std::string v = need();
            std::transform(v.begin(), v.end(), v.begin(), ::tolower);
            if (v == "a4") {
                a.spec.sheet.paperW = 210;
                a.spec.sheet.paperH = 297;
            } else if (v == "letter") {
                a.spec.sheet.paperW = 215.9;
                a.spec.sheet.paperH = 279.4;
            } else if (!parsePair(v, 'x', a.spec.sheet.paperW,
                                  a.spec.sheet.paperH)) {
                throw std::runtime_error("--sheet wants A4, letter, or WxH mm");
            }
        } else if (k == "--landscape") a.spec.sheet.landscape = true;
        else if (k == "--hw-margin") a.spec.sheet.hardwareMargin = std::stod(need());
        else if (k == "--margin") a.spec.sheet.extraMargin = std::stod(need());
        else if (k == "--overlap") a.spec.overlap = std::stod(need());
        else if (k == "--outer-margin") a.spec.outerMargin = std::stod(need());
        else if (k == "--order") {
            const std::string v = need();
            a.spec.order = v == "column" ? tile::SheetOrder::ColumnMajor
                           : v == "serpentine" ? tile::SheetOrder::Serpentine
                                               : tile::SheetOrder::RowMajor;
        } else if (k == "--no-trim") a.spec.trimMarks = false;
        else if (k == "--no-reg") a.spec.regMarks = false;
        else if (k == "--no-labels") a.spec.labels = false;
        else if (k == "--dpi") a.spec.dpi = std::stoi(need());
        else if (k == "--screen") {
            const std::string v = need();
            if (v == "gray") a.gray = true;
            else if (v == "bluenoise") a.sp.type = screen::ScreenType::BlueNoise;
            else if (v == "clustered") a.sp.type = screen::ScreenType::ClusteredDot;
            else if (v == "ed") a.sp.type = screen::ScreenType::ErrorDiffusion;
            else if (v == "threshold") a.sp.type = screen::ScreenType::Threshold;
            else throw std::runtime_error("unknown screen: " + v);
        } else if (k == "--lpi") a.sp.lpi = std::stof(need());
        else if (k == "--angle") a.sp.angleDeg = std::stof(need());
        else if (k == "--threshold") a.sp.threshold = std::stof(need());
        else if (k == "--cutoff") a.sp.highlightCutoff = std::stof(need());
        else if (k == "--tile") a.tileSize = std::stoi(need());
        else if (k == "--threads") a.threads = std::stoi(need());
        else if (k == "--dry-run") a.dryRun = true;
        else if (k == "-h" || k == "--help") {
            std::fputs(kUsage, stdout);
            std::exit(0);
        } else if (!k.empty() && k[0] == '-')
            throw std::runtime_error("unknown option: " + k);
        else if (a.input.empty()) a.input = k;
        else throw std::runtime_error("unexpected argument: " + k);
    }
    a.sp.dpi = a.spec.dpi;
    return a;
}

// 8-bit gray poster plane for --screen gray (continuous-tone pages).
struct Gray8Plane {
    int64_t w = 0, h = 0;
    std::vector<uint8_t> px;
    void reset(int64_t width, int64_t height) {
        w = width;
        h = height;
        px.assign(static_cast<size_t>(w) * h, 255);
    }
    uint8_t* row(int64_t y) { return px.data() + static_cast<size_t>(y) * w; }
};

void writePreflight(const std::string& path, const screen::BitPlane* bits,
                    const Gray8Plane* gray, const tile::PosterLayout& lo) {
    const int64_t planeW = bits ? bits->w : gray->w;
    const int64_t planeH = bits ? bits->h : gray->h;
    const int64_t step = std::max<int64_t>(1, (planeW + 2399) / 2400);
    const int64_t outW = planeW / step, outH = planeH / step;

    WriterOptions wopt;
    wopt.bitDepth = 8;
    auto writer = openPngWriter(path, outW, outH, 3, wopt);
    std::vector<float> row(static_cast<size_t>(outW) * 3);
    for (int64_t oy = 0; oy < outH; ++oy) {
        for (int64_t ox = 0; ox < outW; ++ox) {
            // Box-average the step x step block.
            double sum = 0.0;
            for (int64_t dy = 0; dy < step; ++dy) {
                const int64_t y = oy * step + dy;
                for (int64_t dx = 0; dx < step; ++dx) {
                    const int64_t x = ox * step + dx;
                    sum += bits ? (bits->ink(x, y) ? 0.0 : 1.0)
                                : gray->px[static_cast<size_t>(y) * planeW + x] /
                                      255.0;
                }
            }
            float v = static_cast<float>(sum / (step * step));
            float r = v, g = v, b = v;
            // Sheet boundaries (amber) and overlap shading (blue tint).
            const int64_t x = ox * step, y = oy * step;
            for (const tile::SheetTile& t : lo.sheets) {
                const bool inX = x >= t.plane.x && x < t.plane.right();
                const bool inY = y >= t.plane.y && y < t.plane.bottom();
                if (!inX || !inY) continue;
                const bool inOverlapX = (t.ovLeft && x < t.plane.x + t.ovLeft) ||
                                        (t.ovRight &&
                                         x >= t.plane.right() - t.ovRight);
                const bool inOverlapY = (t.ovTop && y < t.plane.y + t.ovTop) ||
                                        (t.ovBottom &&
                                         y >= t.plane.bottom() - t.ovBottom);
                if (inOverlapX || inOverlapY) {
                    b = std::min(1.0f, b + 0.18f);
                    r *= 0.92f;
                }
                const int64_t edge = step * 2;
                if (x - t.plane.x < edge || t.plane.right() - x <= edge ||
                    y - t.plane.y < edge || t.plane.bottom() - y <= edge) {
                    r = 0.91f; g = 0.64f; b = 0.24f; // #e8a33d
                }
            }
            row[static_cast<size_t>(ox) * 3] = r;
            row[static_cast<size_t>(ox) * 3 + 1] = g;
            row[static_cast<size_t>(ox) * 3 + 2] = b;
        }
        writer->writeRows(1, row.data());
    }
    writer->finish();
    std::fprintf(stderr, "wrote preflight %s (%lld x %lld)\n", path.c_str(),
                 static_cast<long long>(outW), static_cast<long long>(outH));
}

void addSheetPages(PdfWriter& pdf, const tile::PosterLayout& lo,
                   const Args& a, const screen::BitPlane* bits,
                   Gray8Plane* gray) {
    tile::MarkOptions marks;
    marks.trim = a.spec.trimMarks;
    marks.reg = a.spec.regMarks;
    marks.label = a.spec.labels;
    marks.totalPages = static_cast<int>(lo.sheets.size());

    screen::BitPlane sheetBits;
    std::vector<uint8_t> sheetGray;
    for (const tile::SheetTile& t : lo.sheets) {
        PdfImagePage page;
        page.pageWmm = lo.paperWmm;
        page.pageHmm = lo.paperHmm;
        page.imgXmm = lo.contentOriginMm;
        page.imgYmm = lo.contentOriginMm;
        page.imgWmm = tile::pxToMm(static_cast<double>(lo.sheetPxW), lo.dpi);
        page.imgHmm = tile::pxToMm(static_cast<double>(lo.sheetPxH), lo.dpi);
        page.w = lo.sheetPxW;
        page.h = lo.sheetPxH;
        if (bits) {
            tile::extractSheetBits(*bits, lo, t, marks, sheetBits);
            page.data = sheetBits.bits.data();
            page.strideBytes = sheetBits.stride;
            page.bitsPerComponent = 1;
        } else {
            sheetGray.assign(
                static_cast<size_t>(lo.sheetPxW) * lo.sheetPxH, 255);
            for (int64_t y = 0; y < t.plane.h; ++y)
                std::memcpy(sheetGray.data() +
                                static_cast<size_t>(y) * lo.sheetPxW,
                            gray->row(t.plane.y + y) + t.plane.x,
                            static_cast<size_t>(t.plane.w));
            const auto setter = [&](int64_t x, int64_t y) {
                if (x >= 0 && y >= 0 && x < lo.sheetPxW && y < lo.sheetPxH)
                    sheetGray[static_cast<size_t>(y) * lo.sheetPxW + x] = 0;
            };
            tile::drawSheetMarks(lo, t, marks, setter);
            page.data = sheetGray.data();
            page.strideBytes = lo.sheetPxW;
            page.bitsPerComponent = 8;
        }
        pdf.addImagePage(page);
        std::fprintf(stderr, "  page %d: %s\n", t.pageIndex + 1,
                     t.label.c_str());
    }
}

int runPoster(const Args& a) {
    auto srcReader = openReader(a.input);
    const ImageInfo srcInfo = srcReader->info();
    const tile::PosterLayout lo =
        tile::solveLayout(a.spec, srcInfo.width, srcInfo.height);
    std::fprintf(stderr, "%s\n", tile::layoutReport(lo).c_str());
    if (a.dryRun) {
        for (const tile::SheetTile& t : lo.sheets)
            std::fprintf(stderr, "  page %d: %s plane [%lld,%lld %lldx%lld]\n",
                         t.pageIndex + 1, t.label.c_str(),
                         static_cast<long long>(t.plane.x),
                         static_cast<long long>(t.plane.y),
                         static_cast<long long>(t.plane.w),
                         static_cast<long long>(t.plane.h));
        return 0;
    }
    if (a.output.empty())
        throw std::runtime_error("-o is required (or use --dry-run)");

    GrainStack stack;
    if (!a.preset.empty()) stack = loadStackFromFile(a.preset);

    // Source -> poster-resolution rows -> grain -> gray plane rows -> sink.
    auto resampled = std::make_unique<ResampleReader>(
        std::move(srcReader), lo.artRect.w, lo.artRect.h);
    ColorManager cm(srcInfo.icc, srcInfo.channels);

    screen::BitPlane bits;
    Gray8Plane gray;
    std::unique_ptr<screen::PlaneScreener> screener;
    screen::PlaneWriter::RowSink sink;
    if (a.gray) {
        gray.reset(lo.planeW, lo.planeH);
        int64_t y = 0;
        sink = [&gray, y](const float* row, int64_t count) mutable {
            for (int64_t r = 0; r < count; ++r, ++y) {
                uint8_t* dst = gray.row(y);
                for (int64_t x = 0; x < gray.w; ++x)
                    dst[x] = static_cast<uint8_t>(
                        std::clamp(row[r * gray.w + x], 0.0f, 1.0f) * 255.0f +
                        0.5f);
            }
        };
    } else {
        screener = std::make_unique<screen::PlaneScreener>(lo.planeW, lo.planeH,
                                                           a.sp, bits);
        sink = [&screener](const float* row, int64_t count) {
            screener->pushRows(row, count);
        };
    }

    screen::PlaneWriter planeWriter(lo.planeW, lo.planeH, lo.artRect,
                                    srcInfo.channels, std::move(sink));
    PipelineOptions opt;
    opt.tileSize = a.tileSize;
    opt.threads = a.threads;
    opt.progress = [](int64_t done, int64_t total) {
        std::fprintf(stderr, "\r  render %lld / %lld rows (%.0f%%)",
                     static_cast<long long>(done),
                     static_cast<long long>(total),
                     100.0 * static_cast<double>(done) /
                         static_cast<double>(total));
        if (done >= total) std::fprintf(stderr, "\n");
    };

    const auto t0 = std::chrono::steady_clock::now();
    applyGrain(*resampled, planeWriter, stack, cm, opt);
    planeWriter.finish();
    const auto dt =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - t0);
    std::fprintf(stderr, "plane rendered in %.1fs\n", dt.count());

    if (!a.preflight.empty())
        writePreflight(a.preflight, a.gray ? nullptr : &bits,
                       a.gray ? &gray : nullptr, lo);

    PdfWriter pdf(a.output);
    addSheetPages(pdf, lo, a, a.gray ? nullptr : &bits, a.gray ? &gray : nullptr);
    pdf.finish();
    std::fprintf(stderr, "wrote %s (%zu pages)\n", a.output.c_str(),
                 lo.sheets.size());
    return 0;
}

// --- physical validation targets --------------------------------------

// Pixel grid: does the print path deliver our pixels 1:1? Checkerboards,
// line pairs, and the isolated-dot ladder (1/2/4/9 px clusters).
void drawPixelGrid(screen::BitPlane& b) {
    const int64_t w = b.w, h = b.h;
    const int64_t band = h / 6;
    // Band 0: single-pixel checkerboard. Band 1: 2px checker.
    for (int64_t y = 0; y < band; ++y)
        for (int64_t x = 0; x < w; ++x)
            if (((x + y) & 1) == 0) b.setInk(x, y);
    for (int64_t y = band; y < 2 * band; ++y)
        for (int64_t x = 0; x < w; ++x)
            if ((((x / 2) + (y / 2)) & 1) == 0) b.setInk(x, y);
    // Band 2: vertical 1px line pairs; band 3: horizontal.
    for (int64_t y = 2 * band; y < 3 * band; ++y)
        for (int64_t x = 0; x < w; x += 2) b.setInk(x, y);
    for (int64_t y = 3 * band; y < 4 * band; y += 2)
        for (int64_t x = 0; x < w; ++x) b.setInk(x, y);
    // Band 4: dot ladder — isolated clusters of 1, 2x1, 2x2, 3x3 px on a
    // 40px pitch, one cluster size per quarter of the band.
    const int64_t y4 = 4 * band;
    const struct { int cw, chh; } sizes[] = {{1, 1}, {2, 1}, {2, 2}, {3, 3}};
    for (int s = 0; s < 4; ++s) {
        const int64_t x0 = w * s / 4;
        const int64_t x1 = w * (s + 1) / 4;
        for (int64_t y = y4 + 20; y < 5 * band; y += 40)
            for (int64_t x = x0 + 20; x < x1 - 4; x += 40)
                for (int dy = 0; dy < sizes[s].chh; ++dy)
                    for (int dx = 0; dx < sizes[s].cw; ++dx)
                        b.setInk(x + dx, y + dy);
    }
    // Band 5: solid black (fuser/toner uniformity).
    for (int64_t y = 5 * band; y < h; ++y)
        for (int64_t x = 0; x < w; ++x) b.setInk(x, y);
}

int runTarget(const Args& a) {
    if (a.output.empty()) throw std::runtime_error("--target needs -o");
    tile::PosterSpec spec = a.spec;
    spec.mode = tile::SizeMode::Grid;
    spec.gridCols = spec.gridRows = 1;
    spec.overlap = 0;
    spec.trimMarks = spec.regMarks = spec.labels = false;
    // Dummy source: layout only needs an aspect.
    const tile::PosterLayout lo = tile::solveLayout(spec, 100, 141);

    screen::BitPlane bits;
    if (a.target == "pixelgrid") {
        bits.reset(lo.sheetPxW, lo.sheetPxH);
        drawPixelGrid(bits);
    } else if (a.target == "wedge") {
        // 21-step wedge, screened with the chosen screen.
        screen::PlaneScreener sc(lo.sheetPxW, lo.sheetPxH, a.sp, bits);
        std::vector<float> row(static_cast<size_t>(lo.sheetPxW));
        for (int64_t y = 0; y < lo.sheetPxH; ++y) {
            for (int64_t x = 0; x < lo.sheetPxW; ++x) {
                const int step = static_cast<int>(x * 21 / lo.sheetPxW);
                row[static_cast<size_t>(x)] =
                    1.0f - static_cast<float>(step) / 20.0f;
            }
            sc.pushRows(row.data(), 1);
        }
    } else {
        throw std::runtime_error("unknown target: " + a.target +
                                 " (pixelgrid|wedge)");
    }

    PdfWriter pdf(a.output);
    PdfImagePage page;
    page.pageWmm = lo.paperWmm;
    page.pageHmm = lo.paperHmm;
    page.imgXmm = page.imgYmm = lo.contentOriginMm;
    page.imgWmm = tile::pxToMm(static_cast<double>(lo.sheetPxW), lo.dpi);
    page.imgHmm = tile::pxToMm(static_cast<double>(lo.sheetPxH), lo.dpi);
    page.data = bits.bits.data();
    page.w = bits.w;
    page.h = bits.h;
    page.strideBytes = bits.stride;
    page.bitsPerComponent = 1;
    pdf.addImagePage(page);
    pdf.finish();
    std::fprintf(stderr, "wrote %s target %s (%d dpi)\n", a.target.c_str(),
                 a.output.c_str(), lo.dpi);
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    try {
        Args a = parseArgs(argc, argv);
        if (!a.target.empty()) return runTarget(a);
        if (a.input.empty())
            throw std::runtime_error("an input image is required");
        return runPoster(a);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n\n%s", e.what(), kUsage);
        return 1;
    }
}
