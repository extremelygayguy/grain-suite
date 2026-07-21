// tilerip — tiled-poster RIP for mono laser printing (stages 1+2:
// layout, grain, screening, preflight, PDF; print submission is stage 3).
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cctype>
#include <cstring>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "screen/gray_space.h"
#include "screen/tone.h"
#include "io/image_io.h"
#include "io/pdf_io.h"
#include "io/print_cups.h"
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
  --hw-margin MM        printer's unprintable border (default 4.32)
  --margin MM           extra margin, all four edges (default 0)
  --margins L,R,T,B     extra margins per edge, mm

Poster:
  --overlap MM          interior-edge overlap (default 10)
  --order row|column|serpentine   page output order (default row)
  --no-trim --no-reg --no-labels  suppress individual marks
  --dpi N               device resolution (default 600)

Color (everything downstream is the gray working space):
  --gray-gamma G        working-space gray gamma (default 2.2). Tagged and
                        color sources convert appearance-preserving;
                        untagged grayscale files are READ as this gamma.

Tone (adjusted in 16-bit float, then quantized to 8-bit for screening):
  --levels IB,IW,G,OB,OW  Photoshop-style levels: input black/white and
                        output black/white 0..255, mid gamma G (float)
  --curve "x:y,x:y,…"   PCHIP tone curve control points in 0..1

Screening (8-bit gray in, 1-bit dots out):
  --screen bluenoise|white|clustered|ed|threshold|gray
                        (default bluenoise; threshold suits art that is
                        already dithered)
  --seed N              noise-mask dot pattern seed (default 1)
  --lpi N --angle DEG   clustered-dot frequency/angle (default 106/45)
  --dot N               bluenoise/ed: smallest cluster in device px
                        (default 1; 2+ prints more reliably on toner)
  --threshold F         threshold-mode level (default 0.5)
  --cutoff F            highlight coverage cutoff, no-dot floor (default 0)
  --tile N --threads N  pipeline knobs

Output:
  -o, --output FILE     multi-page PDF (required unless --dry-run/--print)
  --preflight FILE.png  whole-poster contact sheet with sheet boundaries
  --dry-run             print the resolved layout and exit

Print (submit straight to a CUPS queue; print-scaling=none is forced so
pre-screened pages land 1:1):
  --print QUEUE         submit the poster to this printer queue
  --printers            list available queues and exit
  --print-caps QUEUE    list a queue's controllable options and exit
  --quality draft|normal|high      cupsPrintQuality
  --media-type TYPE     e.g. stationery-heavyweight, stationery-bond
  --source auto|manual|tray-1      input slot
  --copies N            number of copies
)";

struct Args {
    std::string input, output, preflight, target;
    tile::PosterSpec spec;
    screen::ScreenParams sp;
    screen::GraySpace gs;
    screen::ToneParams tone;
    bool gray = false;
    bool dryRun = false;
    int tileSize = 512, threads = 0;
    // Print path.
    std::string printQueue, listCapsQueue, mediaType, source, quality;
    bool listPrinters = false;
    int copies = 1;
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
        else if (k == "--margin") {
            const double m = std::stod(need());
            a.spec.marginLeft = a.spec.marginRight = m;
            a.spec.marginTop = a.spec.marginBottom = m;
        } else if (k == "--margins") {
            const std::string v = need();
            double l, r, t, b;
            if (std::sscanf(v.c_str(), "%lf,%lf,%lf,%lf", &l, &r, &t, &b) != 4)
                throw std::runtime_error("--margins wants L,R,T,B in mm");
            a.spec.marginLeft = l;
            a.spec.marginRight = r;
            a.spec.marginTop = t;
            a.spec.marginBottom = b;
        }
        else if (k == "--overlap") a.spec.overlap = std::stod(need());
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
            else if (v == "white") a.sp.type = screen::ScreenType::WhiteNoise;
            else if (v == "clustered") a.sp.type = screen::ScreenType::ClusteredDot;
            else if (v == "ed") a.sp.type = screen::ScreenType::ErrorDiffusion;
            else if (v == "threshold") a.sp.type = screen::ScreenType::Threshold;
            else throw std::runtime_error("unknown screen: " + v);
        } else if (k == "--gray-gamma") a.gs.gamma = std::stod(need());
        else if (k == "--levels") {
            const std::string v = need();
            float ib, iw, g, ob, ow;
            if (std::sscanf(v.c_str(), "%f,%f,%f,%f,%f", &ib, &iw, &g, &ob,
                            &ow) != 5)
                throw std::runtime_error("--levels wants IB,IW,G,OB,OW");
            a.tone.levels.inBlack = ib / 255.0f;
            a.tone.levels.inWhite = iw / 255.0f;
            a.tone.levels.gamma = g;
            a.tone.levels.outBlack = ob / 255.0f;
            a.tone.levels.outWhite = ow / 255.0f;
        } else if (k == "--curve") {
            std::vector<CurvePoint> pts;
            const std::string v = need();
            size_t pos = 0;
            while (pos < v.size()) {
                const size_t next = v.find(',', pos);
                const std::string pair = v.substr(pos, next - pos);
                float x, y;
                if (std::sscanf(pair.c_str(), "%f:%f", &x, &y) != 2)
                    throw std::runtime_error("--curve wants \"x:y,x:y,…\"");
                pts.push_back({x, y});
                if (next == std::string::npos) break;
                pos = next + 1;
            }
            a.tone.curve = Curve(std::move(pts));
        } else if (k == "--lpi") a.sp.lpi = std::stof(need());
        else if (k == "--angle") a.sp.angleDeg = std::stof(need());
        else if (k == "--threshold") a.sp.threshold = std::stof(need());
        else if (k == "--cutoff") a.sp.highlightCutoff = std::stof(need());
        else if (k == "--dot") a.sp.dotSize = std::stoi(need());
        else if (k == "--seed")
            a.sp.seed = static_cast<uint32_t>(std::stoul(need()));
        else if (k == "--tile") a.tileSize = std::stoi(need());
        else if (k == "--threads") a.threads = std::stoi(need());
        else if (k == "--print") a.printQueue = need();
        else if (k == "--printers") a.listPrinters = true;
        else if (k == "--print-caps") a.listCapsQueue = need();
        else if (k == "--quality") a.quality = need();
        else if (k == "--media-type") a.mediaType = need();
        else if (k == "--source") a.source = need();
        else if (k == "--copies") a.copies = std::stoi(need());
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
    a.sp.grayGamma = static_cast<float>(a.gs.gamma);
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
        page.imgXmm = lo.contentOriginXmm;
        page.imgYmm = lo.contentOriginYmm;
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
            page.calGrayGamma = a.gs.gamma; // tag the working space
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
    // Printing needs a file to submit; if none was named, use a temp PDF.
    std::string outPath = a.output;
    if (outPath.empty()) {
        if (a.printQueue.empty())
            throw std::runtime_error(
                "-o is required (or use --dry-run / --print)");
        outPath = "/tmp/tilerip_print.pdf";
    }

    // A purely gray pipeline: source -> working gray (ICC, chosen intent)
    // -> resample (single channel, float) -> tone LUT (16-bit adjust,
    // one quantize to 8-bit) -> screener / continuous-tone store.
    // Artistic processing belongs upstream (Grain Studio).
    auto grayReader = std::make_unique<screen::GrayReader>(
        std::move(srcReader), a.gs, a.threads);
    auto resampled = std::make_unique<ResampleReader>(
        std::move(grayReader), lo.artRect.w, lo.artRect.h, a.threads);

    screen::BitPlane bits;
    Gray8Plane gray;
    std::unique_ptr<screen::PlaneScreener> screener;
    screen::PlaneWriter::RowSink sink;
    if (a.gray) {
        gray.reset(lo.planeW, lo.planeH);
        int64_t y = 0;
        sink = [&gray, y](const uint8_t* rows, int64_t count) mutable {
            std::memcpy(gray.row(y), rows,
                        static_cast<size_t>(count) * gray.w);
            y += count;
        };
    } else {
        screener = std::make_unique<screen::PlaneScreener>(
            lo.planeW, lo.planeH, a.sp, bits, a.threads);
        sink = [&screener](const uint8_t* rows, int64_t count) {
            screener->pushRows(rows, count);
        };
    }

    screen::PlaneWriter planeWriter(lo.planeW, lo.planeH, lo.artRect,
                                    screen::buildToneLut(a.tone),
                                    std::move(sink), a.threads);

    const auto t0 = std::chrono::steady_clock::now();
    const int band = std::clamp(a.tileSize, 64, 1024);
    std::vector<float> buf(static_cast<size_t>(band) * lo.artRect.w);
    for (int64_t done = 0; done < lo.artRect.h;) {
        const int n =
            static_cast<int>(std::min<int64_t>(band, lo.artRect.h - done));
        resampled->readRows(n, buf.data());
        planeWriter.writeRows(n, buf.data());
        done += n;
        std::fprintf(stderr, "\r  render %lld / %lld rows (%.0f%%)",
                     static_cast<long long>(done),
                     static_cast<long long>(lo.artRect.h),
                     100.0 * static_cast<double>(done) /
                         static_cast<double>(lo.artRect.h));
    }
    std::fprintf(stderr, "\n");
    planeWriter.finish();
    const auto dt =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - t0);
    std::fprintf(stderr, "plane rendered in %.1fs\n", dt.count());

    if (!a.preflight.empty())
        writePreflight(a.preflight, a.gray ? nullptr : &bits,
                       a.gray ? &gray : nullptr, lo);

    {
        PdfWriter pdf(outPath);
        addSheetPages(pdf, lo, a, a.gray ? nullptr : &bits,
                      a.gray ? &gray : nullptr);
        pdf.finish();
    }
    std::fprintf(stderr, "wrote %s (%zu pages)\n", outPath.c_str(),
                 lo.sheets.size());

    if (!a.printQueue.empty()) {
        std::vector<std::pair<std::string, std::string>> opts;
        opts.emplace_back("print-scaling", "none"); // 1:1, never resample
        opts.emplace_back("ColorModel", "Gray");
        if (!a.quality.empty()) {
            std::string q = a.quality;
            q[0] = static_cast<char>(std::toupper(q[0])); // Draft/Normal/High
            opts.emplace_back("cupsPrintQuality", q);
        }
        if (!a.mediaType.empty()) opts.emplace_back("MediaType", a.mediaType);
        if (!a.source.empty()) opts.emplace_back("InputSlot", a.source);
        if (a.copies > 1) opts.emplace_back("copies", std::to_string(a.copies));
        std::string msg;
        const bool ok = submitPrintJob(a.printQueue, outPath, opts, msg);
        std::fprintf(stderr, "%s %s\n", ok ? "submitted:" : "print FAILED:",
                     msg.c_str());
        return ok ? 0 : 1;
    }
    return 0;
}

// --- physical validation targets --------------------------------------

// Pixel grid: does the print path deliver our pixels 1:1? A titled column
// of labeled, bordered swatches — checkerboards, 1px line pairs, the
// isolated-dot ladder, and a solid patch — so the printed sheet says
// exactly what each area is and what a clean 1:1 result looks like.
void drawPixelGrid(screen::BitPlane& b) {
    const int64_t w = b.w, h = b.h;
    auto ink = [&b, w, h](int64_t x, int64_t y) {
        if (x >= 0 && y >= 0 && x < w && y < h) b.setInk(x, y);
    };
    auto fill = [&ink](int64_t x, int64_t y, int64_t rw, int64_t rh) {
        for (int64_t yy = y; yy < y + rh; ++yy)
            for (int64_t xx = x; xx < x + rw; ++xx) ink(xx, yy);
    };
    auto border = [&fill](int64_t x, int64_t y, int64_t rw, int64_t rh,
                          int64_t t) {
        fill(x, y, rw, t);              // top
        fill(x, y + rh - t, rw, t);     // bottom
        fill(x, y, t, rh);              // left
        fill(x + rw - t, y, t, rh);     // right
    };

    const int64_t margin = 90;          // ~3.8mm
    const int64_t cx = margin;
    const int64_t cw = w - 2 * margin;  // content width
    const int64_t bt = 3;               // border thickness
    const int64_t pad = 24;             // pattern inset inside the border
    int64_t y = margin;

    // Title + one-line legend (drawText returns width; advance y by hand).
    tile::drawText("TILERIP 1-1 PIXEL TEST - 600 DPI", cx, y, 11, ink);
    y += 11 * 7 + 24; // glyph height (7 rows) * scale + gap
    tile::drawText("VIEW WITH A LOUPE - CLEAN EVEN TEXTURE MEANS PIXEL "
                   "PERFECT",
                   cx, y, 5, ink);
    y += 5 * 7 + 46;

    // One labeled, bordered swatch. `paint(x,y,w,h)` fills the inner area.
    const int64_t boxH = 820;
    auto swatch = [&](const char* label,
                      const std::function<void(int64_t, int64_t, int64_t,
                                               int64_t)>& paint) {
        tile::drawText(label, cx, y, 9, ink);
        y += 84;
        border(cx, y, cw, boxH, bt);
        const int64_t ix = cx + bt + pad, iy = y + bt + pad;
        const int64_t iw = cw - 2 * (bt + pad), ih = boxH - 2 * (bt + pad);
        paint(ix, iy, iw, ih);
        y += boxH + 70;
    };

    swatch("1 PX CHECKER",
           [&](int64_t x, int64_t yy, int64_t rw, int64_t rh) {
               for (int64_t j = 0; j < rh; ++j)
                   for (int64_t i = 0; i < rw; ++i)
                       if (((i + j) & 1) == 0) ink(x + i, yy + j);
           });
    swatch("2 PX CHECKER",
           [&](int64_t x, int64_t yy, int64_t rw, int64_t rh) {
               for (int64_t j = 0; j < rh; ++j)
                   for (int64_t i = 0; i < rw; ++i)
                       if ((((i / 2) + (j / 2)) & 1) == 0) ink(x + i, yy + j);
           });
    swatch("1 PX VERTICAL LINES",
           [&](int64_t x, int64_t yy, int64_t rw, int64_t rh) {
               for (int64_t i = 0; i < rw; i += 2)
                   fill(x + i, yy, 1, rh);
           });
    swatch("1 PX HORIZONTAL LINES",
           [&](int64_t x, int64_t yy, int64_t rw, int64_t rh) {
               for (int64_t j = 0; j < rh; j += 2)
                   fill(x, yy + j, rw, 1);
           });
    swatch("ISOLATED DOTS - 1PX 2PX 2X2 3X3 - MIN STABLE DOT",
           [&](int64_t x, int64_t yy, int64_t rw, int64_t rh) {
               const struct { const char* t; int cw, ch; } z[] = {
                   {"1PX", 1, 1}, {"2PX", 2, 1}, {"2X2", 2, 2}, {"3X3", 3, 3}};
               for (int s = 0; s < 4; ++s) {
                   const int64_t zx = x + rw * s / 4;
                   const int64_t zw = rw / 4;
                   tile::drawText(z[s].t, zx + 8, yy, 6, ink);
                   if (s > 0) fill(x + rw * s / 4 - 1, yy, 1, rh); // divider
                   for (int64_t j = 70; j < rh; j += 40)
                       for (int64_t i = 12; i < zw - 6; i += 40)
                           fill(zx + i, yy + j, z[s].cw, z[s].ch);
               }
           });
    swatch("SOLID BLACK - FUSER AND TONER UNIFORMITY",
           [&](int64_t x, int64_t yy, int64_t rw, int64_t rh) {
               fill(x, yy, rw, rh);
           });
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
        // 21-step tone wedge: horizontal bands 0%..100% coverage, each
        // labeled with its intended coverage in a white strip so you can
        // read where the print crushes and build the transfer curve.
        // Screened with the chosen screen (use the one you'll work in).
        const int steps = 21;
        const int64_t W = lo.sheetPxW, H = lo.sheetPxH;
        const int64_t labelW = 460;   // white label column, ~19mm
        screen::PlaneScreener sc(W, H, a.sp, bits, a.threads);
        std::vector<uint8_t> row(static_cast<size_t>(W));
        for (int64_t y = 0; y < H; ++y) {
            const int step = std::min<int>(
                steps - 1, static_cast<int>(y * steps / H));
            const double coverage = step / static_cast<double>(steps - 1);
            const uint8_t g = static_cast<uint8_t>(
                std::pow(1.0 - coverage, 1.0 / a.gs.gamma) * 255.0 + 0.5);
            // Label strip stays paper-white (coverage 0 -> no ink).
            for (int64_t x = 0; x < W; ++x)
                row[static_cast<size_t>(x)] = x < labelW ? 255 : g;
            sc.pushRows(row.data(), 1);
        }
        // Black "NN%" label in each band's white strip.
        auto ink = [&bits, W, H](int64_t x, int64_t y) {
            if (x >= 0 && y >= 0 && x < W && y < H) bits.setInk(x, y);
        };
        for (int s = 0; s < steps; ++s) {
            const int64_t bandTop = s * H / steps;
            const int pct = static_cast<int>(std::lround(
                s / static_cast<double>(steps - 1) * 100.0));
            tile::drawText((std::to_string(pct) + "%").c_str(), 40,
                           bandTop + (H / steps) / 2 - 35, 10, ink);
        }
    } else {
        throw std::runtime_error("unknown target: " + a.target +
                                 " (pixelgrid|wedge)");
    }

    PdfWriter pdf(a.output);
    PdfImagePage page;
    page.pageWmm = lo.paperWmm;
    page.pageHmm = lo.paperHmm;
    page.imgXmm = lo.contentOriginXmm;
    page.imgYmm = lo.contentOriginYmm;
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

int runListPrinters() {
    const std::vector<PrinterInfo> ps = listPrinters();
    if (ps.empty()) {
        std::fprintf(stderr, "no printers found\n");
        return 1;
    }
    for (const PrinterInfo& p : ps)
        std::fprintf(stdout, "%s%-28s  %s\n", p.isDefault ? "* " : "  ",
                     p.name.c_str(), p.state.c_str());
    return 0;
}

int runPrintCaps(const std::string& queue) {
    const PrinterCaps caps = queryPrinterCaps(queue);
    if (caps.options.empty()) {
        std::fprintf(stderr, "no options for '%s' (unknown queue?)\n",
                     queue.c_str());
        return 1;
    }
    std::fprintf(stdout, "%s controllable options:\n", queue.c_str());
    for (const PrintOption& o : caps.options) {
        std::fprintf(stdout, "  %-16s (%s):", o.key.c_str(), o.label.c_str());
        for (const std::string& c : o.choices)
            std::fprintf(stdout, " %s%s", c == o.dflt ? "*" : "", c.c_str());
        std::fprintf(stdout, "\n");
    }
    return 0;
}

int main(int argc, char** argv) {
    try {
        Args a = parseArgs(argc, argv);
        if (a.listPrinters) return runListPrinters();
        if (!a.listCapsQueue.empty()) return runPrintCaps(a.listCapsQueue);
        if (!a.target.empty()) return runTarget(a);
        if (a.input.empty())
            throw std::runtime_error("an input image is required");
        return runPoster(a);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n\n%s", e.what(), kUsage);
        return 1;
    }
}
