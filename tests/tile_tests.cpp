// TileRIP correctness tests: layout properties (tiles cover the plane
// exactly, overlap zones are shared plane pixels), resampler determinism
// and tone preservation, screener tone accuracy, sheet extraction with
// marks, and a PDF structural smoke test.
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "core/color.h"
#include "io/pdf_io.h"
#include "io/resample_reader.h"
#include "screen/gray_space.h"
#include "screen/plane_writer.h"
#include "screen/screen.h"
#include "screen/tone.h"
#include "tile/layout.h"
#include "tile/marks.h"
#include "tile/sheet_raster.h"

using namespace grain;
using namespace grain::tile;
using namespace grain::screen;

namespace {

int failures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);      \
            ++failures;                                                      \
        }                                                                    \
    } while (0)

#define CHECK_NEAR(a, b, tol)                                                \
    do {                                                                     \
        const double va = (a), vb = (b);                                     \
        if (std::abs(va - vb) > (tol)) {                                     \
            std::printf("FAIL %s:%d: %s=%.6f vs %s=%.6f\n", __FILE__,        \
                        __LINE__, #a, va, #b, vb);                           \
            ++failures;                                                      \
        }                                                                    \
    } while (0)

PosterSpec basicSpec() {
    PosterSpec s;
    s.mode = SizeMode::Grid;
    s.gridCols = 2;
    s.gridRows = 3;
    s.overlap = 10;
    s.dpi = 600;
    return s;
}

void testLayoutCoverage() {
    const PosterLayout lo = solveLayout(basicSpec(), 4000, 6000);
    CHECK(lo.cols == 2 && lo.rows == 3);
    CHECK(lo.sheets.size() == 6);
    // Tiles cover the plane exactly.
    const int64_t sx = lo.sheetPxW - lo.overlapPx;
    const int64_t sy = lo.sheetPxH - lo.overlapPx;
    CHECK(lo.planeW == sx * (lo.cols - 1) + lo.sheetPxW);
    CHECK(lo.planeH == sy * (lo.rows - 1) + lo.sheetPxH);
    for (const SheetTile& t : lo.sheets) {
        CHECK(t.plane.x == t.col * sx);
        CHECK(t.plane.y == t.row * sy);
        CHECK(t.plane.w == lo.sheetPxW && t.plane.h == lo.sheetPxH);
        CHECK(t.plane.right() <= lo.planeW && t.plane.bottom() <= lo.planeH);
    }
    // Adjacent sheets share exactly overlapPx columns of the same plane px.
    const SheetTile& a = lo.at(0, 0);
    const SheetTile& b = lo.at(0, 1);
    CHECK(a.plane.right() - b.plane.x == lo.overlapPx);
    CHECK(a.ovRight == lo.overlapPx && b.ovLeft == lo.overlapPx);
    CHECK(a.ovLeft == 0 && b.ovRight == 0); // poster borders
    // Artwork centered and inside the plane.
    CHECK(lo.artRect.x >= 0 && lo.artRect.y >= 0);
    CHECK(lo.artRect.right() <= lo.planeW);
    CHECK(lo.artRect.bottom() <= lo.planeH);
    CHECK(std::abs((lo.planeW - lo.artRect.right()) - lo.artRect.x) <= 1);
    // Aspect preserved within a pixel of rounding.
    const double srcAspect = 4000.0 / 6000.0;
    const double artAspect = static_cast<double>(lo.artRect.w) /
                             static_cast<double>(lo.artRect.h);
    CHECK_NEAR(srcAspect, artAspect, 0.01);
}

void testLayoutModes() {
    // Size mode covers the requested size.
    PosterSpec s = basicSpec();
    s.mode = SizeMode::Size;
    s.targetW = 400;
    s.targetH = 850;
    const PosterLayout lo = solveLayout(s, 4000, 8500);
    CHECK(lo.assembledWmm + 1e-6 >= 400.0);
    CHECK(lo.assembledHmm + 1e-6 >= 850.0);
    // And not by more than one sheet stride.
    CHECK(lo.assembledWmm - 400.0 <
          pxToMm(static_cast<double>(lo.sheetPxW), lo.dpi));

    // Scale mode: artwork is exactly src * scale.
    PosterSpec sc = basicSpec();
    sc.mode = SizeMode::Scale;
    sc.scale = 2.0;
    const PosterLayout lo2 = solveLayout(sc, 3000, 2000);
    CHECK(lo2.artRect.w == 6000 && lo2.artRect.h == 4000);

    // Grid -> size round trip: solving Size with the grid's assembled size
    // reproduces the grid.
    const PosterLayout g = solveLayout(basicSpec(), 4000, 6000);
    PosterSpec rt = basicSpec();
    rt.mode = SizeMode::Size;
    rt.targetW = g.assembledWmm - 1.0;
    rt.targetH = g.assembledHmm - 1.0;
    const PosterLayout lo3 = solveLayout(rt, 4000, 6000);
    CHECK(lo3.cols == g.cols && lo3.rows == g.rows);

    // 1x1 grid and zero overlap are valid.
    PosterSpec one = basicSpec();
    one.gridCols = one.gridRows = 1;
    one.overlap = 0;
    const PosterLayout lo4 = solveLayout(one, 1000, 1000);
    CHECK(lo4.sheets.size() == 1);
    CHECK(lo4.planeW == lo4.sheetPxW);
}

void testOrdering() {
    PosterSpec s = basicSpec();
    s.order = SheetOrder::Serpentine;
    const PosterLayout lo = solveLayout(s, 4000, 6000);
    // Page order is a permutation.
    std::vector<bool> seen(lo.sheets.size(), false);
    for (size_t i = 0; i < lo.sheets.size(); ++i) {
        CHECK(lo.sheets[i].pageIndex == static_cast<int>(i));
        CHECK(!seen[static_cast<size_t>(lo.sheets[i].row * lo.cols +
                                        lo.sheets[i].col)]);
        seen[static_cast<size_t>(lo.sheets[i].row * lo.cols +
                                 lo.sheets[i].col)] = true;
    }
    // Serpentine: row 0 left-to-right, row 1 right-to-left.
    CHECK(lo.sheets[0].row == 0 && lo.sheets[0].col == 0);
    CHECK(lo.sheets[1].row == 0 && lo.sheets[1].col == 1);
    CHECK(lo.sheets[2].row == 1 && lo.sheets[2].col == 1);
    CHECK(lo.sheets[3].row == 1 && lo.sheets[3].col == 0);
}

// Synthetic reader: constant value, or a gradient.
class SynthReader : public ImageReader {
public:
    SynthReader(int64_t w, int64_t h, int ch, bool gradient)
        : gradient_(gradient) {
        info_.width = w;
        info_.height = h;
        info_.channels = ch;
        info_.bitDepth = 8;
    }
    const ImageInfo& info() const override { return info_; }
    void readRows(int count, float* dst) override {
        for (int r = 0; r < count; ++r, ++y_) {
            for (int64_t x = 0; x < info_.width; ++x)
                for (int c = 0; c < info_.channels; ++c)
                    dst[(static_cast<size_t>(r) * info_.width + x) *
                            info_.channels +
                        c] = gradient_
                                 ? static_cast<float>(x) /
                                       static_cast<float>(info_.width - 1)
                                 : 0.5f;
        }
    }

private:
    ImageInfo info_;
    bool gradient_;
    int64_t y_ = 0;
};

void testResampler() {
    // Constant image stays constant under upsampling (kernel normalized).
    {
        auto rd = std::make_unique<SynthReader>(100, 80, 3, false);
        ResampleReader rr(std::move(rd), 250, 200);
        std::vector<float> row(250 * 3);
        for (int y = 0; y < 200; ++y) {
            rr.readRows(1, row.data());
            for (float v : row) CHECK_NEAR(v, 0.5, 1e-4);
        }
    }
    // Identity scale is exact.
    {
        auto rd = std::make_unique<SynthReader>(64, 32, 1, true);
        ResampleReader rr(std::move(rd), 64, 32);
        std::vector<float> row(64);
        rr.readRows(1, row.data());
        for (int x = 0; x < 64; ++x)
            CHECK_NEAR(row[static_cast<size_t>(x)],
                       static_cast<double>(x) / 63.0, 1e-4);
    }
    // Downscale of a constant stays constant.
    {
        auto rd = std::make_unique<SynthReader>(400, 300, 1, false);
        ResampleReader rr(std::move(rd), 97, 71);
        std::vector<float> row(97);
        for (int y = 0; y < 71; ++y) {
            rr.readRows(1, row.data());
            for (float v : row) CHECK_NEAR(v, 0.5, 1e-4);
        }
    }
}

void testScreenTone() {
    // Plane rows are 8-bit working gray (gamma 2.2): each screen must
    // reproduce mean coverage 1 - (v/255)^2.2 over a flat field (ED
    // tightly; masks within a couple of percent).
    const int64_t W = 512, H = 512;
    const uint8_t grays[] = {38, 128, 217};
    // Plane sizes scale with each screen's feature size: pink/brown carry
    // structure up to 256px, so their mean-coverage estimate needs many
    // more independent patches to converge.
    const struct {
        ScreenType type;
        int64_t size;
        double tol;
    } cases[] = {
        {ScreenType::BlueNoise, 512, 0.02},
        {ScreenType::ClusteredDot, 512, 0.03},
        {ScreenType::ErrorDiffusion, 512, 0.005},
        {ScreenType::WhiteNoise, 512, 0.02},
        {ScreenType::ValueNoise, 512, 0.03},
        {ScreenType::PinkNoise, 1536, 0.04},
        {ScreenType::BrownNoise, 2560, 0.05},
    };
    // Blue-mixed pink: the blend + CDF must also hold tone.
    {
        ScreenParams p;
        p.type = ScreenType::PinkNoise;
        p.blueMix = 0.5f;
        p.dpi = 600;
        BitPlane bp;
        PlaneScreener sc(1024, 1024, p, bp);
        std::vector<uint8_t> row(1024, 128);
        for (int64_t y = 0; y < 1024; ++y) sc.pushRows(row.data(), 1);
        int64_t ink = 0;
        for (int64_t y = 0; y < 1024; ++y)
            for (int64_t x = 0; x < 1024; ++x)
                if (bp.ink(x, y)) ++ink;
        CHECK_NEAR(static_cast<double>(ink) / (1024.0 * 1024.0),
                   1.0 - std::pow(128 / 255.0, 2.2), 0.03);
    }
    for (const auto& tc : cases) {
        for (uint8_t g : grays) {
            ScreenParams p;
            p.type = tc.type;
            p.dpi = 600;
            BitPlane bp;
            PlaneScreener sc(tc.size, tc.size, p, bp);
            std::vector<uint8_t> row(static_cast<size_t>(tc.size), g);
            for (int64_t y = 0; y < tc.size; ++y) sc.pushRows(row.data(), 1);
            int64_t ink = 0;
            for (int64_t y = 0; y < tc.size; ++y)
                for (int64_t x = 0; x < tc.size; ++x)
                    if (bp.ink(x, y)) ++ink;
            const double got = static_cast<double>(ink) /
                               static_cast<double>(tc.size * tc.size);
            const double want = 1.0 - std::pow(g / 255.0, 2.2);
            CHECK_NEAR(got, want, tc.tol);
        }
    }
    // Dot size keeps tone and enforces the cluster guarantee.
    {
        const int dot = 2;
        for (ScreenType ty :
             {ScreenType::BlueNoise, ScreenType::ErrorDiffusion}) {
            ScreenParams p;
            p.type = ty;
            p.dotSize = dot;
            BitPlane bp;
            PlaneScreener sc(W, H, p, bp);
            std::vector<uint8_t> row(static_cast<size_t>(W), 128);
            for (int64_t y = 0; y < H; ++y) sc.pushRows(row.data(), 1);
            int64_t ink = 0;
            for (int64_t y = 0; y < H; ++y)
                for (int64_t x = 0; x < W; ++x)
                    if (bp.ink(x, y)) ++ink;
            const double got =
                static_cast<double>(ink) / static_cast<double>(W * H);
            CHECK_NEAR(got, 1.0 - std::pow(128 / 255.0, 2.2), 0.03);
            // Flat field: every dot x dot cell is uniform ink or paper.
            for (int64_t y = 0; y + dot <= H; y += dot)
                for (int64_t x = 0; x + dot <= W; x += dot) {
                    const bool v = bp.ink(x, y);
                    CHECK(bp.ink(x + 1, y) == v);
                    CHECK(bp.ink(x, y + 1) == v);
                    CHECK(bp.ink(x + 1, y + 1) == v);
                }
        }
    }

    // Threshold mode: pure black and pure white are exact.
    {
        ScreenParams p;
        p.type = ScreenType::Threshold;
        BitPlane bp;
        PlaneScreener sc(16, 2, p, bp);
        std::vector<uint8_t> black(16, 0), white(16, 255);
        sc.pushRows(black.data(), 1);
        sc.pushRows(white.data(), 1);
        for (int64_t x = 0; x < 16; ++x) {
            CHECK(bp.ink(x, 0));
            CHECK(!bp.ink(x, 1));
        }
    }
    // Highlight cutoff kills near-white coverage entirely.
    {
        ScreenParams p;
        p.type = ScreenType::BlueNoise;
        p.highlightCutoff = 0.10f;
        BitPlane bp;
        PlaneScreener sc(256, 256, p, bp);
        std::vector<uint8_t> row(256, 250); // coverage ~0.04 -> cut to 0
        for (int64_t y = 0; y < 256; ++y) sc.pushRows(row.data(), 1);
        int64_t ink = 0;
        for (int64_t y = 0; y < 256; ++y)
            for (int64_t x = 0; x < 256; ++x)
                if (bp.ink(x, y)) ++ink;
        CHECK(ink == 0);
    }
}

void testToneLut() {
    // Identity params = the plain 16 -> 8 quantize.
    const std::vector<uint8_t> id = buildToneLut(ToneParams{});
    CHECK(id.size() == 65536);
    CHECK(id[0] == 0 && id[65535] == 255);
    for (int i = 0; i < 65536; i += 257)
        CHECK(id[static_cast<size_t>(i)] ==
              static_cast<uint8_t>(i / 65535.0f * 255.0f + 0.5f));

    // Levels: raising the input black point crushes shadows to 0 and the
    // mapping stays monotone.
    ToneParams t;
    t.levels.inBlack = 0.25f;
    const std::vector<uint8_t> lut = buildToneLut(t);
    CHECK(lut[16000] == 0); // 16000/65535 ~ 0.244 < inBlack
    for (int i = 1; i < 65536; ++i)
        CHECK(lut[static_cast<size_t>(i)] >= lut[static_cast<size_t>(i) - 1]);

    // Curve: an s-point below the diagonal darkens mids.
    ToneParams tc;
    tc.curve = Curve({{0.0f, 0.0f}, {0.5f, 0.4f}, {1.0f, 1.0f}});
    const std::vector<uint8_t> clut = buildToneLut(tc);
    CHECK(clut[32768] < id[32768]);
    CHECK(clut[0] == 0 && clut[65535] == 255);
}

void testGraySpace() {
    // Untagged RGB is assumed sRGB and converted to gray gamma 2.2:
    // endpoints exact, neutral axis close to the input value (the sRGB
    // tone curve is near gamma 2.2), and monotone.
    GraySpace gs;
    GrayConverter conv({}, 3, gs);
    float prev = -1.0f;
    for (int i = 0; i <= 20; ++i) {
        const float v = i / 20.0f;
        const float rgb[3] = {v, v, v};
        float g = -1.0f;
        conv.toGray(rgb, &g, 1);
        CHECK(g > prev);
        prev = g;
        CHECK_NEAR(g, v, 0.035);
    }
    float black[3] = {0, 0, 0}, white[3] = {1, 1, 1}, g = -1;
    conv.toGray(black, &g, 1);
    CHECK_NEAR(g, 0.0, 0.005);
    conv.toGray(white, &g, 1);
    CHECK_NEAR(g, 1.0, 0.005);

    // Untagged single-channel input passes through as working gray.
    GrayConverter grayConv({}, 1, gs);
    const float in = 0.37f;
    float out = 0.0f;
    grayConv.toGray(&in, &out, 1);
    CHECK_NEAR(out, 0.37, 1e-6);

    // GrayReader adapts a reader to 1 channel with identical dims.
    auto rd = std::make_unique<SynthReader>(64, 8, 3, true);
    GrayReader gr(std::move(rd), gs);
    CHECK(gr.info().channels == 1);
    CHECK(gr.info().width == 64 && gr.info().height == 8);
    std::vector<float> row(64);
    gr.readRows(1, row.data());
    for (int x = 1; x < 64; ++x)
        CHECK(row[static_cast<size_t>(x)] >= row[static_cast<size_t>(x) - 1]);
}

void testBlueNoiseMask() {
    const std::vector<float>& m = blueNoiseMask();
    CHECK(m.size() == static_cast<size_t>(kBlueNoiseSize * kBlueNoiseSize));
    // All thresholds distinct ranks in (0,1).
    std::vector<float> sorted = m;
    std::sort(sorted.begin(), sorted.end());
    CHECK(sorted.front() > 0.0f && sorted.back() < 1.0f);
    for (size_t i = 1; i < sorted.size(); ++i) CHECK(sorted[i] > sorted[i - 1]);
    // Deterministic across calls.
    CHECK(&blueNoiseMask() == &m);
}

void testMaskSeeds() {
    // Blue noise: same seed is the identical cached mask, different seed
    // differs.
    {
        const auto a = blueNoiseMask(7u);
        const auto b = blueNoiseMask(7u);
        CHECK(a.get() == b.get());
        const auto c = blueNoiseMask(8u);
        CHECK(a.get() != c.get());
    }
    // Procedural noises: screening a plane twice with the same seed is
    // bit-identical; a different seed produces different dots; and no
    // 256px repetition (the old tiled masks repeated at 256): compare a
    // row against itself shifted by 256 in a flat field.
    for (ScreenType t : {ScreenType::WhiteNoise, ScreenType::PinkNoise,
                         ScreenType::BrownNoise, ScreenType::ValueNoise}) {
        // Window must comfortably hold many of the largest features
        // (256px for brown/pink), or a flat field is one solid state and
        // the repeat check is vacuous.
        const int64_t W = 4096, H = t == ScreenType::BrownNoise ||
                                              t == ScreenType::PinkNoise
                                          ? 768
                                          : 128;
        std::vector<uint8_t> row(static_cast<size_t>(W), 128);
        ScreenParams p;
        p.type = t;
        p.seed = 7;
        BitPlane a, b, c;
        {
            PlaneScreener sc(W, H, p, a);
            for (int64_t y = 0; y < H; ++y) sc.pushRows(row.data(), 1);
        }
        {
            PlaneScreener sc(W, H, p, b);
            for (int64_t y = 0; y < H; ++y) sc.pushRows(row.data(), 1);
        }
        CHECK(a.bits == b.bits);
        p.seed = 8;
        {
            PlaneScreener sc(W, H, p, c);
            for (int64_t y = 0; y < H; ++y) sc.pushRows(row.data(), 1);
        }
        CHECK(a.bits != c.bits);
        // Both states must be present, or the check below proves nothing.
        int64_t ink = 0;
        for (int64_t y = 0; y < H; ++y)
            for (int64_t x = 0; x < W; ++x)
                if (a.ink(x, y)) ++ink;
        CHECK(ink > 0 && ink < W * H);
        // A tiled mask repeats EXACTLY at its period (the old 256px tile
        // matched 100.0%); unbounded noise cannot.
        int64_t repeatMatches = 0, total = 0;
        for (int64_t y = 0; y < H; ++y)
            for (int64_t x = 0; x + 256 < W; ++x, ++total)
                if (a.ink(x, y) == a.ink(x + 256, y)) ++repeatMatches;
        CHECK(repeatMatches < total);
    }
}

void testPlaneWriterAndSeams() {
    // Render a gradient artwork into a 2x1 plane, screen it, extract the
    // two sheets: their overlap zones must be bit-identical.
    PosterSpec s = basicSpec();
    s.gridCols = 2;
    s.gridRows = 1;
    s.dpi = 150; // keep the test small
    const PosterLayout lo = solveLayout(s, 800, 600);

    ScreenParams p;
    p.type = ScreenType::BlueNoise;
    p.dpi = lo.dpi;
    BitPlane plane;
    PlaneScreener sc(lo.planeW, lo.planeH, p, plane);
    PlaneWriter pw(
        lo.planeW, lo.planeH, lo.artRect, {},
        [&sc](const uint8_t* rows, int64_t n) { sc.pushRows(rows, n); });
    std::vector<float> art(static_cast<size_t>(lo.artRect.w));
    for (int64_t y = 0; y < lo.artRect.h; ++y) {
        for (int64_t x = 0; x < lo.artRect.w; ++x)
            art[static_cast<size_t>(x)] =
                static_cast<float>(x) / static_cast<float>(lo.artRect.w - 1);
        pw.writeRows(1, art.data());
    }
    pw.finish();
    CHECK(sc.rowsPushed() == lo.planeH);

    MarkOptions noMarks;
    noMarks.trim = noMarks.reg = noMarks.label = false;
    BitPlane sa, sb;
    extractSheetBits(plane, lo, lo.at(0, 0), noMarks, sa);
    extractSheetBits(plane, lo, lo.at(0, 1), noMarks, sb);
    // Sheet A's rightmost overlap columns == sheet B's leftmost.
    for (int64_t y = 0; y < lo.sheetPxH; ++y)
        for (int64_t x = 0; x < lo.overlapPx; ++x)
            CHECK(sa.ink(lo.sheetPxW - lo.overlapPx + x, y) ==
                  sb.ink(x, y));
}

void testMarks() {
    // Text renders some ink and respects measurement.
    int64_t drawn = 0;
    const auto counter = [&drawn](int64_t, int64_t) { ++drawn; };
    const int64_t w = drawText("R2C1 3/6", 0, 0, 4, counter);
    CHECK(w == 6LL * 4 * 8);
    CHECK(drawn > 100);

    // Marks land only in the expected zones (cut line on the left flap).
    PosterSpec s = basicSpec();
    s.dpi = 300;
    const PosterLayout lo = solveLayout(s, 4000, 6000);
    const SheetTile& t = lo.at(1, 1); // interior-ish: left+top flaps
    MarkOptions opt;
    opt.totalPages = 6;
    int64_t minX = 1 << 30;
    bool sawCutColumn = false;
    const int64_t cutX = t.ovLeft / 2;
    const auto probe = [&](int64_t x, int64_t y) {
        if (x >= 0 && y >= 0 && x < lo.sheetPxW && y < lo.sheetPxH) {
            minX = std::min(minX, x);
            if (std::abs(x - cutX) <= 2) sawCutColumn = true;
        }
    };
    drawSheetMarks(lo, t, opt, probe);
    CHECK(sawCutColumn);
    CHECK(minX >= 0);
}

void testPdfSmoke() {
    const std::string path = "/tmp/tile_tests_smoke.pdf";
    {
        PdfWriter pdf(path);
        BitPlane bp;
        bp.reset(64, 64);
        for (int64_t i = 0; i < 64; ++i) bp.setInk(i, i);
        PdfImagePage page;
        page.pageWmm = 210;
        page.pageHmm = 297;
        page.imgXmm = page.imgYmm = 5;
        page.imgWmm = page.imgHmm = 50;
        page.data = bp.bits.data();
        page.w = bp.w;
        page.h = bp.h;
        page.strideBytes = bp.stride;
        page.bitsPerComponent = 1;
        pdf.addImagePage(page);
        pdf.addImagePage(page); // two pages
        pdf.finish();
    }
    std::ifstream f(path, std::ios::binary);
    CHECK(f.good());
    std::string content((std::istreambuf_iterator<char>(f)),
                        std::istreambuf_iterator<char>());
    CHECK(content.rfind("%PDF-1.4", 0) == 0);
    CHECK(content.find("%%EOF") != std::string::npos);
    CHECK(content.find("/Type /Catalog") != std::string::npos);
    CHECK(content.find("/Count 2") != std::string::npos);
    CHECK(content.find("/Decode [1 0]") != std::string::npos);
    std::remove(path.c_str());
}

void testMarginsInsetImageNotSheets() {
    // The core fix: user margins must NOT change the tiling. A grid
    // layout keeps identical sheet count, sheet size, and poster size
    // whether or not margins are set; only the artwork rect moves.
    PosterSpec bare = basicSpec();
    const PosterLayout a = solveLayout(bare, 4000, 6000);

    PosterSpec m = basicSpec();
    m.marginLeft = 5;
    m.marginRight = 10;
    m.marginTop = 2;
    m.marginBottom = 20;
    const PosterLayout b = solveLayout(m, 4000, 6000);

    CHECK(a.cols == b.cols && a.rows == b.rows);
    CHECK(a.sheetPxW == b.sheetPxW && a.sheetPxH == b.sheetPxH);
    CHECK(a.planeW == b.planeW && a.planeH == b.planeH);
    // Sheet printable size is paper minus the hardware border only.
    CHECK_NEAR(pxToMm(b.sheetPxW, b.dpi), 210.0 - 2 * 4.23, 0.05);
    CHECK_NEAR(pxToMm(b.sheetPxH, b.dpi), 297.0 - 2 * 4.23, 0.05);
    // Content always begins at the hardware margin — user margins are
    // inside the plane, not on the page origin.
    CHECK_NEAR(b.contentOriginXmm, 4.23, 1e-9);
    CHECK_NEAR(b.contentOriginYmm, 4.23, 1e-9);

    // The image is inset by the per-edge margins and stays inside them.
    const int64_t mL = std::llround(mmToPx(5, b.dpi));
    const int64_t mT = std::llround(mmToPx(2, b.dpi));
    const int64_t mR = std::llround(mmToPx(10, b.dpi));
    const int64_t mB = std::llround(mmToPx(20, b.dpi));
    CHECK(b.artRect.x >= mL);
    CHECK(b.artRect.y >= mT);
    CHECK(b.artRect.right() <= b.planeW - mR);
    CHECK(b.artRect.bottom() <= b.planeH - mB);
    // Asymmetric margins push the art off-center vs. the bare layout.
    CHECK(b.artRect.x != a.artRect.x || b.artRect.y != a.artRect.y);
}

void testLayoutErrors() {
    PosterSpec s = basicSpec();
    s.overlap = 500; // bigger than the sheet
    bool threw = false;
    try {
        solveLayout(s, 100, 100);
    } catch (const std::exception&) {
        threw = true;
    }
    CHECK(threw);

    PosterSpec s2 = basicSpec();
    s2.gridCols = 0;
    threw = false;
    try {
        solveLayout(s2, 100, 100);
    } catch (const std::exception&) {
        threw = true;
    }
    CHECK(threw);
}

} // namespace

int main() {
    testLayoutCoverage();
    testLayoutModes();
    testOrdering();
    testResampler();
    testScreenTone();
    testToneLut();
    testGraySpace();
    testBlueNoiseMask();
    testMaskSeeds();
    testPlaneWriterAndSeams();
    testMarks();
    testPdfSmoke();
    testMarginsInsetImageNotSheets();
    testLayoutErrors();
    if (failures == 0) std::printf("tile_tests: all passed\n");
    return failures == 0 ? 0 : 1;
}
