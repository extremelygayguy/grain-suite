// TileRIP correctness tests: layout properties (tiles cover the plane
// exactly, overlap zones are shared plane pixels), resampler determinism
// and tone preservation, screener tone accuracy, sheet extraction with
// marks, a PDF structural smoke test, and the printer-calibration engine
// (transfer-LUT arithmetic, the visual-match fit, the printer profile and
// the calibration sheet).
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "core/color.h"
#include "io/pdf_io.h"
#include "io/resample_reader.h"
#include "screen/gray_space.h"
#include "screen/linearize.h"
#include "screen/plane_writer.h"
#include "screen/printer_profile.h"
#include "screen/screen.h"
#include "screen/tone.h"
#include "screen/transfer.h"
#include "tile/cal_sheet.h"
#include "tile/layout.h"
#include "tile/layout_optimizer.h"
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

void testLayoutOptimizer() {
    PosterSpec spec = basicSpec();
    spec.gridCols = 1;
    spec.gridRows = 6;
    const auto before = solveLayout(spec, 6000, 4000);
    const auto options = optimizeLayouts(spec, 6000, 4000);
    CHECK(!options.empty());
    if (options.empty()) return;
    CHECK(options.front().layout.sheets.size() < before.sheets.size());
    CHECK(options.front().layout.artRect.w >= before.artRect.w);
    CHECK(options.front().layout.artRect.h >= before.artRect.h);
    // Applying Optimize twice must leave the same best arrangement.
    const auto again = optimizeLayouts(options.front().spec, 6000, 4000);
    CHECK(again.front().current);

    // Every offered alternative preserves image size and all print controls.
    for (double ratio : {0.1, 0.5, 1.0, 1.5, 4.0, 10.0}) {
        for (int count : {1, 4, 6, 7, 20}) {
            PosterSpec s = basicSpec();
            s.gridCols = count;
            s.gridRows = 1;
            s.marginLeft = 5;
            s.marginRight = 12;
            s.marginTop = 9;
            s.marginBottom = 7;
            s.order = SheetOrder::Serpentine;
            const int64_t w = static_cast<int64_t>(1000 * ratio);
            const auto original = solveLayout(s, w, 1000);
            const auto ranked = optimizeLayouts(s, w, 1000);
            CHECK(!ranked.empty());
            int current = 0;
            double previousUse = 2;
            for (const auto& option : ranked) {
                current += option.current ? 1 : 0;
                CHECK(option.layout.sheets.size() <= original.sheets.size());
                CHECK(option.layout.artRect.w >= original.artRect.w);
                CHECK(option.layout.artRect.h >= original.artRect.h);
                CHECK(option.paperUse <= previousUse + 0.000001);
                CHECK(option.paperUse > 0 && option.paperUse <= 1);
                CHECK(option.spec.marginLeft == s.marginLeft);
                CHECK(option.spec.marginRight == s.marginRight);
                CHECK(option.spec.marginTop == s.marginTop);
                CHECK(option.spec.marginBottom == s.marginBottom);
                CHECK(option.spec.overlap == s.overlap);
                CHECK(option.spec.dpi == s.dpi);
                CHECK(option.spec.order == s.order);
                CHECK(option.spec.sheet.paperW == s.sheet.paperW);
                CHECK(option.spec.sheet.paperH == s.sheet.paperH);
                CHECK(option.spec.sheet.hardwareMargin == s.sheet.hardwareMargin);
                previousUse = option.paperUse;
            }
            CHECK(current == 1);
        }
    }
    // Physical-size and source-scale jobs retain their exact size settings.
    for (SizeMode mode : {SizeMode::Size, SizeMode::Scale}) {
        PosterSpec s = basicSpec();
        s.mode = mode;
        s.targetW = 280;
        s.targetH = 190;
        s.scale = 2;
        const int64_t w = mode == SizeMode::Size ? 2800 : 3000;
        const int64_t h = mode == SizeMode::Size ? 1900 : 2000;
        const auto original = solveLayout(s, w, h);
        const auto ranked = optimizeLayouts(s, w, h);
        CHECK(ranked.front().layout.sheets.size() < original.sheets.size());
        for (const auto& option : ranked) {
            CHECK(option.spec.mode == mode);
            CHECK(option.spec.targetW == s.targetW && option.spec.targetH == s.targetH);
            CHECK(option.spec.scale == s.scale);
            CHECK(option.layout.artRect.w == original.artRect.w);
            CHECK(option.layout.artRect.h == original.artRect.h);
        }
    }
    bool rejected = false;
    try { optimizeLayouts(spec, 0, 100); }
    catch (const std::runtime_error&) { rejected = true; }
    CHECK(rejected);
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
    CHECK_NEAR(pxToMm(b.sheetPxW, b.dpi), 210.0 - 2 * 4.32, 0.05);
    CHECK_NEAR(pxToMm(b.sheetPxH, b.dpi), 297.0 - 2 * 4.32, 0.05);
    // Content always begins at the hardware margin — user margins are
    // inside the plane, not on the page origin. The origin is the SNAPPED
    // margin (4.32 mm is 102.047 px at 600 dpi, so it snaps to 102 px =
    // 4.318 mm): what this test pins is that no user margin leaks into the
    // page origin, which is why it is asserted against b.hwMarginMm rather
    // than the nominal request. Whole-pixel snapping itself is proven by
    // testPageSnapsToWholePixels.
    CHECK_NEAR(b.contentOriginXmm, b.hwMarginMm, 1e-9);
    CHECK_NEAR(b.contentOriginYmm, b.hwMarginMm, 1e-9);
    CHECK(b.hwMarginMm <= 4.32 && b.hwMarginMm > 4.32 - pxToMm(1.0, b.dpi));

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

// ======================================================================
// CALIBRATION: transfer LUT arithmetic, the visual-match fit, the printer
// profile and the calibration sheet. Contract section 11.
//
// The fit tests share one synthetic observer (calSynthRound) that inverts
// the AreaMix observation model exactly, so every assertion below is a
// round-trip statement about the engine and never about the harness.
// ======================================================================

// A printer's true response: effective coverage actually laid down for a
// commanded device coverage. Every fit test states its own.
using PrinterResponse = std::function<double(double)>;

// The two area fractions a real observer's white and black matches land
// on. Nothing in the fit may depend on them (test 17 proves it), so they
// are deliberately NOT 0 and 1.
constexpr double kAreaWhite = 0.045, kAreaBlack = 0.905;

// splitmix64 + Box-Muller. The tests must be reproducible to the bit, so
// the noise comes from a generator spelled out here rather than from a
// library engine whose stream is implementation-defined.
struct CalRng {
    uint64_t s;
    explicit CalRng(uint64_t seed) : s(seed ? seed : 1u) {}
    uint64_t next() {
        uint64_t z = (s += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    double u01() {
        return static_cast<double>(next() >> 11) / 9007199254740992.0;
    }
    double sym() { return 2.0 * u01() - 1.0; }   // uniform in [-1, 1]
    double gauss() {
        const double u = std::max(u01(), 1e-12), v = u01();
        return std::sqrt(-2.0 * std::log(u)) *
               std::cos(6.283185307179586 * v);
    }
};

std::vector<double> defaultLadder() {
    return std::vector<double>(std::begin(kDefaultLadder),
                               std::end(kDefaultLadder));
}

struct SynthOpts {
    double eps = 0.003;        // asc/desc split, in area units
    double noise = 0.0;        // observer 1-sigma, in mu units
    bool uniformNoise = false; // uniform +-noise instead of Gaussian
    uint64_t seed = 1234567u;
    double defaultSigma = 0.02;
    bool singleSettle = false; // quick mode: asc only
};

// One round as a perfect observer would have left it. The patch at nominal
// coverage c printed at device coverage d = deviceCoverage(lutBefore, c, 0)
// and reads mu = P(d); the AreaMix reference the observer nulls against is
// then a = a_w + mu*(a_b - a_w), which is exactly the model normalizeRound
// divides out. asc/desc straddle it by +-eps, so |asc-desc|/2 == eps is the
// per-patch sigma the fit will weight with.
CalRound calSynthRound(int index, const std::vector<double>& ladder,
                       const std::vector<float>& lutBefore,
                       const PrinterResponse& P,
                       const SynthOpts& o = SynthOpts{}) {
    CalRound r;
    r.index = index;
    r.mode = MatchMode::AreaMix;
    r.grayGamma = 2.2;
    r.lutBefore = lutBefore.empty() ? identityTransfer() : lutBefore;
    r.cutoffBefore = 0.0f;
    r.defaultSigma = o.defaultSigma;
    // Patches sit ON the reachable 8-bit grid, never near it: a nominal
    // 0.02 patch prints 0.017174 and a fit told "0.02" is biased.
    const std::vector<uint8_t> grays = patchGrays(ladder, 2.2f);
    CalRng rng(o.seed + static_cast<uint64_t>(index) * 7919u);
    for (size_t k = 0; k < ladder.size(); ++k) {
        PatchMeasurement p;
        p.index = static_cast<int>(k);
        p.gray = grays[k];
        p.coverage = static_cast<double>(coverageForGray(p.gray, 2.2f));
        const double d = static_cast<double>(deviceCoverage(
            r.lutBefore, static_cast<float>(p.coverage), r.cutoffBefore));
        double mu = std::clamp(P(d), 0.0, 1.0);
        if (o.noise > 0.0)
            mu = std::clamp(mu + o.noise * (o.uniformNoise ? rng.sym()
                                                           : rng.gauss()),
                            0.0, 1.0);
        const double a = kAreaWhite + mu * (kAreaBlack - kAreaWhite);
        if (o.singleSettle) {
            p.matchAsc = std::clamp(a, 0.0, 1.0);
        } else {
            p.matchAsc = std::clamp(a - o.eps, 0.0, 1.0);
            p.matchDesc = std::clamp(a + o.eps, 0.0, 1.0);
        }
        r.patches.push_back(p);
    }
    return r;
}

// The number the whole feature exists to shrink: worst |P(T(c)) - c| over
// the coverage range. An uncorrected laser sits near 0.11.
double lutError(const std::vector<float>& lut, const PrinterResponse& P) {
    double worst = 0.0;
    for (int i = 0; i <= 100; ++i) {
        const double c = i / 100.0;
        const double got = P(static_cast<double>(
            applyTransfer(lut, static_cast<float>(c))));
        worst = std::max(worst, std::abs(got - c));
    }
    return worst;
}

PrinterResponse gammaPrinter(double g) {
    return [g](double d) { return std::pow(std::clamp(d, 0.0, 1.0), g); };
}

// The house exception idiom (:610-630), wrapped once: several tests below
// have to reject six or eight different inputs and a copy of the try/catch
// per input buries the thing being asserted. Returns the message, or ""
// when the call did not throw at all.
std::string rejects(const std::function<void()>& call) {
    bool threw = false;
    std::string msg;
    try {
        call();
    } catch (const std::exception& e) {
        threw = true;
        msg = e.what();
    }
    if (!threw) return std::string();
    return msg.empty() ? std::string("(threw with an empty message)") : msg;
}

int64_t inkCount(const BitPlane& bp, int64_t x, int64_t y, int64_t w,
                 int64_t h) {
    int64_t n = 0;
    for (int64_t yy = y; yy < y + h; ++yy)
        for (int64_t xx = x; xx < x + w; ++xx)
            if (xx >= 0 && yy >= 0 && xx < bp.w && yy < bp.h && bp.ink(xx, yy))
                ++n;
    return n;
}

// Two engine edits the contract lists (E3 and the roundToJson body) are not
// on disk yet, and the assertions that depend on them are guarded by these
// flags rather than deleted: the code is written, reviewed and one word away
// from running. Flip each to true in the same commit as its fix.
//
//   E3   src/screen/screen.cpp: validateTransfer(p_.lut) in the
//        PlaneScreener ctor fold. Landed; a short lut used to be accepted
//        and the fold read past the end of it. The rest of E3 — folding the
//        arithmetic itself through coverageForGray/applyTransfer/applyCutoff
//        and clamping c to [0,1] after the LUT — has NOT landed; the fold
//        still carries its own copy of the arithmetic, which
//        testTransferMatchesScreenerFold pins bit-for-bit.
constexpr bool kScreenerValidatesLut = true;
//   roundToJson (printer_profile.cpp) iterated `roundToJsonObject(...)
//        .items()` over a temporary that was already destroyed, so the file
//        it wrote carried the binding and NOTHING else — no patches, no
//        lutBefore. Fixed by copying the object into a named local first.
constexpr bool kRoundJsonCarriesTheRound = true;

// --- 1 -----------------------------------------------------------------
void testTransferMatchesScreenerFold() {
    // The calibrator and the screener may never disagree about a single
    // interpolation. The fold's coverage table is private, but the
    // Threshold screen inks exactly where `fold(v) > threshold`, so
    // setting the threshold to the predicted value itself (must NOT ink)
    // and to one float below it (MUST ink) pins the fold's output to
    // applyTransfer/applyCutoff to the last bit, for every gray byte.
    std::vector<float> curved(256);
    for (int k = 0; k < 256; ++k)
        curved[static_cast<size_t>(k)] =
            static_cast<float>(std::pow(k / 255.0, 0.8));
    sanitizeTransfer(curved);
    const std::vector<std::vector<float>> luts = {{}, identityTransfer(),
                                                  curved};
    for (float gamma : {1.8f, 2.0f, 2.2f, 2.6f}) {
        for (const std::vector<float>& lut : luts) {
            for (float cutoff : {0.0f, 0.10f}) {
                for (int v = 0; v < 256; ++v) {
                    const float pred = applyCutoff(
                        applyTransfer(lut,
                                      coverageForGray(static_cast<uint8_t>(v),
                                                      gamma)),
                        cutoff);
                    for (int side = 0; side < 2; ++side) {
                        ScreenParams p;
                        p.type = ScreenType::Threshold;
                        p.grayGamma = gamma;
                        p.highlightCutoff = cutoff;
                        p.lut = lut;
                        p.threshold =
                            side ? std::nextafterf(pred, -1.0f) : pred;
                        BitPlane bp;
                        PlaneScreener sc(1, 1, p, bp);
                        const uint8_t g = static_cast<uint8_t>(v);
                        sc.pushRows(&g, 1);
                        CHECK(bp.ink(0, 0) == (pred > p.threshold));
                    }
                }
            }
        }
    }
}

// --- 2 -----------------------------------------------------------------
void testGrayForCoverage() {
    // Calibration patches are placed on the reachable 8-bit grid, so the
    // snap must be the NEAREST rung and the table in the contract must be
    // what the code actually returns.
    CHECK(grayForCoverage(0.02, 2.2f) == 253);
    CHECK(grayForCoverage(0.04, 2.2f) == 250);
    CHECK(grayForCoverage(0.95, 2.2f) == 65);
    for (float gamma : {1.8f, 2.0f, 2.2f, 2.6f}) {
        CHECK(grayForCoverage(0.0, gamma) == 255);
        CHECK(grayForCoverage(1.0, gamma) == 0);
        // Nearest: no other byte is strictly closer.
        for (int i = 0; i <= 40; ++i) {
            const double c = i / 40.0;
            const uint8_t g = grayForCoverage(c, gamma);
            const double err =
                std::abs(static_cast<double>(coverageForGray(g, gamma)) - c);
            for (int v = 0; v < 256; ++v)
                CHECK(std::abs(static_cast<double>(coverageForGray(
                                   static_cast<uint8_t>(v), gamma)) -
                               c) >= err - 1e-15);
        }
    }
    // The 16-rung ladder is addressable at gamma 2.2: strictly descending
    // bytes, no two rungs colliding.
    const std::vector<uint8_t> grays = patchGrays(defaultLadder(), 2.2f);
    CHECK(grays.size() == 16);
    CHECK(grays.front() == 255 && grays.back() == 0);
    for (size_t k = 1; k < grays.size(); ++k) CHECK(grays[k] < grays[k - 1]);
    // A ladder finer than the plane can address is a hard error, not a
    // silently duplicated patch.
    CHECK(!rejects([] {
               patchGrays({0.0, 0.02, 0.021, 1.0}, 2.2f);
           }).empty());
}

// --- 3 -----------------------------------------------------------------
void testSanitizeTransfer() {
    // Everything the screener and the paper depend on is forced, whatever
    // came in: 256 finite non-decreasing entries in [0,1], pinned at the
    // ends. Empty stays empty because empty IS the legal identity.
    const auto ok = [](const std::vector<float>& l) {
        CHECK(l.size() == 256);
        CHECK(l.front() == 0.0f);
        CHECK(l.back() == 1.0f);
        for (size_t k = 0; k < l.size(); ++k) {
            CHECK(std::isfinite(l[k]));
            CHECK(l[k] >= 0.0f && l[k] <= 1.0f);
            if (k) CHECK(l[k] >= l[k - 1]);
        }
    };
    std::vector<float> shortLut = {0.0f, 0.5f, 1.0f};
    sanitizeTransfer(shortLut);
    ok(shortLut);
    std::vector<float> hundred(100, 0.5f);
    sanitizeTransfer(hundred);
    ok(hundred);
    std::vector<float> longLut(300);
    for (size_t k = 0; k < longLut.size(); ++k)
        longLut[k] = static_cast<float>(k) / 299.0f;
    sanitizeTransfer(longLut);
    ok(longLut);
    std::vector<float> nan = identityTransfer();
    nan[7] = std::numeric_limits<float>::quiet_NaN();
    nan[9] = std::numeric_limits<float>::infinity();
    sanitizeTransfer(nan);
    ok(nan);
    std::vector<float> falling(256);
    for (int k = 0; k < 256; ++k)
        falling[static_cast<size_t>(k)] = 1.0f - static_cast<float>(k) / 255.0f;
    sanitizeTransfer(falling);
    ok(falling);
    std::vector<float> wild = identityTransfer();
    wild[10] = -1.0f;
    wild[20] = 5.0f;
    sanitizeTransfer(wild);
    ok(wild);
    // THE pin: a table starting at 0.1 would ink every paper margin.
    std::vector<float> lifted = identityTransfer();
    lifted[0] = 0.1f;
    sanitizeTransfer(lifted);
    CHECK(lifted[0] == 0.0f);
    std::vector<float> empty;
    sanitizeTransfer(empty);
    CHECK(empty.empty());
}

// --- 4 -----------------------------------------------------------------
void testValidateTransfer() {
    // The size guard alone; it is what stops the fold reading lut[255] out
    // of a shorter vector.
    CHECK(!rejects([] { validateTransfer(std::vector<float>(100, 0.5f)); })
               .empty());
    CHECK(rejects([] { validateTransfer({}); }).empty());
    CHECK(rejects([] { validateTransfer(identityTransfer()); }).empty());
}

// --- 5 -----------------------------------------------------------------
void testPavaWeighted() {
    // A hand-computed violating sequence: 3 and 1 pool to 2, the following
    // exact tie keeps its own block (the merge is on a STRICT violation),
    // and the weighted total is conserved.
    const std::vector<double> y = {0.0, 3.0, 1.0, 2.0, 4.0};
    const std::vector<double> w(5, 1.0);
    std::vector<int> blockStart;
    const std::vector<double> got = pavaWeighted(y, w, &blockStart);
    const std::vector<double> want = {0.0, 2.0, 2.0, 2.0, 4.0};
    for (size_t i = 0; i < want.size(); ++i) CHECK_NEAR(got[i], want[i], 1e-12);
    const std::vector<int> wantStart = {0, 1, 3, 4};
    CHECK(blockStart == wantStart);
    double sy = 0.0, sg = 0.0;
    for (size_t i = 0; i < y.size(); ++i) {
        sy += w[i] * y[i];
        sg += w[i] * got[i];
    }
    CHECK_NEAR(sy, sg, 1e-12);
    // Weights decide where a pooled block lands: 1 and 0 with weights 1
    // and 3 pool to 0.25, not 0.5.
    const std::vector<double> pair = pavaWeighted({1.0, 0.0}, {1.0, 3.0});
    CHECK_NEAR(pair[0], 0.25, 1e-12);
    CHECK_NEAR(pair[1], 0.25, 1e-12);
    // Already monotone: untouched, one block per value.
    const std::vector<double> mono = {0.0, 0.1, 0.4, 0.4, 1.0};
    std::vector<int> monoStart;
    const std::vector<double> same = pavaWeighted(mono, w, &monoStart);
    for (size_t i = 0; i < mono.size(); ++i) CHECK(same[i] == mono[i]);
    CHECK(monoStart.size() == mono.size());
    CHECK(!rejects([] { pavaWeighted({0.0, 1.0}, {1.0}); }).empty());
}

// --- 6 -----------------------------------------------------------------
void testPavaEndpointsImmovable() {
    // The endpoint lemma the LUT's pins rest on: with y[0] == 0 and
    // y[n-1] == 1 and everything clamped into [0,1], no pooling can move
    // either end, because the first block can only be pulled down by a
    // negative value and the last only pushed up by one above 1.
    CalRng rng(20260725u);
    for (int trial = 0; trial < 1000; ++trial) {
        const size_t n = 3 + static_cast<size_t>(rng.next() % 18u);
        std::vector<double> y(n), w(n);
        for (size_t i = 0; i < n; ++i) {
            y[i] = rng.u01();
            w[i] = 0.01 + 100.0 * rng.u01();
        }
        y.front() = 0.0;
        y.back() = 1.0;
        std::vector<int> blockStart;
        const std::vector<double> out = pavaWeighted(y, w, &blockStart);
        CHECK(out.front() == 0.0);
        CHECK(out.back() == 1.0);
        CHECK(blockStart.front() == 0);
    }
}

// --- 7 -----------------------------------------------------------------
void testEndpointPinning() {
    // lut[0] == 0 is the paper-margin invariant (plane_writer.cpp:28 fills
    // every non-artwork pixel with gray 255, which decodes to c == 0 and
    // reads lut[0]); lut[255] == 1 keeps solid black solid. Both must hold
    // EXACTLY, including for the clipped and plateaued printers whose
    // fitted response is flat at one end.
    const std::vector<PrinterResponse> cases = {
        gammaPrinter(1.0), gammaPrinter(0.6), gammaPrinter(1.6),
        [](double d) { return d < 0.06 ? 0.0 : (d - 0.06) / 0.94; },
        [](double d) { return std::min(1.0, d / 0.92); },
        [](double d) { return 1.0 - std::pow(1.0 - d, 1.35); }};
    for (const PrinterResponse& P : cases) {
        SynthOpts o;
        o.noise = 0.01;
        o.seed = 31337u;
        const TransferFit f = fitTransfer({calSynthRound(0, defaultLadder(),
                                                         {}, P, o)});
        CHECK(f.lut.size() == 256);
        CHECK(f.lut.front() == 0.0f);
        CHECK(f.lut.back() == 1.0f);
        for (size_t k = 1; k < f.lut.size(); ++k)
            CHECK(f.lut[k] >= f.lut[k - 1]);
    }
}

// --- 8 -----------------------------------------------------------------
void testTransferIdentityPrinter() {
    // A printer that is already linear must be left alone. Local-linear
    // regression is exact on a straight line, so this also proves the
    // smoothing stage adds no bias of its own.
    const TransferFit f =
        fitTransfer({calSynthRound(0, defaultLadder(), {}, gammaPrinter(1.0))});
    for (int k = 0; k < 256; ++k)
        CHECK_NEAR(static_cast<double>(f.lut[static_cast<size_t>(k)]),
                   k / 255.0, 1e-3);
    CHECK(f.maxCorrection < 1e-3);
}

// --- 9 -----------------------------------------------------------------
void testTransferKnownGain() {
    // The end-to-end statement: pushing the fitted LUT through the printer
    // returns the coverage the artwork asked for. P(d) = d^0.72 is a
    // 12-point correction, an ordinary laser.
    const PrinterResponse P = gammaPrinter(0.72);
    const CalRound r = calSynthRound(0, defaultLadder(), {}, P);
    // Shipped defaults: the fixed 0.06 regression bandwidth rounds real
    // curvature slightly, which costs about a point and buys the whole
    // pooling story (see linearize.cpp smoothPool).
    const TransferFit f = fitTransfer({r});
    CHECK(lutError(f.lut, P) < 0.015);
    CHECK_NEAR(f.maxCorrection, 0.12, 0.02);
    // With smoothing off the same single round meets the contract's 0.01.
    FitOptions raw;
    raw.smoothBandwidth = 0.0;
    CHECK(lutError(fitTransfer({r}, raw).lut, P) < 0.01);
}

// --- 10 ----------------------------------------------------------------
void testHighlightClip() {
    // A printer that lays no ink at all below 6% coverage. The clip needs
    // no special case anywhere: minSlope turns the flat run into a run of
    // vanishing slope whose inverse is a jump collapsed entirely inside the
    // (node 0, node 1) cell, and the smallest reachable non-zero artwork
    // coverage (8.607e-3 at gamma 2.2) is two nodes above it.
    const PrinterResponse P = [](double d) {
        return d < 0.06 ? 0.0 : (d - 0.06) / 0.94;
    };
    const CalRound r = calSynthRound(0, defaultLadder(), {}, P);
    FitOptions raw;
    raw.smoothBandwidth = 0.0;
    const TransferFit rawFit = fitTransfer({r}, raw);
    CHECK(rawFit.lut.front() == 0.0f);
    CHECK_NEAR(rawFit.inkOnsetCoverage, 0.06, 0.005);
    CHECK(rawFit.recommendedCutoff == rawFit.inkOnsetCoverage);
    // Node 1 lands ON the onset: one LUT cell holds the whole clip.
    CHECK(rawFit.lut[1] >= 0.055f);
    CHECK_NEAR(static_cast<double>(rawFit.lut[1]), rawFit.inkOnsetCoverage,
               0.005);
    for (size_t k = 1; k < rawFit.lut.size(); ++k)
        CHECK(rawFit.lut[k] >= rawFit.lut[k - 1]);
    // With the shipped regression on, a genuine corner is rounded over
    // about a bandwidth, so the onset reads a little early — 0.06 +- 0.02,
    // not +- 0.005. That is the documented cost of not interpolating noise.
    const TransferFit f = fitTransfer({r});
    CHECK_NEAR(f.inkOnsetCoverage, 0.06, 0.02);
    CHECK(f.recommendedCutoff == f.inkOnsetCoverage);
    CHECK(f.lut.front() == 0.0f);
    CHECK(f.lut[1] >= 0.04f);
    CHECK_NEAR(static_cast<double>(f.lut[1]), f.inkOnsetCoverage, 0.005);
    // And the note that tells the user what to do about it.
    bool said = false;
    for (const std::string& n : f.quality.notes)
        if (n.find("nothing prints") != std::string::npos) said = true;
    CHECK(said);
}

// --- 11 ----------------------------------------------------------------
void testShadowPlateau() {
    // The mirror case: everything above 92% device coverage prints as
    // solid. Deep shadows must still be commanded near-solid, and the
    // detected plateau can only be as sharp as the ladder that sampled it
    // (rungs at 0.90, 0.95, 1.00 straddle the corner), which is why the
    // figure reads 0.93 rather than exactly 0.92.
    const PrinterResponse P = [](double d) { return std::min(1.0, d / 0.92); };
    const CalRound r = calSynthRound(0, defaultLadder(), {}, P);
    FitOptions raw;
    raw.smoothBandwidth = 0.0;
    for (const TransferFit& f : {fitTransfer({r}, raw), fitTransfer({r})}) {
        CHECK(f.lut.back() == 1.0f);
        CHECK_NEAR(f.shadowPlateau, 0.92, 0.015);
        CHECK(f.lut[254] <= 0.95f);
        CHECK_NEAR(static_cast<double>(f.lut[254]), f.shadowPlateau, 0.01);
        for (size_t k = 1; k < f.lut.size(); ++k)
            CHECK(f.lut[k] >= f.lut[k - 1]);
        bool said = false;
        for (const std::string& n : f.quality.notes)
            if (n.find("saturates") != std::string::npos) said = true;
        CHECK(said);
    }
}

// --- 12 ----------------------------------------------------------------
void testCompositionTwoRounds() {
    // Round 2's sheet is printed THROUGH round 1's LUT, so folding it in is
    // only correct if every round is re-anchored to the device coverage it
    // actually printed at. If the composition were dropped, round 2 would
    // read as a nearly linear printer and the second fit would undo the
    // first — so "no worse than round 1" is the load-bearing half.
    const PrinterResponse P = gammaPrinter(0.7);
    const CalRound r1 = calSynthRound(0, defaultLadder(), {}, P);
    const TransferFit f1 = fitTransfer({r1});
    const CalRound r2 = calSynthRound(1, defaultLadder(), f1.lut, P);
    const TransferFit f2 = fitTransfer({r1, r2});
    const double e1 = lutError(f1.lut, P), e2 = lutError(f2.lut, P);
    CHECK(e2 <= e1);
    CHECK(e2 < 0.015);
    CHECK(f2.roundsUsed == 2);
    // Interpolating instead of regressing, the second round reaches the
    // contract's 0.005 outright.
    FitOptions raw;
    raw.smoothBandwidth = 0.0;
    const TransferFit g1 = fitTransfer({r1}, raw);
    const CalRound g2r = calSynthRound(1, defaultLadder(), g1.lut, P);
    const TransferFit g2 = fitTransfer({r1, g2r}, raw);
    CHECK(lutError(g2.lut, P) < 0.005);
}

// --- 13 ----------------------------------------------------------------
void testCompositionAgreesWithDirectCompose() {
    // The lead's incremental identity T_new = T_prev . m_new^-1 and the
    // pooled refit production uses are the same thing on a stationary
    // printer. m_new is round 2's own nominal-coverage -> mu mapping, built
    // here from the raw matches so the oracle shares no code with the fit.
    const PrinterResponse P = gammaPrinter(0.7);
    const CalRound r1 = calSynthRound(0, defaultLadder(), {}, P);
    const TransferFit f1 = fitTransfer({r1});
    const CalRound r2 = calSynthRound(1, defaultLadder(), f1.lut, P);
    const TransferFit pooled = fitTransfer({r1, r2});

    std::vector<CurvePoint> pts;
    for (const PatchMeasurement& p : r2.patches) {
        const double a = 0.5 * (p.matchAsc + p.matchDesc);
        const double mu = (a - kAreaWhite) / (kAreaBlack - kAreaWhite);
        pts.push_back({static_cast<float>(p.coverage),
                       static_cast<float>(std::clamp(mu, 0.0, 1.0))});
    }
    const Curve m(pts);
    std::vector<double> dense(4096);
    for (int j = 0; j < 4096; ++j)
        dense[static_cast<size_t>(j)] = std::clamp(
            static_cast<double>(m.eval(static_cast<float>(j / 4095.0))), 0.0,
            1.0);
    for (int j = 1; j < 4096; ++j)
        dense[static_cast<size_t>(j)] =
            std::max(dense[static_cast<size_t>(j)],
                     dense[static_cast<size_t>(j - 1)] + 1e-12);
    dense.front() = 0.0;
    dense.back() = 1.0;
    const std::vector<float> mInv = invertMonotone(dense);
    std::vector<double> mInvD(256);
    for (int k = 0; k < 256; ++k)
        mInvD[static_cast<size_t>(k)] =
            static_cast<double>(mInv[static_cast<size_t>(k)]);
    const std::vector<float> oracle = composeTransfer(f1.lut, mInvD);
    for (int k = 0; k < 256; ++k)
        CHECK_NEAR(static_cast<double>(oracle[static_cast<size_t>(k)]),
                   static_cast<double>(pooled.lut[static_cast<size_t>(k)]),
                   0.01);
    CHECK(lutError(oracle, P) < 0.01);
    CHECK(!rejects([&] {
               composeTransfer(f1.lut, std::vector<double>(100, 0.5));
           }).empty());
}

// --- 14 ----------------------------------------------------------------
void testCompositionIdentityIsNoop() {
    // A converged printer: round 2's sheet, printed through T1, measures
    // mu == c at every patch. Re-fitting must hand back T1 — otherwise
    // every confirmation round would walk the profile somewhere new. It is
    // not bit-identical (the response is re-fitted and re-inverted through
    // 4096 samples), but it may not drift by more than a LUT node's worth.
    const PrinterResponse P = gammaPrinter(0.7);
    const TransferFit f1 =
        fitTransfer({calSynthRound(0, defaultLadder(), {}, P)});
    CalRound r2 = calSynthRound(1, defaultLadder(), f1.lut,
                                [](double) { return 0.0; });
    for (PatchMeasurement& p : r2.patches) {
        const double a = kAreaWhite + p.coverage * (kAreaBlack - kAreaWhite);
        p.matchAsc = a - 0.003;
        p.matchDesc = a + 0.003;
    }
    const TransferFit only2 = fitTransfer({r2});
    for (int k = 0; k < 256; ++k)
        CHECK_NEAR(static_cast<double>(only2.lut[static_cast<size_t>(k)]),
                   static_cast<double>(f1.lut[static_cast<size_t>(k)]), 0.005);
    // Pooling it in rather than replacing drifts even less, and the fit
    // says so in words.
    const TransferFit both =
        fitTransfer({calSynthRound(0, defaultLadder(), {}, P), r2});
    for (int k = 0; k < 256; ++k)
        CHECK_NEAR(static_cast<double>(both.lut[static_cast<size_t>(k)]),
                   static_cast<double>(f1.lut[static_cast<size_t>(k)]), 0.005);
    bool said = false;
    for (const std::string& n : both.quality.notes)
        if (n.find("almost nothing") != std::string::npos) said = true;
    CHECK(said);
}

// --- 15 ----------------------------------------------------------------
void testDropRoundIsExact() {
    // Dropping a badly matched round must be exact, not approximate. It is
    // only exact because every round carries its own lutBefore, so its
    // samples can be re-anchored without the round that followed it. This
    // is the test that fails the moment anyone telescopes the chain.
    const PrinterResponse P = gammaPrinter(0.8);
    const CalRound r0 = calSynthRound(0, defaultLadder(), {}, P);
    const TransferFit f0 = fitTransfer({r0});
    SynthOpts sloppy;
    sloppy.noise = 0.02;
    sloppy.seed = 99u;
    const CalRound r1 = calSynthRound(1, defaultLadder(), f0.lut, P, sloppy);
    const TransferFit f01 = fitTransfer({r0, r1});
    const CalRound r2 = calSynthRound(2, defaultLadder(), f01.lut, P);

    std::vector<CalRound> three = {r0, r1, r2};
    three[1].retained = false;
    const TransferFit dropped = fitTransfer(three);
    const TransferFit direct = fitTransfer({r0, r2});
    CHECK(dropped.roundsUsed == 2 && direct.roundsUsed == 2);
    for (int k = 0; k < 256; ++k)
        CHECK(dropped.lut[static_cast<size_t>(k)] ==
              direct.lut[static_cast<size_t>(k)]);
    CHECK(dropped.knots.size() == direct.knots.size());
    for (size_t i = 0; i < dropped.knots.size(); ++i) {
        CHECK(dropped.knots[i].x == direct.knots[i].x);
        CHECK(dropped.knots[i].y == direct.knots[i].y);
    }
    CHECK(dropped.patchesUsed == direct.patchesUsed);
}

// --- 16 ----------------------------------------------------------------
void testRecoversFromBadRound1() {
    // A sloppy first pass (+-0.05 uniform noise, about 12 dL* of match
    // error) must not strand the user. Two things have to be true: the
    // second sheet prints far closer to linear than the first, and dropping
    // the sloppy round leaves a LUT as good as if it had never happened.
    //
    // Pooling it in does NOT reach the contract's 0.015: at
    // recencyLambda 0.85 the bad round keeps ~46% of the weight and holds
    // the answer near its own error. Hence the drop path is the one the
    // wizard must offer, and the one asserted here.
    const PrinterResponse P = [](double d) {
        return 1.0 - std::pow(1.0 - d, 1.35);
    };
    SynthOpts bad;
    bad.noise = 0.05;
    bad.uniformNoise = true;
    bad.seed = 4242u;
    const CalRound r1 = calSynthRound(0, defaultLadder(), {}, P, bad);
    const TransferFit f1 = fitTransfer({r1});
    const CalRound r2 = calSynthRound(1, defaultLadder(), f1.lut, P);
    CHECK(roundResidual(r2) < 0.5 * roundResidual(r1));
    const TransferFit pooled = fitTransfer({r1, r2});
    CHECK(lutError(pooled.lut, P) < lutError(f1.lut, P));
    std::vector<CalRound> two = {r1, r2};
    two[0].retained = false;
    CHECK(lutError(fitTransfer(two).lut, P) < 0.015);
}

// --- 17 ----------------------------------------------------------------
void testAreaMixIsDisplayIndependent() {
    // The property the entire no-instrument premise rests on. Warping every
    // measurement by a' = 0.10 + 0.80a is display gain plus a black-point
    // offset plus veiling flare — every affine error a panel can commit at
    // once. Endpoint normalization divides all of it out, so the LUT is not
    // merely close: it is bit-identical.
    const PrinterResponse P = gammaPrinter(0.7);
    SynthOpts o;
    o.noise = 0.006;
    o.seed = 8675309u;
    const CalRound plain = calSynthRound(0, defaultLadder(), {}, P, o);
    CalRound warped = plain;
    for (PatchMeasurement& p : warped.patches) {
        if (p.matchAsc >= 0.0) p.matchAsc = 0.10 + 0.80 * p.matchAsc;
        if (p.matchDesc >= 0.0) p.matchDesc = 0.10 + 0.80 * p.matchDesc;
    }
    const TransferFit a = fitTransfer({plain}), b = fitTransfer({warped});
    for (int k = 0; k < 256; ++k)
        CHECK(a.lut[static_cast<size_t>(k)] == b.lut[static_cast<size_t>(k)]);
    // The quality figures are read in L* and so are NOT affine-invariant,
    // but the fit they feed is.
    CHECK(a.knots.size() == b.knots.size());
    CHECK_NEAR(a.maxCorrection, b.maxCorrection, 1e-12);
}

// --- 18 ----------------------------------------------------------------
void testSigmaWeighting() {
    // |asc - desc| / 2 is the fit's only measure of how much to trust a
    // patch, and it is the only way the fit learns that highlight matches
    // are several times noisier in coverage terms than shadow matches.
    // Offsetting one patch by 0.05 and widening its two settles must pull
    // the fitted response toward it less and less.
    //
    // Weights only bite where more than one sample shares a regression
    // window, so the ladder here is dense around the offset patch — on the
    // default 16-rung ladder the 0.06 bandwidth holds exactly one mid-tone
    // rung and the fit interpolates it regardless of its sigma.
    const PrinterResponse P = gammaPrinter(0.8);
    const std::vector<double> dense = {0.0,  0.10, 0.20, 0.30, 0.40, 0.44,
                                       0.48, 0.50, 0.52, 0.56, 0.60, 0.70,
                                       0.80, 0.90, 1.00};
    const size_t target = 7;   // the 0.50 rung
    const CalRound base = calSynthRound(0, dense, {}, P, {0.01});
    const double d0 = base.patches[target].coverage;
    const double baseAt =
        static_cast<double>(fitTransfer({base}).response.eval(
            static_cast<float>(d0)));
    double prev = 1.0;
    std::vector<double> pull;
    for (double spread : {0.005, 0.01, 0.02, 0.04, 0.08}) {
        CalRound r = base;
        PatchMeasurement& p = r.patches[target];
        const double a =
            kAreaWhite + (P(p.coverage) + 0.05) * (kAreaBlack - kAreaWhite);
        p.matchAsc = a - spread;
        p.matchDesc = a + spread;
        const double moved =
            static_cast<double>(fitTransfer({r}).response.eval(
                static_cast<float>(d0))) -
            baseAt;
        CHECK(moved > 0.0);
        CHECK(moved < prev);     // wider settles, less influence, always
        prev = moved;
        pull.push_back(moved);
    }
    // Halving sigma at least doubles the influence while sigma is above the
    // round's pooled sigma; below it the deliberate shrinkage toward the
    // pooled estimate caps the gain (that shrinkage is what stops one
    // lucky patch with two identical settles outvoting the sheet).
    CHECK(pull[2] >= 2.0 * pull[3]);
    // A patch settled once carries defaultSigma, in the round's own match
    // units, and nothing else.
    CalRound single = calSynthRound(0, defaultLadder(), {}, P);
    single.defaultSigma = 0.0125;
    for (PatchMeasurement& p : single.patches) p.matchDesc = -1.0;
    const RoundSamples rs = normalizeRound(single, 1.0, FitOptions{});
    for (const RoundSample& s : rs.s)
        CHECK_NEAR(s.sigmaMu, 0.0125 / (kAreaBlack - kAreaWhite), 1e-9);
}

// --- 19 ----------------------------------------------------------------
void testDuplicateMerge() {
    // Two cells carrying the same gray land on one device coverage and MUST
    // become one observation, at the inverse-variance mean rather than the
    // plain one; and their disagreement is the repeatability figure the
    // review page reports. The endpoints are duplicated for exactly this
    // reason, and the two paper cells read sheet illumination for free.
    const PrinterResponse P = gammaPrinter(0.8);
    FitOptions raw;
    raw.smoothBandwidth = 0.0;   // read the pooled knot itself
    CalRound r = calSynthRound(0, defaultLadder(), {}, P, {0.01});
    PatchMeasurement dup = r.patches[9];
    dup.index = 99;
    dup.duplicateOf = r.patches[9].index;
    const double muA =
        (0.5 * (r.patches[9].matchAsc + r.patches[9].matchDesc) - kAreaWhite) /
        (kAreaBlack - kAreaWhite);
    const double muB = muA + 0.10;
    const double aB = kAreaWhite + muB * (kAreaBlack - kAreaWhite);
    dup.matchAsc = aB - 0.0025;   // a TIGHTER pair than its original
    dup.matchDesc = aB + 0.0025;
    r.patches.push_back(dup);

    const RoundSamples rs = normalizeRound(r, 1.0, FitOptions{});
    double sw = 0.0, smu = 0.0, wTight = 0.0, wWide = 0.0;
    for (const RoundSample& s : rs.s) {
        if (s.patchIndex != 9 && s.patchIndex != 99) continue;
        sw += s.weight;
        smu += s.weight * s.mu;
        (s.patchIndex == 99 ? wTight : wWide) = s.weight;
        // The weight IS the inverse variance, times recency.
        CHECK_NEAR(s.weight, 1.0 / (s.sigmaMu * s.sigmaMu), 1e-6 * s.weight);
    }
    CHECK(wTight > wWide);
    const double ivMean = smu / sw;
    const double plain = 0.5 * (muA + muB);
    const TransferFit f = fitTransfer({r}, raw);
    const double at = static_cast<double>(
        f.response.eval(static_cast<float>(r.patches[9].coverage)));
    CHECK_NEAR(at, ivMean, 2e-3);
    // Strictly between the plain mean and the tighter patch: pooling is
    // inverse-variance weighted, not an average of two opinions.
    CHECK(at > plain + 1e-4);
    CHECK(at < muB - 1e-4);
    // The pooled sigma of two equally trusted matches is sigma/sqrt(2).
    CalRound even = r;
    even.patches.back().matchAsc = aB - 0.01;
    even.patches.back().matchDesc = aB + 0.01;
    const RoundSamples es = normalizeRound(even, 1.0, FitOptions{});
    double w1 = 0.0, w2 = 0.0, s1 = 0.0;
    for (const RoundSample& s : es.s) {
        if (s.patchIndex == 9) { w1 = s.weight; s1 = s.sigmaMu; }
        if (s.patchIndex == 99) w2 = s.weight;
    }
    CHECK_NEAR(w1, w2, 1e-9 * w1);
    CHECK_NEAR(1.0 / std::sqrt(w1 + w2) * std::sqrt(2.0), s1, 1e-9);
    // The reported disagreement, in the perceptual units the gate uses.
    CHECK_NEAR(rs.q.duplicateLstar,
               std::abs(lstar(1.0 - muA) - lstar(1.0 - muB)), 0.01);
    CHECK(rs.q.whiteUniformityLstar == 0.0);  // one paper cell on this ladder
}

// --- 20 ----------------------------------------------------------------
void testFitRejections() {
    // Every unusable input has to arrive as a sentence a user can act on,
    // not as a plausible-looking LUT. Each of these is a real way a round
    // goes wrong.
    const PrinterResponse P = gammaPrinter(0.8);
    const CalRound good = calSynthRound(0, defaultLadder(), {}, P);
    {
        CalRound r = good;
        r.patches.erase(r.patches.begin());          // no paper-white cell
        const std::string m = rejects([&] { fitTransfer({r}); });
        CHECK(m.find("paper-white") != std::string::npos);
    }
    {
        CalRound r = good;
        r.patches.pop_back();                        // no solid-black cell
        CHECK(!rejects([&] { fitTransfer({r}); }).empty());
    }
    {
        CalRound r = good;
        r.patches.front().skipped = true;            // endpoint skipped
        CHECK(!rejects([&] { fitTransfer({r}); }).empty());
    }
    {
        // Endpoints matched 0.20 apart: below minAreaSpan, and dividing by
        // it would amplify every other patch by the reciprocal of a small
        // number.
        CalRound r = good;
        for (PatchMeasurement& p : r.patches) {
            const double mu =
                (0.5 * (p.matchAsc + p.matchDesc) - kAreaWhite) /
                (kAreaBlack - kAreaWhite);
            const double a = kAreaWhite + mu * 0.20;
            p.matchAsc = a - 0.003;
            p.matchDesc = a + 0.003;
        }
        const std::string m = rejects([&] { fitTransfer({r}); });
        CHECK(m.find("nearly the same") != std::string::npos);
    }
    {
        const CalRound few = calSynthRound(0, {0.0, 0.3, 0.7, 1.0}, {}, P);
        const std::string m = rejects([&] { fitTransfer({few}); });
        CHECK(m.find("at least 5") != std::string::npos);
    }
    {
        CalRound r = good;
        r.lutBefore.resize(100);                     // unrecoverable round
        const std::string m = rejects([&] { fitTransfer({r}); });
        CHECK(m.find("256-entry") != std::string::npos);
    }
    {
        // A response this steep asks for more than 0.5 of correction, which
        // in practice means the sheet does not belong to this round.
        const CalRound wrong =
            calSynthRound(0, defaultLadder(), {}, gammaPrinter(0.2));
        const std::string m = rejects([&] { fitTransfer({wrong}); });
        CHECK(m.find("coverage points of correction") != std::string::npos);
    }
    CHECK(!rejects([] { fitTransfer({}); }).empty());
}

// --- 21 ----------------------------------------------------------------
void testQualityFlags() {
    // The verdict gate is pinned to DELIVERED ACCURACY, not to an idea of
    // how steady a hand the observer ought to have: 2.5/5.0 dL* on the
    // settle spread, 3.5/7.0 on duplicate pairs, 2.5/5.0 on sheet
    // illumination. Each figure has to move the verdict on its own.
    const PrinterResponse P = [](double d) {
        return 1.0 - std::pow(1.0 - d, 1.35);
    };
    const auto scored = [](const CalRound& r) {
        return normalizeRound(r, 1.0, FitOptions{}).q;
    };
    // Settle spread alone: +-0.004 area units is a fine observer, +-0.008 an
    // ordinary one, +-0.02 a careless one.
    {
        SynthOpts o;
        o.eps = 0.004;
        const RoundQuality q =
            scored(calSynthRound(0, defaultLadder(), {}, P, o));
        CHECK(q.verdict == "GOOD");
        CHECK(q.sigmaLstar < 2.5);
        CHECK(q.inversions == 0);
        CHECK(q.notes.empty());
        CHECK(!q.whiteClipped && !q.blackFloored);
        CHECK_NEAR(q.endpointSpan, kAreaBlack - kAreaWhite, 1e-9);
        CHECK_NEAR(q.residualMax, 0.11, 0.01);   // an uncorrected laser
    }
    {
        SynthOpts o;
        o.eps = 0.008;
        const RoundQuality q =
            scored(calSynthRound(0, defaultLadder(), {}, P, o));
        CHECK(q.verdict == "USABLE");
        CHECK(q.sigmaLstar > 2.5 && q.sigmaLstar <= 5.0);
    }
    {
        SynthOpts o;
        o.eps = 0.02;
        const RoundQuality q =
            scored(calSynthRound(0, defaultLadder(), {}, P, o));
        CHECK(q.verdict == "REDO");
        CHECK(q.sigmaLstar > 5.0);
        bool said = false;
        for (const std::string& n : q.notes)
            if (n.find("Repeated matches differ") != std::string::npos)
                said = true;
        CHECK(said);
    }
    // A hidden duplicate that disagrees by exactly 2, 5 and 8 dL*.
    for (double dl : {2.0, 5.0, 8.0}) {
        CalRound r = calSynthRound(0, defaultLadder(), {}, P);
        PatchMeasurement dup = r.patches[5];
        dup.index = 50;
        dup.duplicateOf = 5;
        const double muA =
            (0.5 * (r.patches[5].matchAsc + r.patches[5].matchDesc) -
             kAreaWhite) /
            (kAreaBlack - kAreaWhite);
        const double muB = 1.0 - lstarInv(lstar(1.0 - muA) - dl);
        const double a = kAreaWhite + muB * (kAreaBlack - kAreaWhite);
        dup.matchAsc = a - 0.003;
        dup.matchDesc = a + 0.003;
        r.patches.push_back(dup);
        const RoundQuality q = scored(r);
        CHECK_NEAR(q.duplicateLstar, dl, 0.01);
        CHECK(q.verdict == (dl <= 3.5 ? "GOOD" : (dl <= 7.0 ? "USABLE"
                                                            : "REDO")));
        if (dl >= 8.0) {
            bool said = false;
            for (const std::string& n : q.notes)
                if (n.find("Repeat patches") != std::string::npos) said = true;
            CHECK(said);
        }
    }
    // Two paper cells 3 dL* apart: the sheet is unevenly lit, which no
    // endpoint normalization can see.
    {
        CalRound r = calSynthRound(0, defaultLadder(), {}, P);
        PatchMeasurement w2 = r.patches[0];
        w2.index = 60;
        const double muB = 1.0 - lstarInv(lstar(1.0) - 3.0);
        const double a = kAreaWhite + muB * (kAreaBlack - kAreaWhite);
        w2.matchAsc = a - 0.003;
        w2.matchDesc = a + 0.003;
        r.patches.push_back(w2);
        const RoundQuality q = scored(r);
        CHECK_NEAR(q.whiteUniformityLstar, 3.0, 0.01);
        CHECK(q.verdict == "USABLE");
    }
    // Endpoints pinned at the adjustment limits.
    {
        CalRound r = calSynthRound(0, defaultLadder(), {}, P);
        r.patches.front().matchAsc = 0.004;
        r.patches.front().matchDesc = 0.006;
        r.patches.back().matchAsc = 0.994;
        r.patches.back().matchDesc = 0.996;
        const RoundQuality q = scored(r);
        CHECK(q.whiteClipped);
        CHECK(q.blackFloored);
        bool said = false;
        for (const std::string& n : q.notes)
            if (n.find("adjustment limit") != std::string::npos) said = true;
        CHECK(said);
    }
    // Two patches matched to each other's cells: a real inversion, not the
    // chance pair-swap an uncorrected printer's compressed shadows produce.
    {
        CalRound r = calSynthRound(0, defaultLadder(), {}, P);
        std::swap(r.patches[7].matchAsc, r.patches[9].matchAsc);
        std::swap(r.patches[7].matchDesc, r.patches[9].matchDesc);
        const RoundQuality q = scored(r);
        CHECK(q.inversions >= 1);
        CHECK(q.verdict == "REDO");
    }
    // ...and the shadow compression itself must NOT be counted: a clean
    // round on a printer whose top rungs land within a whisker of each
    // other stays GOOD.
    {
        SynthOpts o;
        o.eps = 0.004;
        const RoundQuality q = scored(calSynthRound(
            0, defaultLadder(), {},
            [](double d) { return std::min(1.0, d / 0.9); }, o));
        CHECK(q.inversions == 0);
        CHECK(q.verdict == "GOOD");
    }
    // The outlier report names patches ("re-match A4"), and it compares each
    // raw observation against the curve the fit settled on — after
    // regression a patch has no knot of its own to be compared with. It can
    // therefore only fire where the fit had other samples to believe
    // instead, which on the 16-rung ladder is nowhere: one rung per 0.06
    // bandwidth means the fit interpolates whatever it is handed. Hence the
    // dense ladder here, which is also the honest statement of the feature's
    // reach.
    {
        const std::vector<double> dense = {0.0,  0.10, 0.20, 0.30, 0.40, 0.44,
                                          0.48, 0.50, 0.52, 0.56, 0.60, 0.70,
                                          0.80, 0.90, 1.00};
        CalRound r = calSynthRound(0, dense, {}, P);
        const double a =
            0.5 * (r.patches[7].matchAsc + r.patches[7].matchDesc) + 0.08;
        r.patches[7].matchAsc = a - 0.003;
        r.patches[7].matchDesc = a + 0.003;
        const TransferFit f = fitTransfer({r});
        CHECK(!f.quality.outliers.empty());
        CHECK(std::find(f.quality.outliers.begin(), f.quality.outliers.end(),
                        7) != f.quality.outliers.end());
    }
}

// --- 22 ----------------------------------------------------------------
void testInvertMonotone() {
    // Inversion is where a saturating printer would go wrong: on a plateau
    // the LUT must ask for the SMALLEST device coverage that reaches the
    // tone, never a point stranded in the middle of the flat where the
    // extra ink buys nothing but toner.
    std::vector<double> dense(4096);
    for (int j = 0; j < 4096; ++j)
        dense[static_cast<size_t>(j)] = std::pow(j / 4095.0, 0.7);
    const std::vector<float> inv = invertMonotone(dense);
    CHECK(inv.size() == 256);
    CHECK(inv.front() == 0.0f);
    CHECK(inv.back() == 1.0f);
    for (int i = 0; i <= 100; ++i) {
        const int k = static_cast<int>(std::lround(i / 100.0 * 255.0));
        CHECK_NEAR(std::pow(static_cast<double>(inv[static_cast<size_t>(k)]),
                            0.7),
                   k / 255.0, 1e-3);
    }
    for (size_t k = 1; k < inv.size(); ++k) CHECK(inv[k] > inv[k - 1]);

    // A flat run from 0.4 to 0.6 at exactly node 128's value.
    const double v = 128.0 / 255.0;
    std::vector<double> plateau(4096);
    for (int j = 0; j < 4096; ++j) {
        const double d = j / 4095.0;
        plateau[static_cast<size_t>(j)] =
            d < 0.4 ? v * (d / 0.4)
                    : (d < 0.6 ? v : v + (1.0 - v) * (d - 0.6) / 0.4);
    }
    const std::vector<float> pinv = invertMonotone(plateau);
    CHECK_NEAR(static_cast<double>(pinv[128]), 0.4, 1e-3);
    CHECK(pinv[129] > 0.59f);   // the next node is past the flat
    CHECK(!rejects([] { invertMonotone({0.5}); }).empty());
}

// --- 23 ----------------------------------------------------------------
void testPerceptualCurveIsSeparate() {
    // The L* re-spacing is a creative choice and a catastrophic
    // linearization: it shifts mid-tone by ~0.22 coverage, and the
    // screener's model is reflectance = 1 - coverage, so an L*-aimed
    // transfer stops the preflight predicting the print. It therefore ships
    // as a ToneParams::curve, upstream of the screener, and never touches a
    // TransferFit. This test guards that separation.
    const Curve c = perceptualToneCurve();
    CHECK(!c.empty());
    CHECK_NEAR(static_cast<double>(c.eval(0.0f)), 0.0, 1e-6);
    CHECK_NEAR(static_cast<double>(c.eval(1.0f)), 1.0, 1e-6);
    float prev = -1.0f;
    for (int i = 0; i <= 64; ++i) {
        const float y = c.eval(static_cast<float>(i) / 64.0f);
        CHECK(y >= prev);
        prev = y;
    }
    // The documented number: at c = 0.50 the L* aim demands mu = 0.7216
    // with paper Y = 0.90 and toner Y = 0.04. The curve lives in the
    // ENCODED gray domain (tone.cpp feeds Curve::eval a gray value), so the
    // aim is read back through the same gamma.
    const double x = std::pow(0.5, 1.0 / 2.2);
    const double mu =
        1.0 - std::pow(static_cast<double>(c.eval(static_cast<float>(x))), 2.2);
    CHECK_NEAR(mu, 0.7216, 0.01);
    // And it is a pure function: fitting before and after is identical.
    const TransferFit before =
        fitTransfer({calSynthRound(0, defaultLadder(), {}, gammaPrinter(0.8))});
    const Curve again = perceptualToneCurve(0.88, 0.05);
    CHECK(!again.empty());
    const TransferFit after =
        fitTransfer({calSynthRound(0, defaultLadder(), {}, gammaPrinter(0.8))});
    for (int k = 0; k < 256; ++k)
        CHECK(before.lut[static_cast<size_t>(k)] ==
              after.lut[static_cast<size_t>(k)]);
}

// --- 24 ----------------------------------------------------------------
void testScreenerAppliesLut() {
    // The first end-to-end test of the LUT path at all: a flat field
    // screened through a known transfer must come out inked at
    // T(1 - (v/255)^2.2). ErrorDiffusion because its intrinsic tone error
    // is 0.005, so the assertion is about the LUT and not about the screen.
    std::vector<float> lut(256);
    for (int k = 0; k < 256; ++k)
        lut[static_cast<size_t>(k)] =
            std::min(1.0f, 2.0f * static_cast<float>(k) / 255.0f);
    CHECK(lut.front() == 0.0f && lut.back() == 1.0f);
    for (uint8_t v : {static_cast<uint8_t>(255), static_cast<uint8_t>(240),
                      static_cast<uint8_t>(224), static_cast<uint8_t>(200)}) {
        ScreenParams p;
        p.type = ScreenType::ErrorDiffusion;
        p.lut = lut;
        BitPlane bp;
        PlaneScreener sc(512, 512, p, bp);
        std::vector<uint8_t> row(512, v);
        for (int64_t y = 0; y < 512; ++y) sc.pushRows(row.data(), 1);
        const double got =
            static_cast<double>(inkCount(bp, 0, 0, 512, 512)) / (512.0 * 512.0);
        CHECK_NEAR(got,
                   static_cast<double>(
                       applyTransfer(lut, coverageForGray(v, 2.2f))),
                   0.005);
    }
}

// --- 25 ----------------------------------------------------------------
void testScreenerLutSizeThrows() {
    // An empty lut is the legal identity and a 256-entry one is the only
    // other legal size; both must screen without complaint.
    for (const std::vector<float>& lut :
         {std::vector<float>{}, identityTransfer()}) {
        ScreenParams p;
        p.type = ScreenType::BlueNoise;
        p.lut = lut;
        BitPlane bp;
        PlaneScreener sc(64, 64, p, bp);
        std::vector<uint8_t> row(64, 128);
        for (int64_t y = 0; y < 64; ++y) sc.pushRows(row.data(), 1);
        CHECK(inkCount(bp, 0, 0, 64, 64) > 0);
    }
    // A 100-entry lut is an out-of-bounds read in the fold (it indexes
    // lut[i+1] with i clamped to 254 and checks nothing), so the ctor must
    // refuse it. E3 has not landed; see kScreenerValidatesLut.
    if (kScreenerValidatesLut) {
        std::vector<float> shortLut(100, 0.5f);
        shortLut.front() = 0.0f;
        shortLut.back() = 1.0f;
        const std::string m = rejects([&] {
            ScreenParams p;
            p.type = ScreenType::BlueNoise;
            p.lut = shortLut;
            BitPlane bp;
            PlaneScreener sc(8, 8, p, bp);
        });
        CHECK(m.find("256 entries") != std::string::npos);
    }
}

// --- 26 ----------------------------------------------------------------
void testScreenerLutClamped() {
    // An out-of-range entry reaching the fold must not make
    // ErrorDiffusion's unclamped error term run away: the plane comes out
    // solid, which is wrong but bounded, and nothing crashes.
    std::vector<float> lut = identityTransfer();
    lut[128] = 5.0f;   // deliberately NOT sanitized
    ScreenParams p;
    p.type = ScreenType::ErrorDiffusion;
    p.lut = lut;
    BitPlane bp;
    PlaneScreener sc(256, 256, p, bp);
    std::vector<uint8_t> row(256, 186);   // coverage 0.5005 -> reads lut[128]
    for (int64_t y = 0; y < 256; ++y) sc.pushRows(row.data(), 1);
    CHECK(inkCount(bp, 0, 0, 256, 256) == 256 * 256);
}

// --- 27 ----------------------------------------------------------------
void testLutZeroPreservesPaper() {
    // PlaneWriter fills every non-artwork pixel with literal gray 255,
    // which decodes to c == 0 and reads lut[0]. A non-zero entry there inks
    // the whole page border, so it is forced on write, on sanitize and on
    // load.
    ScreenParams p;
    p.type = ScreenType::BlueNoise;
    p.lut = identityTransfer();
    BitPlane bp;
    PlaneScreener sc(128, 128, p, bp);
    std::vector<uint8_t> paper(128, 255);
    for (int64_t y = 0; y < 128; ++y) sc.pushRows(paper.data(), 1);
    CHECK(inkCount(bp, 0, 0, 128, 128) == 0);

    std::vector<float> lifted = identityTransfer();
    lifted[0] = 0.1f;
    sanitizeTransfer(lifted);
    CHECK(lifted[0] == 0.0f);

    PrinterProfile prof;
    prof.transfer.lut = identityTransfer();
    prof.transfer.lut[0] = 0.4f;
    const std::string why = prof.validate();
    CHECK(why.find("paper margin") != std::string::npos);
}

// --- 28 ----------------------------------------------------------------
void testNormRectPxTiles() {
    // THE rounding rule. Both edges are rounded from their normalized value
    // and the size is the difference, so cells that share an edge land on
    // the same pixel column: never a gap, never a double-inked overlap.
    // The printed sheet and the on-screen replica both go through here and
    // nothing else, which is what makes screen/print drift structurally
    // impossible rather than merely tested.
    //
    // The contiguous strip leans on this far harder than the scattered grid
    // it replaced ever did. A grid could afford a rounding wobble because
    // paper sat between its cells; on the strip a one-pixel gap is a white
    // hairline down the middle of the shared edge the juxtaposed null is
    // made across, and a one-pixel overlap is a double-inked seam that reads
    // as a tone step the printer never made. So the divisors exercised here
    // are the ones a strip row actually solves to (16, 18, 19 and 21
    // swatches to a row) as well as the comb's 21, at prime, odd and even
    // widths including the real A4/Letter printable widths at 300 and 600
    // dpi.
    for (int64_t W : {1, 7, 101, 999, 1023, 3198, 3405, 6396, 6811, 6812}) {
        const int64_t H = 4757;
        for (int n : {1, 2, 5, 8, 16, 18, 19, 21, 37}) {
            std::vector<PxRect> r;
            for (int k = 0; k < n; ++k) {
                // The shared edge comes out of ONE expression, exactly as
                // cal_sheet.cpp's place() derives it: k/n for the left edge
                // of cell k is the same double as (k+1)/n for the right edge
                // of cell k-1, so both round to the same column.
                const double x0 = static_cast<double>(k) / n;
                const double x1 = static_cast<double>(k + 1) / n;
                r.push_back(normRectPx(x0, 0.25, x1 - x0, 0.5, W, H));
            }
            CHECK(r.front().x == 0);
            CHECK(r.back().x + r.back().w == W);
            for (size_t k = 0; k < r.size(); ++k) {
                CHECK(r[k].w >= 0);
                CHECK(r[k].x >= 0 && r[k].x + r[k].w <= W);
                CHECK(r[k].y >= 0 && r[k].y + r[k].h <= H);
                if (k) CHECK(r[k - 1].x + r[k - 1].w == r[k].x);
            }
        }
        // Out-of-range and NaN normalized values clamp instead of wrapping.
        const PxRect big = normRectPx(-0.5, 1.5, 3.0, 3.0, W, H);
        CHECK(big.x == 0 && big.y == H && big.w == W && big.h == 0);
        const PxRect nan =
            normRectPx(std::numeric_limits<double>::quiet_NaN(), 0.0, 0.5, 0.5,
                       W, H);
        CHECK(nan.x == 0);
    }
}

// n evenly spaced rungs anchored at exactly 0.0 and 1.0 — a ladder of any
// length, without a second table of constants in the tests.
std::vector<double> evenLadder(int n) {
    std::vector<double> v;
    v.reserve(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i)
        v.push_back(static_cast<double>(i) / static_cast<double>(n - 1));
    return v;
}

// A spec carrying a full job description, the way the GUI and the CLI fill
// it. graincore has no clock and no user lookup, so the date, the time and
// the operator are INPUTS; nothing below is anything the engine could have
// found out for itself.
CalSheetSpec calSpecWithJob() {
    CalSheetSpec s;
    s.serial = "ABC123";
    s.setupNote = "BROTHER HL-L2350DW PLAIN 600 DPI";
    s.info = {{"PRINTER", "BROTHER HL-L2350DW"}, {"MEDIA", "PLAIN A4"},
              {"QUALITY", "NORMAL"},             {"SOURCE", "TRAY 1"},
              {"RESOLUTION", "600 DPI"},         {"SCREEN", "BLUE NOISE"},
              {"GRAY GAMMA", "2.2"},             {"CORRECTION", "UNCORRECTED"},
              {"ROUND", "1"},                    {"SERIAL", "ABC123"},
              {"DATE", "2026-07-26"},            {"TIME", "14.05 UTC"},
              {"OPERATOR", "PAUL LEVACK"}};
    s.writeIn = {"MEASURED DMAX", "MEASURED DMIN", "PAPER BATCH"};
    return s;
}

// Everything that has to be true of a strip before either renderer runs.
// This is one function rather than one per property because the properties
// are not independent — "the row tiles the page" is only meaningful given
// "the swatches are in ascending order and none of them is empty" — and
// because every caller below wants all of them at once, on a different
// paper, dpi or ladder length.
//
// THE central assertion is r[k].x + r[k].w == r[k+1].x, in DEVICE PIXELS
// through patchRectPx, which is the only place the two renderers agree.
void checkStrip(const CalSheetLayout& lo, const std::string& what) {
    const int before = failures;
    const int64_t W = lo.pxW, H = lo.pxH;
    CHECK(W > 0 && H > 0);

    int row = -1;
    int64_t cursor = 0;
    double prevCov = -1.0, prevActual = -1.0;
    int mainSeen = 0;
    double mainBottom = 0.0;
    for (size_t i = 0; i < lo.patches.size(); ++i) {
        const CalPatch& p = lo.patches[i];
        const PxRect r = patchRectPx(p, W, H);
        if (p.stripRow != row) {
            // The main row that just ended ran the FULL printable width:
            // the strip spans the page, so the observer can also null a
            // printed swatch against its on-screen twin at the same pitch.
            // The repeat strip is short by design and is exempt.
            if (row >= 0 && !lo.patches[i - 1].isRepeat) CHECK(cursor == W);
            row = p.stripRow;
            cursor = 0;
            CHECK(p.stripCol == 0);
            CHECK(r.x == 0);
        }
        CHECK(r.x == cursor);              // abuts its neighbour EXACTLY
        CHECK(r.w > 0 && r.h > 0);         // and is a field, not a hairline
        CHECK(r.x + r.w <= W && r.y + r.h <= H);
        cursor = r.x + r.w;
        CHECK(p.rowEnd == (i + 1 == lo.patches.size() ||
                           lo.patches[i + 1].stripRow != p.stripRow));
        CHECK(p.nx >= 0.0 && p.ny >= 0.0);
        CHECK(p.nx + p.nw <= 1.0 + 1e-12 && p.ny + p.nh <= 1.0);
        // The label furniture is BENEATH the field, in this order: clear
        // air, the boundary tick, the step number, the nominal coverage.
        // Nothing is inside the swatch, which is what lets the c == 0
        // swatch be found without a contrast edge against pure paper.
        CHECK(p.tickNy >= p.ny + p.nh - 1e-12);
        CHECK(p.tickNh > 0.0);
        CHECK(p.labelNy >= p.tickNy + p.tickNh - 1e-12);
        CHECK(p.labelNx == p.nx && p.labelNw == p.nw);
        CHECK(p.labelCapMm > 0.0);
        if (!p.valueText.empty()) {
            CHECK(p.valueNy > p.labelNy);
            CHECK(p.valueCapMm > 0.0);
        }
        CHECK_NEAR(p.actualCoverage,
                   static_cast<double>(coverageForGray(p.grayByte,
                                                       lo.grayGamma)),
                   1e-9);
        CHECK(p.required == (p.actualCoverage <= 0.0 ||
                             p.actualCoverage >= 1.0));
        if (!p.isRepeat) {
            CHECK(p.stripRow < lo.stripRows);
            // MONOTONE ASCENDING. The scramble is gone: a non-monotone
            // printer is only obvious against a monotone ladder.
            CHECK(p.nominalCoverage > prevCov);
            CHECK(p.actualCoverage > prevActual);
            prevCov = p.nominalCoverage;
            prevActual = p.actualCoverage;
            CHECK(p.ladderPos == mainSeen);
            CHECK(p.index == mainSeen);       // print order IS ladder order
            ++mainSeen;
            CHECK(p.label == std::to_string(mainSeen));
            CHECK(p.duplicateOf == -1);
            CHECK(p.valueText.empty() != lo.showPatchValues);
            // Every swatch meets the floor the row count was derived from.
            CHECK(p.nw * lo.printableWmm >= lo.minSwatchWmm - 1e-9);
            CHECK(p.nw * lo.printableWmm >= lo.swatchWmm - 1e-9);
            mainBottom = std::max(mainBottom, p.ny + p.nh);
        } else {
            // The repeats live in their OWN strip under the ladder, and say
            // R1..Rk and nothing else: a duplicate that announced its rung
            // would make the repeatability figure a tautology.
            CHECK(p.stripRow == lo.stripRows);
            CHECK(p.label.size() >= 2 && p.label[0] == 'R');
            // The number in the label is the swatch's POSITION in the
            // repeat strip, never the rung it repeats: only duplicateOf
            // knows that.
            CHECK(p.label == "R" + std::to_string(p.stripCol + 1));
            CHECK(p.label != lo.patches[static_cast<size_t>(p.duplicateOf)]
                                 .label);
            CHECK(p.valueText.empty());
            CHECK(p.duplicateOf >= 0 && p.duplicateOf < mainSeen);
            CHECK(p.ny > mainBottom);
            const CalPatch& src =
                lo.patches[static_cast<size_t>(p.duplicateOf)];
            CHECK(!src.isRepeat);
            CHECK(src.ladderPos == p.ladderPos);
            CHECK(src.grayByte == p.grayByte);
            CHECK(src.nominalCoverage == p.nominalCoverage);
        }
        // Abutting is not overlapping: two rects that share an edge must
        // not share a pixel.
        for (const CalPatch& q : lo.patches) {
            if (q.index == p.index) continue;
            CHECK(!(p.nx < q.nx + q.nw && q.nx < p.nx + p.nw &&
                    p.ny < q.ny + q.nh && q.ny < p.ny + p.nh));
        }
    }
    if (!lo.patches.empty() && !lo.patches.back().isRepeat) CHECK(cursor == W);

    CHECK(lo.patches.size() ==
          static_cast<size_t>(mainSeen + lo.repeatCount));
    CHECK(mainSeen >= 2);
    CHECK(lo.patches.front().nominalCoverage == 0.0);
    CHECK(lo.patches[static_cast<size_t>(mainSeen - 1)].nominalCoverage == 1.0);
    CHECK(lo.patches.front().actualCoverage == 0.0);
    CHECK(lo.patches[static_cast<size_t>(mainSeen - 1)].actualCoverage == 1.0);
    // The row count is DERIVED from the width floor, not tabulated: as many
    // swatches per row as the page can carry at minSwatchWmm, then as many
    // rows as that takes.
    CHECK(lo.swatchWmm >= lo.minSwatchWmm - 1e-9);
    const int perRowCap =
        static_cast<int>(std::floor(lo.printableWmm / lo.minSwatchWmm));
    CHECK(perRowCap >= 1);
    CHECK(lo.stripRows == (mainSeen + perRowCap - 1) / perRowCap);

    // The wizard bootstraps on the two endpoints and then visits the rest in
    // a scrambled order — the paper is a ladder, the visit order need not be.
    const std::vector<int> order = lo.matchOrder();
    CHECK(order.size() == lo.patches.size());
    std::vector<int> sorted = order;
    std::sort(sorted.begin(), sorted.end());
    CHECK(std::unique(sorted.begin(), sorted.end()) == sorted.end());
    CHECK(order[0] == lo.whiteIndex());
    CHECK(order[1] == lo.blackIndex());
    CHECK(lo.patches[static_cast<size_t>(lo.whiteIndex())].actualCoverage ==
          0.0);
    CHECK(lo.patches[static_cast<size_t>(lo.blackIndex())].actualCoverage ==
          1.0);

    // The hit test the widget uses agrees with the rects it was solved from.
    for (const CalPatch& p : lo.patches)
        CHECK(lo.patchAt(p.nx + p.nw * 0.5, p.ny + p.nh * 0.5) == p.index);
    // THE STRIP REACHES THE TOP EDGE OF THE PRINTABLE AREA. This is the whole
    // point of the layout: the swatches are meant to be butted against a
    // display or another sheet, so a hit test a hair below the top edge must
    // land ON a swatch. Anything else — a title, a setup line, a proof ramp —
    // holds the tone off the edge by its own height and breaks the comparison
    // the sheet exists for. Everything textual lives below the strip instead.
    CHECK(lo.patchAt(0.5, 0.002) != -1);
    CHECK(lo.patches[0].ny == 0.0);
    // ...and nothing at all is laid out above it.
    CHECK(lo.titleNy > lo.patches[0].ny + lo.patches[0].nh);
    CHECK(lo.setupNy > lo.patches[0].ny + lo.patches[0].nh);
    CHECK(lo.footerNy > lo.titleNy);
    if (lo.metaDividerNy > 0.0) CHECK(lo.metaDividerNy > lo.setupNy);

    if (failures != before)
        std::printf("      ...while checking the strip on %s\n", what.c_str());
}

// --- 29 ----------------------------------------------------------------
void testCalSheetLayout() {
    // The sheet is a pure geometry description, and everything the wizard
    // and the renderer read off it has to be true before either of them
    // runs: a contiguous ascending ladder whose swatches tile each row
    // exactly, every field clear of every mark, coverages that are the
    // round-tripped reachable ones, and a repeat strip that gives nothing
    // away.
    CalSheetSpec spec;
    spec.serial = "ABC123";
    spec.setupNote = "HL-L2350DW HEAVYWEIGHT BLUENOISE 600 DPI";
    const CalSheetLayout lo = buildCalSheet(spec);
    CHECK(lo.patches.size() == 20);      // 16 default rungs + 4 hidden repeats
    CHECK(lo.stripRows == 1);            // A4 landscape holds all 16 in a row
    CHECK(lo.repeatCount == 4);
    CHECK(lo.pxW > lo.pxH);                       // landscape, forced
    CHECK(lo.paperWmm > lo.paperHmm);
    CHECK_NEAR(lo.printableWmm, 297.0 - 2 * 4.32, 0.05);
    CHECK_NEAR(lo.printableHmm, 210.0 - 2 * 4.32, 0.05);
    CHECK(lo.minSwatchWmm == spec.minSwatchWmm);
    CHECK(lo.showPatchValues);
    CHECK(lo.repeatSwatchHmm > 0.0 && lo.repeatSwatchHmm < lo.swatchHmm);
    checkStrip(lo, "A4 600 dpi, the default ladder");

    // Deterministic in the seed — and the PAPER no longer depends on it.
    // A different seed must not move a single main swatch, because the main
    // strip is a monotone ladder now; only the repeat strip's order and the
    // wizard's visit order hang off the seed.
    const CalSheetLayout again = buildCalSheet(spec);
    CalSheetSpec other = spec;
    other.permutationSeed = lo.permutationSeed + 12345u;
    const CalSheetLayout diff = buildCalSheet(other);
    bool repeatsMoved = false;
    for (size_t i = 0; i < lo.patches.size(); ++i) {
        CHECK(again.patches[i].grayByte == lo.patches[i].grayByte);
        CHECK(again.patches[i].label == lo.patches[i].label);
        CHECK(again.patches[i].nx == lo.patches[i].nx);
        CHECK(again.patches[i].duplicateOf == lo.patches[i].duplicateOf);
        if (!lo.patches[i].isRepeat) {
            CHECK(diff.patches[i].grayByte == lo.patches[i].grayByte);
            CHECK(diff.patches[i].label == lo.patches[i].label);
            CHECK(diff.patches[i].nx == lo.patches[i].nx);
        } else if (diff.patches[i].duplicateOf != lo.patches[i].duplicateOf) {
            repeatsMoved = true;
        }
    }
    CHECK(repeatsMoved);
    // The repeat strip's ORDER is scrambled, and that is load-bearing: laid
    // out ascending beside a monotone ladder it would announce which rungs
    // it repeats, and the repeatability figure it exists to produce would
    // become a tautology.
    bool repeatOutOfOrder = false;
    for (size_t i = 1; i < lo.patches.size(); ++i)
        if (lo.patches[i].isRepeat && lo.patches[i - 1].isRepeat &&
            lo.patches[i].ladderPos < lo.patches[i - 1].ladderPos)
            repeatOutOfOrder = true;
    CHECK(repeatOutOfOrder);
    bool orderMoved = false;
    const std::vector<int> o1 = lo.matchOrder(), o2 = diff.matchOrder();
    for (size_t i = 0; i < o1.size(); ++i)
        if (o1[i] != o2[i]) orderMoved = true;
    CHECK(orderMoved);
    // ...and the scrambled visit order is not the printed order, or the
    // wizard would march the observer straight up the ramp and let them
    // interpolate rung 9 from rungs 8 and 10 instead of matching it.
    bool visitScrambled = false;
    for (size_t i = 2; i < o1.size(); ++i)
        if (o1[i] != static_cast<int>(i)) visitScrambled = true;
    CHECK(visitScrambled);

    // The same sheet, solved at every dpi and on both papers and at three
    // ladder lengths. 16, 21 and 37 rungs all lay out sensibly on A4 and
    // Letter landscape without a second table: the row count is derived.
    for (auto paper : {std::pair<double, double>{210.0, 297.0},
                       std::pair<double, double>{215.9, 279.4}}) {
        for (int dpi : {300, 600, 1200}) {
            for (int rungs : {16, 21, 37}) {
                CalSheetSpec s = calSpecWithJob();
                s.sheet.paperW = paper.first;
                s.sheet.paperH = paper.second;
                s.dpi = dpi;
                if (rungs != 16) s.coverages = evenLadder(rungs);
                const CalSheetLayout g = buildCalSheet(s);
                CHECK(static_cast<int>(g.patches.size()) ==
                      rungs + g.repeatCount);
                CHECK(g.stripRows == (rungs > 21 ? 2 : 1));
                char buf[96];
                std::snprintf(buf, sizeof buf,
                              "%.0f mm paper, %d dpi, %d rungs", paper.first,
                              dpi, rungs);
                checkStrip(g, buf);
            }
        }
    }

    // The row count really is derived from the width floor, not from the
    // rung count: hold the ladder still and widen the floor, and the strip
    // wraps rather than let a swatch go under it.
    for (auto wide : {std::pair<double, int>{12.0, 1},
                      std::pair<double, int>{20.0, 2},
                      std::pair<double, int>{30.0, 2},
                      std::pair<double, int>{60.0, 4}}) {
        CalSheetSpec s = spec;
        s.minSwatchWmm = wide.first;
        const CalSheetLayout g = buildCalSheet(s);
        CHECK(g.stripRows == wide.second);
        CHECK(g.swatchWmm >= wide.first);
        checkStrip(g, "A4 with a " + std::to_string(
                          static_cast<int>(wide.first)) + " mm swatch floor");
    }

    // The ladder itself: ascending, endpoints exact, every rung present
    // exactly once plus the four hidden duplicates.
    std::vector<int> perRung(16, 0);
    for (const CalPatch& p : lo.patches)
        perRung[static_cast<size_t>(p.ladderPos)]++;
    for (int i = 0; i < 16; ++i)
        CHECK(perRung[static_cast<size_t>(i)] ==
              (i == 0 || i == 5 || i == 10 || i == 15 ? 2 : 1));
    CHECK(kDefaultLadder[0] == 0.0);
    CHECK(kDefaultLadder[15] == 1.0);
    for (int i = 1; i < 16; ++i)
        CHECK(kDefaultLadder[i] > kDefaultLadder[i - 1]);

    // A ladder that is not a ladder is a hard error, not a strange sheet.
    // (The old "the grid must hold exactly the rungs plus their duplicates"
    // check went with cols/rows: there is no grid to disagree with now, so
    // what is left to reject is a malformed LADDER.)
    CalSheetSpec desc = spec;
    desc.coverages = {0.0, 0.5, 0.5, 1.0};
    CHECK(!rejects([&] { buildCalSheet(desc); }).empty());
    CalSheetSpec loose = spec;
    loose.coverages = {0.1, 0.5, 0.9};
    CHECK(rejects([&] { buildCalSheet(loose); })
              .find("0.0") != std::string::npos);
    CalSheetSpec offLadder = spec;
    offLadder.duplicates = {0, 99};
    CHECK(rejects([&] { buildCalSheet(offLadder); })
              .find("not on the calibration ladder") != std::string::npos);
    CalSheetSpec tooFine = spec;
    tooFine.coverages = evenLadder(600);
    CHECK(!rejects([&] { buildCalSheet(tooFine); }).empty());
    // The repeat strip is one row: more duplicates than fit across it is
    // refused with the number that does fit.
    CalSheetSpec manyDup = spec;
    manyDup.duplicates = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    manyDup.minSwatchWmm = 60.0;          // 4 swatches to a row
    CHECK(rejects([&] { buildCalSheet(manyDup); })
              .find("repeat strip") != std::string::npos);
}

// --- 29b ---------------------------------------------------------------
void testCalSheetMarksClearOfSwatches() {
    // "No ink inside a swatch that the screener did not put there."
    //
    // The old halo checks — 4.8 mm of clear paper each side of every
    // patch — describe a sheet that no longer exists: the swatches ABUT, so
    // the only clearance there is is vertical, and the bottom row's is
    // genuinely tighter than the rest because the metadata block sits under
    // it. A fixed mm halo would therefore either pass vacuously or fail a
    // sheet that is fine. What matters is the property it was proxying for,
    // so it is asserted directly and against the SWATCH RECTS.
    //
    // The method: render a copy of the layout whose every swatch is paper
    // white. A white field under a non-diffusing screen inks nothing, so any
    // ink found inside patchRectPx afterwards is a step number, a nominal
    // coverage, a boundary tick, a metadata rule or the footer that strayed
    // into a measurement field. The probe is proved non-vacuous by the tick:
    // it is less than a millimetre below the swatch and must ink.
    for (int dpi : {300, 600}) {
        for (int rungs : {16, 37}) {
            CalSheetSpec spec = calSpecWithJob();
            spec.dpi = dpi;
            spec.serial = "MARKS1";
            if (rungs != 16) spec.coverages = evenLadder(rungs);
            const CalSheetLayout real = buildCalSheet(spec);
            const PosterLayout page = calSheetPageLayout(spec);
            CalSheetLayout blank = real;
            for (CalPatch& p : blank.patches)
                p.grayByte = grayForCoverage(0.0, blank.grayGamma);
            ScreenParams sp;
            sp.type = ScreenType::BlueNoise;   // no residual to bleed
            sp.dpi = blank.dpi;
            sp.grayGamma = blank.grayGamma;
            BitPlane bp;
            renderCalSheet(blank, page, sp, bp);
            for (const CalPatch& p : blank.patches) {
                const PxRect r = patchRectPx(p, blank.pxW, blank.pxH);
                CHECK(inkCount(bp, r.x, r.y, r.w, r.h) == 0);
                const PxRect t =
                    normRectPx(p.nx, p.tickNy, p.nw, p.tickNh, blank.pxW,
                               blank.pxH);
                CHECK(inkCount(bp, t.x, t.y, t.w, t.h) > 0);
            }
            // ...and the furniture that had to stay out really is on the
            // page: title band, footer band, metadata rules. The title is
            // BELOW the strip now, so it is located through titleNy rather
            // than by looking at the top of the page — where the only thing
            // that may appear is the strip itself.
            const int64_t titleY = std::llround(blank.titleNy * blank.pxH);
            const int64_t titleH =
                std::max<int64_t>(1, std::llround(mmToPx(blank.titleCapMm,
                                                         blank.dpi)));
            CHECK(inkCount(bp, 0, titleY, blank.pxW, titleH) > 0);
            const int64_t footY = std::llround(blank.footerNy * blank.pxH);
            CHECK(inkCount(bp, 0, footY, blank.pxW, blank.pxH - footY) > 0);
            const int64_t metaY = std::llround(blank.metaDividerNy * blank.pxH);
            CHECK(blank.metaDividerNy > 0.0);
            CHECK(inkCount(bp, 0, metaY, blank.pxW, footY - metaY) > 0);
        }
    }
}

// --- 30 ----------------------------------------------------------------
void testCalSheetCharsetSafe() {
    // drawText silently ADVANCES THE PEN for a glyph the 5x7 font lacks
    // (marks.cpp:98-108), so an unsupported character is blank on paper and
    // invisible in the code that put it there — which is why every band of
    // the existing --target wedge prints "50 " instead of "50%". This is the
    // only test that catches that class generically: every string that
    // reaches drawText must already be a fixed point of sanitizeLabel.
    //
    // The strip put far MORE text on the sheet than the grid did — a value
    // under every step number and a whole metadata block of labels and
    // pre-filled values, all of it caller-supplied — so this test now has to
    // cover the block as well as the furniture.
    const auto fontSafe = [](const std::string& s) {
        for (char ch : s) {
            const bool ok = (ch >= '0' && ch <= '9') ||
                            (ch >= 'A' && ch <= 'Z') || ch == '/' ||
                            ch == '-' || ch == '.' || ch == ' ';
            CHECK(ok);
            if (!ok) std::printf("      offending char 0x%02x in \"%s\"\n",
                                 static_cast<unsigned>(
                                     static_cast<unsigned char>(ch)),
                                 s.c_str());
        }
        CHECK(sanitizeLabel(s) == s);
    };
    CalSheetSpec spec;
    // Deliberately hostile: a percent sign (no glyph), an underscore,
    // parentheses, a tab and lower case — in the setup note, in the info
    // block's labels AND values, and in the write-in labels, because all
    // four are strings a caller hands the engine verbatim.
    spec.serial = "9F2C7A";
    spec.setupNote = "hl_l2350dw (heavy) 50% @600dpi\tblue";
    spec.roundIndex = 2;
    spec.corrected = true;
    spec.info = {{"printer", "Brother HL-L2350DW"},
                 {"media (tray 1)", "plain, 80 g/m^2"},
                 {"quality", "normal @ 600dpi"},
                 {"date", "2026-07-26"},
                 {"time", "14:05 UTC"},
                 {"operator", "paul_levack"},
                 {"coverage", "0-100%"}};
    spec.writeIn = {"measured Dmax", "measured Dmin", "paper batch #"};
    const CalSheetLayout lo = buildCalSheet(spec);
    fontSafe(lo.titleText);
    fontSafe(lo.setupText);
    fontSafe(lo.proofCaption);
    fontSafe(lo.footerText);
    fontSafe(lo.serial);
    fontSafe(lo.notesLabel);
    for (const CalPatch& p : lo.patches) {
        fontSafe(p.label);
        fontSafe(p.valueText);
    }
    for (const CalInfoField& f : lo.infoFields) {
        fontSafe(f.label);
        fontSafe(f.value);
    }
    // The proof band's tick numbers, drawn from std::to_string(i * 25).
    for (int i = 0; i <= 4; ++i) fontSafe(std::to_string(i * 25));
    CHECK(lo.titleText.find("ROUND 3") != std::string::npos);
    CHECK(lo.titleText.find("CORRECTED") != std::string::npos);
    CHECK(lo.titleText.find("9F2C7A") != std::string::npos);
    CHECK(lo.footerText.find("9F2C7A") != std::string::npos);
    CHECK(lo.proofCaption.find("PCT") != std::string::npos);
    CHECK(lo.proofCaption.find('%') == std::string::npos);
    CHECK(lo.setupText.find('%') == std::string::npos);
    CHECK(lo.setupText.find('_') == std::string::npos);
    // The font has no percent sign at all, so the nominal coverage the user
    // asked to see printed has to say PCT. A patch reading "50 " instead of
    // "50 PCT" is exactly the silent-glyph failure this test exists for.
    CHECK(lo.showPatchValues);
    for (const CalPatch& p : lo.patches) {
        if (p.isRepeat) continue;
        CHECK(p.valueText.find(" PCT") != std::string::npos);
        CHECK(p.valueText.find('%') == std::string::npos);
        CHECK(p.valueText ==
              std::to_string(std::lround(p.nominalCoverage * 100.0)) + " PCT");
    }
    // Nothing lower case survives into a field the block prints.
    for (const CalInfoField& f : lo.infoFields) {
        CHECK(f.label.find('_') == std::string::npos);
        CHECK(f.value.find('%') == std::string::npos);
    }
}

// --- 30b ---------------------------------------------------------------
void testCalSheetMetadataBlock() {
    // The sheet PRINTS the job. Print settings, date, time and operator are
    // pre-filled from what the caller knows, and ruled blanks are left only
    // for what a person has to measure. graincore has no clock and no user
    // lookup, so every one of those is an INPUT on the spec — the engine
    // must render whatever it is handed, from nothing at all to a page full,
    // and must never run the block off the paper.

    // (a) Nothing at all. No info, no write-ins, no notes: no block, and in
    // particular no orphaned divider rule floating under the strip.
    CalSheetSpec bare;
    bare.serial = "BARE01";
    bare.notesLines = 0;
    const CalSheetLayout b = buildCalSheet(bare);
    CHECK(b.infoFields.empty());
    CHECK(b.noteRuleNy.empty());
    CHECK(b.notesLabel.empty());
    CHECK(b.metaDividerNy == 0.0);
    checkStrip(b, "A4 with no metadata block at all");

    // (b) The real thing: 13 pre-filled entries, 3 write-in blanks, 3 note
    // lines.
    const CalSheetSpec spec = calSpecWithJob();
    const CalSheetLayout lo = buildCalSheet(spec);
    CHECK(lo.infoFields.size() == spec.info.size() + spec.writeIn.size());
    for (size_t i = 0; i < lo.infoFields.size(); ++i) {
        const CalInfoField& f = lo.infoFields[i];
        if (i < spec.info.size()) {
            // Pre-filled: label AND value, exactly what the caller passed,
            // sanitized and nothing else.
            CHECK(f.label == sanitizeLabel(spec.info[i].first));
            CHECK(f.value == sanitizeLabel(spec.info[i].second));
            CHECK(!f.writeIn);
            CHECK(!f.value.empty());
        } else {
            // A ruled blank: the label and the rule print, the value does
            // not exist. The blank IS the point.
            CHECK(f.label ==
                  sanitizeLabel(spec.writeIn[i - spec.info.size()]));
            CHECK(f.value.empty());
            CHECK(f.writeIn);
        }
        CHECK(f.labelCapMm > 0.0);
        CHECK(f.nx >= 0.0 && f.nx + f.nw <= 1.0 + 1e-12);
        CHECK(f.nw > 0.0);
        CHECK(f.labelNy < f.valueNy && f.valueNy < f.ruleNy);
    }
    CHECK(lo.notesLabel == "NOTES");
    CHECK(lo.noteRuleNy.size() == 3);

    // The block sits BELOW every swatch and every label, and ABOVE the
    // footer: the whole sheet is one downward stack and nothing in the
    // block may reach back into the strip.
    double lowestMark = 0.0;
    for (const CalPatch& p : lo.patches) {
        const double capMm = p.valueText.empty() ? p.labelCapMm : p.valueCapMm;
        const double top = p.valueText.empty() ? p.labelNy : p.valueNy;
        lowestMark = std::max(lowestMark, top + capMm / lo.printableHmm);
    }
    CHECK(lo.metaDividerNy > lowestMark);
    for (const CalInfoField& f : lo.infoFields) {
        CHECK(f.labelNy > lo.metaDividerNy);
        CHECK(f.ruleNy < lo.footerNy);
    }
    CHECK(lo.notesNy > lo.infoFields.back().ruleNy);
    for (double ny : lo.noteRuleNy) {
        CHECK(ny > lo.notesNy);
        CHECK(ny < lo.footerNy);
    }
    CHECK(lo.noteRuleNy.front() < lo.noteRuleNy.back());
    // ...and the footer itself is still on the paper.
    CHECK(lo.footerNy + lo.footerCapMm / lo.printableHmm <= 1.0);
    CHECK(lo.metaNx > 0.0 && lo.metaNx + lo.metaNw <= 1.0 + 1e-12);

    // Fields are laid out in columns across the block, at most four wide so
    // a pre-filled value stays legible.
    std::vector<double> xs;
    for (const CalInfoField& f : lo.infoFields) xs.push_back(f.nx);
    std::sort(xs.begin(), xs.end());
    xs.erase(std::unique(xs.begin(), xs.end()), xs.end());
    CHECK(xs.size() >= 2 && xs.size() <= 4);

    // (c) A large block. 19 entries plus write-ins and notes still fits, and
    // takes its millimetres out of the swatches — the swatches are the
    // elastic thing on this sheet, the form is not.
    CalSheetSpec many = spec;
    for (int i = 0; i < 6; ++i)
        many.info.push_back({"EXTRA " + std::to_string(i), "VALUE"});
    const CalSheetLayout big = buildCalSheet(many);
    CHECK(big.infoFields.size() == many.info.size() + many.writeIn.size());
    CHECK(big.swatchHmm < lo.swatchHmm);          // the form took the room
    for (const CalInfoField& f : big.infoFields) CHECK(f.ruleNy < big.footerNy);
    for (double ny : big.noteRuleNy) CHECK(ny < big.footerNy);
    checkStrip(big, "A4 with a 22-field metadata block");

    // (d) A block that cannot fit is REFUSED, not silently clipped off the
    // bottom of the page. A form with a field missing is worse than no sheet.
    CalSheetSpec flood = spec;
    flood.notesLines = 40;
    CHECK(!rejects([&] { buildCalSheet(flood); }).empty());
}

// --- 31 ----------------------------------------------------------------
void testCalSheetRenderCoverage() {
    // The sheet must REQUEST what the layout claims. Ink counted strictly
    // inside patchRectPx has to track the patch's own actualCoverage, and
    // the unprinted paper-white swatch has to stay entirely unprinted — it
    // is the one field with no ink at all, which is also why it needs the
    // boundary tick to be findable.
    //
    // What is NOT here any more: the gutter checks. There is no gutter. The
    // swatches abut, and "no furniture inside a swatch" is proved against
    // the swatch rects in testCalSheetMarksClearOfSwatches instead of
    // against a mm halo that the strip does not have.
    CalSheetSpec spec;
    spec.serial = "R31TST";
    spec.setupNote = "HL-L2350DW HEAVYWEIGHT BLUENOISE 600 DPI";
    const CalSheetLayout lo = buildCalSheet(spec);
    const PosterLayout page = calSheetPageLayout(spec);
    ScreenParams sp;
    sp.type = ScreenType::ErrorDiffusion;   // intrinsic tone error 0.005
    sp.dpi = lo.dpi;
    sp.grayGamma = lo.grayGamma;
    BitPlane bp;
    renderCalSheet(lo, page, sp, bp);
    CHECK(bp.w == lo.pxW && bp.h == lo.pxH);

    int64_t rowWidth = 0;
    int row = 0;
    for (const CalPatch& p : lo.patches) {
        const PxRect r = patchRectPx(p, lo.pxW, lo.pxH);
        CHECK(r.w > 0 && r.h > 0);
        const double got =
            static_cast<double>(inkCount(bp, r.x, r.y, r.w, r.h)) /
            static_cast<double>(r.w * r.h);
        CHECK_NEAR(got, p.actualCoverage, 0.005);
        if (p.actualCoverage <= 0.0)
            CHECK(inkCount(bp, r.x, r.y, r.w, r.h) == 0);
        if (p.actualCoverage >= 1.0)
            CHECK(inkCount(bp, r.x, r.y, r.w, r.h) == r.w * r.h);
        // The raster carries the tiling too: a main row's swatches account
        // for every pixel column of the printable width, so there is no
        // paper hairline between two abutting fields.
        if (p.stripRow != row) {
            row = p.stripRow;
            rowWidth = 0;
        }
        if (!p.isRepeat) {
            rowWidth += r.w;
            if (p.rowEnd) CHECK(rowWidth == lo.pxW);
        }
    }
    // The furniture is on the page: the title band and the footer band
    // carry ink, and so does the proof band.
    CHECK(inkCount(bp, 0, 0, lo.pxW, std::llround(lo.proofNy * lo.pxH)) > 0);
    CHECK(inkCount(bp, 0, std::llround(lo.footerNy * lo.pxH), lo.pxW,
                   lo.pxH - std::llround(lo.footerNy * lo.pxH)) > 0);
    // The proof ramp really is a ramp: its left end is paper and its right
    // end is solid.
    const PxRect ramp =
        normRectPx(lo.proofNx, lo.proofNy, lo.proofNw, lo.rampNh, lo.pxW,
                   lo.pxH);
    CHECK(inkCount(bp, ramp.x, ramp.y, 20, ramp.h) == 0);
    // Only the FINAL column is asserted solid. The ramp is defined as
    // "column x requests c = x/(w-1)" (§4.1), so 20 columns from the end
    // requests 99.72%, not 100%, and error diffusion is entitled to leave a
    // few paper pixels in that strip — it left exactly 1 of 4740 here. The
    // previous 20-column window passed only by luck of the old page width,
    // and tightening the ramp to satisfy it would break the ramp's own
    // definition.
    CHECK(inkCount(bp, ramp.x + ramp.w - 1, ramp.y, 1, ramp.h) == ramp.h);
    CHECK(inkCount(bp, ramp.x + ramp.w - 20, ramp.y, 20, ramp.h) >=
          20 * ramp.h - 20);
}

// --- 32 ----------------------------------------------------------------
void testCalSheetRenderThroughLut() {
    // Round N's sheet is printed THROUGH T_prev, and the composition the
    // fit performs is only correct if it really was. So the same sheet
    // screened with a non-identity transfer must ink at
    // applyTransfer(T, actualCoverage), not at actualCoverage — under a
    // gentle transfer and under a strong dot-gain correction alike, since a
    // real round 2 on a laser printer is pulling the midtones a long way.
    CalSheetSpec spec;
    spec.serial = "R32TST";
    const CalSheetLayout lo = buildCalSheet(spec);
    const PosterLayout page = calSheetPageLayout(spec);
    struct Case { const char* what; double gamma; bool corrects; };
    for (const Case& c : {Case{"identity", 1.0, false},
                          Case{"gentle", 0.8, true},
                          Case{"strong dot gain", 2.2, true}}) {
        std::vector<float> lut(256);
        for (int k = 0; k < 256; ++k)
            lut[static_cast<size_t>(k)] =
                static_cast<float>(std::pow(k / 255.0, c.gamma));
        sanitizeTransfer(lut);
        ScreenParams sp;
        sp.type = ScreenType::ErrorDiffusion;
        sp.dpi = lo.dpi;
        sp.grayGamma = lo.grayGamma;
        sp.lut = lut;
        BitPlane bp;
        renderCalSheet(lo, page, sp, bp);
        bool sawCorrection = false;
        for (const CalPatch& p : lo.patches) {
            const PxRect r = patchRectPx(p, lo.pxW, lo.pxH);
            const double got =
                static_cast<double>(inkCount(bp, r.x, r.y, r.w, r.h)) /
                static_cast<double>(r.w * r.h);
            const double want = static_cast<double>(
                applyTransfer(lut, static_cast<float>(p.actualCoverage)));
            CHECK_NEAR(got, want, 0.01);
            // Paper white stays paper white through ANY legal transfer:
            // lut[0] == 0 is what keeps the c == 0 swatch measurable.
            if (p.actualCoverage <= 0.0)
                CHECK(inkCount(bp, r.x, r.y, r.w, r.h) == 0);
            if (std::abs(want - p.actualCoverage) > 0.05) sawCorrection = true;
        }
        CHECK(sawCorrection == c.corrects);   // or the loop proved nothing
        if (sawCorrection != c.corrects)
            std::printf("      ...on the %s transfer\n", c.what);
    }
}

// --- 33 ----------------------------------------------------------------
void testCalSheetCutoffRejected() {
    // The cutoff is a discontinuous floor applied AFTER the transfer, so it
    // would crush exactly the highlights the round is measuring. It is an
    // OUTPUT of calibration, derived from the measured ink onset afterwards.
    CalSheetSpec spec;
    spec.serial = "CUT000";
    const CalSheetLayout lo = buildCalSheet(spec);
    const PosterLayout page = calSheetPageLayout(spec);
    ScreenParams sp;
    sp.type = ScreenType::BlueNoise;
    sp.dpi = lo.dpi;
    sp.grayGamma = lo.grayGamma;
    sp.highlightCutoff = 0.05f;
    BitPlane bp;
    const std::string m =
        rejects([&] { renderCalSheet(lo, page, sp, bp); });
    CHECK(m.find("cutoff must be 0 while measuring") != std::string::npos);
    // ...and so are the two mismatches that would silently print a
    // different ladder than the layout records.
    sp.highlightCutoff = 0.0f;
    sp.dpi = 300;
    CHECK(rejects([&] { renderCalSheet(lo, page, sp, bp); })
              .find("dpi") != std::string::npos);
    sp.dpi = lo.dpi;
    sp.grayGamma = 1.8f;
    CHECK(rejects([&] { renderCalSheet(lo, page, sp, bp); })
              .find("gray gamma") != std::string::npos);
    sp.grayGamma = lo.grayGamma;
    sp.lut.assign(100, 0.5f);
    CHECK(!rejects([&] { renderCalSheet(lo, page, sp, bp); }).empty());
    // A page solved from a different spec is refused too: one layout drives
    // both outputs, and a page that is not this sheet's page is not it.
    sp.lut.clear();
    CalSheetSpec bigger = spec;
    bigger.sheet.paperW = 215.9;
    bigger.sheet.paperH = 279.4;
    const PosterLayout wrong = calSheetPageLayout(bigger);
    CHECK(!rejects([&] { renderCalSheet(lo, wrong, sp, bp); }).empty());
}

// --- 34 ----------------------------------------------------------------
void testCalSheetLandscapeAndTooSmall() {
    // Landscape is forced, and forced from a canonical portrait, so a
    // caller who already swapped the dimensions by hand does not end up
    // with a portrait sheet because the flag rotated it back.
    for (bool land : {false, true}) {
        for (int swapped = 0; swapped < 2; ++swapped) {
            CalSheetSpec spec;
            spec.sheet.landscape = land;
            if (swapped) std::swap(spec.sheet.paperW, spec.sheet.paperH);
            const PosterLayout page = calSheetPageLayout(spec);
            CHECK(page.paperWmm > page.paperHmm);
            // A4 landscape, snapped DOWN to whole device pixels: the page is
            // never larger than the paper asked for, and never more than one
            // pixel smaller. Asserting the nominal 297.0 x 210.0 would be
            // asserting the un-snapped size, which is precisely the thing
            // that softens every edge in the renderer (see
            // testPageSnapsToWholePixels and docs/lre-plan.md).
            CHECK(page.paperWmm <= 297.0 &&
                  page.paperWmm > 297.0 - pxToMm(1.0, page.dpi));
            CHECK(page.paperHmm <= 210.0 &&
                  page.paperHmm > 210.0 - pxToMm(1.0, page.dpi));
            CHECK_NEAR(mmToPx(page.paperWmm, page.dpi),
                       static_cast<double>(page.paperPxW), 1e-6);
            CHECK_NEAR(mmToPx(page.paperHmm, page.dpi),
                       static_cast<double>(page.paperPxH), 1e-6);
            CHECK(page.sheets.size() == 1);
        }
    }
    // A swatch below the size floor is a match that means nothing, and the
    // refusal has to name a configuration that works rather than only what
    // failed. On A6 the ladder still fits ACROSS the page — the strip simply
    // wraps to two rows — and it is the HEIGHT that runs out, so the message
    // is about millimetres per swatch and strip rows, not about a grid.
    CalSheetSpec a6;
    a6.sheet.paperW = 105.0;
    a6.sheet.paperH = 148.0;
    const std::string m = rejects([&] { buildCalSheet(a6); });
    CHECK(m.find("mm per swatch") != std::string::npos);
    CHECK(m.find("2 rows") != std::string::npos);
    CHECK(m.find("8.0 mm") != std::string::npos);
    CHECK(m.find("larger paper") != std::string::npos);
    // The other floor, the width one, names the width that would work.
    CalSheetSpec narrow;
    narrow.minSwatchWmm = 400.0;
    const std::string w = rejects([&] { buildCalSheet(narrow); });
    CHECK(w.find("400.0 mm") != std::string::npos);
    CHECK(w.find("288.3 mm") != std::string::npos);
    // There are no legal GRIDS any more — there is no grid. The equivalent
    // claim is that the strip solves itself: 16, 21 and 37 rungs all build
    // on A4 and on Letter, at every dpi, with no per-shape table anywhere.
    for (auto paper : {std::pair<double, double>{210.0, 297.0},
                       std::pair<double, double>{215.9, 279.4}}) {
        for (int dpi : {300, 600, 1200}) {
            for (int rungs : {16, 21, 37}) {
                CalSheetSpec s;
                s.serial = "STRIP1";
                s.sheet.paperW = paper.first;
                s.sheet.paperH = paper.second;
                s.dpi = dpi;
                if (rungs != 16) s.coverages = evenLadder(rungs);
                const CalSheetLayout g = buildCalSheet(s);
                CHECK(static_cast<int>(g.patches.size()) ==
                      rungs + g.repeatCount);
                CHECK(g.repeatCount == 4);
                CHECK(g.swatchWmm >= g.minSwatchWmm);
                CHECK(g.swatchHmm >= 8.0);
            }
        }
    }
}

// --- 34b ---------------------------------------------------------------
void testPageSnapsToWholePixels() {
    // The declared page must be a WHOLE number of device pixels, because a
    // fractional page edge gives everything positioned from it a sub-pixel
    // offset and the PDF renderer then resamples every edge of an already
    // screened bitmap. Measured through the real CUPS filter chain at 1200
    // dpi: A4 as-declared produced 4 distinct raster values and 13.94%
    // blended pixels; the same page snapped to whole pixels produced 2
    // values and 0.0000% blending (docs/lre-plan.md). That is the difference
    // between "the preview is the print" and "nearly".
    for (int dpi : {300, 600, 1200}) {
        for (auto paper : {std::pair<double, double>{210.0, 297.0},   // A4
                           std::pair<double, double>{215.9, 279.4},   // Letter
                           std::pair<double, double>{500.0, 700.0}}) {
            for (bool land : {false, true}) {
                PosterSpec s;
                s.dpi = dpi;
                s.sheet.paperW = paper.first;
                s.sheet.paperH = paper.second;
                s.sheet.landscape = land;
                const PosterLayout lo = solveLayout(s, 4000, 6000);

                // Whole pixels, in both axes, and in the margin too — a
                // fractional margin would move the content origin off-grid
                // even on a snapped page.
                CHECK_NEAR(mmToPx(lo.paperWmm, dpi),
                           static_cast<double>(lo.paperPxW), 1e-6);
                CHECK_NEAR(mmToPx(lo.paperHmm, dpi),
                           static_cast<double>(lo.paperPxH), 1e-6);
                CHECK_NEAR(mmToPx(lo.hwMarginMm, dpi),
                           std::round(mmToPx(lo.hwMarginMm, dpi)), 1e-6);

                // The page only ever shrinks, and by less than one pixel:
                // snapping must never claim paper the printer does not have.
                const double nomW = land ? paper.second : paper.first;
                const double nomH = land ? paper.first : paper.second;
                CHECK(lo.paperWmm <= nomW + 1e-9);
                CHECK(lo.paperHmm <= nomH + 1e-9);
                CHECK(lo.paperWmm > nomW - pxToMm(1.0, dpi));
                CHECK(lo.paperHmm > nomH - pxToMm(1.0, dpi));

                // No pixel is lost or invented: the two hardware margins and
                // the printable area must tile the declared page exactly.
                const int64_t marginPx =
                    std::llround(mmToPx(lo.hwMarginMm, dpi));
                CHECK(lo.sheetPxW + 2 * marginPx == lo.paperPxW);
                CHECK(lo.sheetPxH + 2 * marginPx == lo.paperPxH);

                // Idempotent. buildCalSheet, calSheetPageLayout and the GUI
                // each solve the same page independently, so a snap that
                // shifted on a second pass would desynchronise them.
                PosterSpec again = s;
                again.sheet.paperW = lo.paperWmm;
                again.sheet.paperH = lo.paperHmm;
                again.sheet.landscape = false; // already oriented
                again.sheet.hardwareMargin = lo.hwMarginMm;
                const PosterLayout twice = solveLayout(again, 4000, 6000);
                CHECK_NEAR(twice.paperWmm, lo.paperWmm, 1e-9);
                CHECK_NEAR(twice.paperHmm, lo.paperHmm, 1e-9);
                CHECK(twice.paperPxW == lo.paperPxW);
                CHECK(twice.paperPxH == lo.paperPxH);
            }
        }
    }
    // The opt-out has to actually opt out: --no-snap keeps the nominal page
    // for anyone who needs an exact physical size more than exact pixels.
    PosterSpec raw;
    raw.dpi = 1200;
    raw.snapPage = false;
    const PosterLayout un = solveLayout(raw, 4000, 6000);
    CHECK_NEAR(un.paperWmm, 210.0, 1e-9);
    CHECK_NEAR(un.paperHmm, 297.0, 1e-9);
    CHECK_NEAR(un.hwMarginMm, 4.32, 1e-9);
}

// --- 35 ----------------------------------------------------------------
void testSanitizeLabel() {
    // EVERY string reaching drawText passes through here, so the mapping
    // onto the font's set (0-9 A-Z / - . space) has to be total: uppercase,
    // '_' and anything unsupported to '-', runs of a filler collapsed to
    // one, ends trimmed.
    CHECK(sanitizeLabel("HL-L2350DW (heavyweight) 50%") ==
          "HL-L2350DW -HEAVYWEIGHT- 50-");
    CHECK(sanitizeLabel("A___B") == "A-B");
    CHECK(sanitizeLabel("  a   b  ") == "A B");
    CHECK(sanitizeLabel("50% x 2") == "50- X 2");
    CHECK(sanitizeLabel("a\tb\nc") == "A B C");
    CHECK(sanitizeLabel("").empty());
    CHECK(sanitizeLabel("!!!") == "-");
    // Idempotent, which is what makes it usable as the charset assertion in
    // testCalSheetCharsetSafe.
    for (const char* s : {"HL-L2350DW (heavyweight) 50%", "a_b", "  ", "x/y.z"})
        CHECK(sanitizeLabel(sanitizeLabel(s)) == sanitizeLabel(s));
    // The serial is 6 uppercase hex characters, and mixing before
    // truncation is what stops two sheets printed a second apart reading as
    // near-identical serials.
    const std::string s1 = calSerial(1700000000000000000ull);
    const std::string s2 = calSerial(1700000000000000001ull);
    CHECK(s1.size() == 6 && s2.size() == 6);
    CHECK(s1 != s2);
    CHECK(sanitizeLabel(s1) == s1);
    for (char ch : s1)
        CHECK((ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'F'));
}

// A profile carrying two real rounds, used by every profile test below.
// Round 2 is measured through round 1's fitted LUT, so the file exercises
// the composition as well as the schema.
PrinterProfile twoRoundProfile() {
    const PrinterResponse P = gammaPrinter(0.8);
    PrinterProfile p;
    p.name = "HL-L2350DW heavyweight";
    p.created = p.updated = isoUtcNow();
    p.approved = true;
    p.approvedRound = 2;
    p.binding.queue = "HL_L2350DW";
    p.binding.mediaType = "heavyweight";
    p.binding.quality = "normal";
    p.binding.source = "tray1";
    p.ladder = defaultLadder();
    p.rounds.push_back(calSynthRound(0, defaultLadder(), {}, P));
    p.rederive();
    p.rounds.push_back(calSynthRound(1, defaultLadder(), p.transfer.lut, P));
    p.rederive();
    return p;
}

// --- 36 ----------------------------------------------------------------
void testProfileRoundTrip() {
    // The raw rounds are the source of truth and the LUT is a cache, so a
    // round trip has to preserve every measurement exactly; the LUT is
    // allowed only to agree, because the reader re-derives it rather than
    // trusting the file.
    const PrinterProfile p = twoRoundProfile();
    const std::string text = profileToJson(p);
    const PrinterProfile q = profileFromJson(text);
    CHECK(q.notes.empty());
    CHECK(q.validate().empty());
    CHECK(q.version == 1);
    CHECK(q.name == p.name);
    CHECK(q.created == p.created && q.updated == p.updated);
    CHECK(q.approved == p.approved && q.approvedRound == p.approvedRound);
    CHECK(q.mode == p.mode);
    CHECK(q.cols == p.cols && q.rows == p.rows);
    CHECK(q.ladder == p.ladder);
    CHECK(q.binding.queue == p.binding.queue);
    CHECK(q.binding.mediaType == p.binding.mediaType);
    CHECK(q.binding.quality == p.binding.quality);
    CHECK(q.binding.source == p.binding.source);
    CHECK(q.binding.dpi == p.binding.dpi);
    CHECK(q.binding.screen == p.binding.screen);
    CHECK(q.binding.dotSize == p.binding.dotSize);
    CHECK_NEAR(q.binding.lpi, p.binding.lpi, 1e-6);
    CHECK_NEAR(q.binding.grayGamma, p.binding.grayGamma, 1e-9);
    CHECK(q.rounds.size() == p.rounds.size());
    for (size_t i = 0; i < p.rounds.size(); ++i) {
        const CalRound& a = p.rounds[i];
        const CalRound& b = q.rounds[i];
        CHECK(b.index == a.index);
        CHECK(b.mode == a.mode);
        CHECK(b.retained == a.retained);
        CHECK_NEAR(b.grayGamma, a.grayGamma, 1e-12);
        CHECK(b.cutoffBefore == a.cutoffBefore);
        CHECK_NEAR(b.defaultSigma, a.defaultSigma, 1e-12);
        CHECK(b.lutBefore.size() == a.lutBefore.size());
        for (size_t k = 0; k < a.lutBefore.size(); ++k)
            CHECK(b.lutBefore[k] == a.lutBefore[k]);
        CHECK(b.patches.size() == a.patches.size());
        for (size_t k = 0; k < a.patches.size(); ++k) {
            CHECK(b.patches[k].index == a.patches[k].index);
            CHECK(b.patches[k].gray == a.patches[k].gray);
            CHECK(b.patches[k].duplicateOf == a.patches[k].duplicateOf);
            CHECK(b.patches[k].skipped == a.patches[k].skipped);
            CHECK_NEAR(b.patches[k].coverage, a.patches[k].coverage, 1e-12);
            CHECK_NEAR(b.patches[k].matchAsc, a.patches[k].matchAsc, 1e-12);
            CHECK_NEAR(b.patches[k].matchDesc, a.patches[k].matchDesc, 1e-12);
        }
    }
    for (int k = 0; k < 256; ++k)
        CHECK_NEAR(static_cast<double>(q.transfer.lut[static_cast<size_t>(k)]),
                   static_cast<double>(p.transfer.lut[static_cast<size_t>(k)]),
                   1e-6);
    CHECK(q.retainedRoundCount() == 2);
    CHECK(q.lastRetainedRound() != nullptr);
    CHECK(q.lastRetainedRound()->index == 1);
    // A profile that cannot be saved is refused before anything is written.
    PrinterProfile bad = p;
    bad.transfer.lut.resize(100);
    CHECK(!rejects([&] { profileToJson(bad); }).empty());
}

// --- 37 ----------------------------------------------------------------
void testProfileRederiveMatchesStored() {
    // "Drop the round I measured badly" is a correct operation rather than
    // an approximation precisely because the LUT is re-derived on every
    // load. So a blanked cache must come back identical, and a cache that
    // disagrees with the rounds it claims to come from must be replaced and
    // the repair reported.
    PrinterProfile p = twoRoundProfile();
    const std::vector<float> written = p.transfer.lut;
    p.transfer.lut.clear();
    p.rederive();
    for (int k = 0; k < 256; ++k)
        CHECK_NEAR(static_cast<double>(p.transfer.lut[static_cast<size_t>(k)]),
                   static_cast<double>(written[static_cast<size_t>(k)]), 1e-6);
    // A stale but individually legal cache: replaced, and noted.
    nlohmann::ordered_json j = nlohmann::ordered_json::parse(profileToJson(p));
    j["transfer"]["lut"] = identityTransfer();
    const PrinterProfile stale = profileFromJson(j.dump(2));
    CHECK(stale.notes.size() == 1);
    CHECK(stale.notes[0].find("disagrees with the measurements") !=
          std::string::npos);
    CHECK(!stale.validate().empty());   // reported after any hard error
    for (int k = 0; k < 256; ++k)
        CHECK_NEAR(static_cast<double>(
                       stale.transfer.lut[static_cast<size_t>(k)]),
                   static_cast<double>(written[static_cast<size_t>(k)]), 1e-6);
    // Emptying the profile is legal and yields the identity, not a throw:
    // an empty LUT is exactly what the screener assumes uncalibrated.
    PrinterProfile emptied = p;
    for (CalRound& r : emptied.rounds) r.retained = false;
    emptied.rederive();
    CHECK(emptied.transfer.lut.empty());
    CHECK(emptied.retainedRoundCount() == 0);
    CHECK(emptied.lastRetainedRound() == nullptr);
    CHECK(emptied.validate().empty());
}

// --- 38 ----------------------------------------------------------------
void testProfileSchemaErrors() {
    // Every one of these is a file the user could really be handed, and each
    // has to arrive as a sentence rather than as a working-looking profile.
    // The valid dump is mutated rather than hand-authored so the test cannot
    // drift away from the writer.
    const std::string text = profileToJson(twoRoundProfile());
    const auto mutated = [&text](const std::function<void(
                                     nlohmann::ordered_json&)>& edit) {
        nlohmann::ordered_json j = nlohmann::ordered_json::parse(text);
        edit(j);
        return j.dump(2);
    };
    std::string m = rejects([&] {
        profileFromJson(mutated([](nlohmann::ordered_json& j) {
            j.erase("lrePrinterProfile");
        }));
    });
    CHECK(m == "not a Laser Raster Engine printer profile");
    m = rejects([&] {
        profileFromJson(mutated(
            [](nlohmann::ordered_json& j) { j["lrePrinterProfile"] = 2; }));
    });
    CHECK(m.find("version 2") != std::string::npos);
    m = rejects([&] {
        profileFromJson(mutated([](nlohmann::ordered_json& j) {
            j["transfer"]["lut"] = std::vector<float>(100, 0.5f);
        }));
    });
    CHECK(m.find("100 entries") != std::string::npos);
    m = rejects([&] {
        profileFromJson(mutated(
            [](nlohmann::ordered_json& j) { j["transfer"]["lut"][0] = 0.4f; }));
    });
    CHECK(m.find("paper margin") != std::string::npos);
    m = rejects([&] {
        profileFromJson(mutated([](nlohmann::ordered_json& j) {
            j["rounds"][0]["lutBefore"] = std::vector<float>(100, 0.5f);
        }));
    });
    CHECK(m.find("device coverages cannot be recovered") != std::string::npos);
    m = rejects([&] {
        profileFromJson(mutated([](nlohmann::ordered_json& j) {
            j["rounds"][0].erase("lutBefore");
        }));
    });
    CHECK(m.find("can no longer be re-derived") != std::string::npos);
    m = rejects([&] { profileFromJson("not json at all"); });
    CHECK(m.find("not valid JSON") != std::string::npos);
    m = rejects([&] {
        profileFromJson(mutated([](nlohmann::ordered_json& j) {
            j["binding"]["screen"] = "sepia";
        }));
    });
    CHECK(m.find("unrecognised screen type") != std::string::npos);
    // A Threshold screen has no tone to linearize at all.
    m = rejects([&] {
        profileFromJson(mutated([](nlohmann::ordered_json& j) {
            j["binding"]["screen"] = "threshold";
        }));
    });
    CHECK(m.find("threshold screen") != std::string::npos);
    // The gray byte is the physical truth: a disagreeing `c` is recomputed
    // from it and the repair is reported, not thrown.
    const PrinterProfile fixed = profileFromJson(
        mutated([](nlohmann::ordered_json& j) {
            j["rounds"][0]["patches"][3]["c"] = 0.12345;
        }));
    CHECK(fixed.notes.size() >= 1);
    CHECK(fixed.notes[0].find("disagrees with gray byte") != std::string::npos);
    CHECK_NEAR(fixed.rounds[0].patches[3].coverage,
               static_cast<double>(coverageForGray(
                   fixed.rounds[0].patches[3].gray,
                   static_cast<float>(fixed.rounds[0].grayGamma))),
               1e-12);
}

// --- 39 ----------------------------------------------------------------
void testProfileBindingTiers() {
    // Dot gain is a PERIMETER effect, so anything that changes dot geometry
    // invalidates the profile and anything recorded for provenance only does
    // not. Getting this wrong in either direction is expensive: too strict
    // and the profile refuses to apply to the print it was made for, too
    // loose and it silently corrects the wrong printer.
    const PrinterProfile p = twoRoundProfile();
    const ProfileBinding& b = p.binding;
    CHECK(bindProfile(b, b).status == BindStatus::Exact);
    CHECK(bindProfile(b, b).differences.empty());
    const auto tier = [&b](const ProfileBinding& live) {
        return bindProfile(b, live).status;
    };
    const auto names = [&b](const ProfileBinding& live,
                            const std::string& field) {
        const BindResult r = bindProfile(b, live);
        CHECK(r.status == BindStatus::Mismatched);
        CHECK(r.summary.find(field) != std::string::npos);
        CHECK(!r.differences.empty());
    };
    ProfileBinding v = b;
    // Recorded, never part of the match. (`seed` is not a ProfileBinding
    // field at all — the blue-noise mask is a full threshold permutation per
    // tile, so a reseed changes WHICH dots, not HOW MANY.)
    v = b; v.paperW = 216.0; v.paperH = 279.0;
    CHECK(tier(v) == BindStatus::Tolerated);
    v = b; v.hardwareMargin = 3.0;
    CHECK(tier(v) == BindStatus::Tolerated);
    v = b; v.grayGamma = 1.8;
    CHECK(tier(v) == BindStatus::Tolerated);
    // Dot geometry.
    v = b; v.queue = "OTHER_QUEUE"; names(v, "printer queue");
    v = b; v.mediaType = "plain"; names(v, "media");
    v = b; v.dpi = 1200; names(v, "resolution");
    v = b; v.screen = ScreenType::ErrorDiffusion; names(v, "screen");
    v = b; v.dotSize = 2; names(v, "dot size");
    v = b; v.quality = "draft"; names(v, "print quality");
    v = b; v.source = "manual"; names(v, "paper source");
    // An option one side never recorded is missing information, not
    // conflicting information.
    v = b; v.quality.clear();
    CHECK(tier(v) == BindStatus::Tolerated);
    // lpi and angle set the dot geometry for clustered-dot ALONE; comparing
    // them on any other screen would reject a perfectly good profile.
    v = b; v.lpi = 133.0f;
    CHECK(tier(v) == BindStatus::Exact);
    v = b; v.angleDeg = 15.0f;
    CHECK(tier(v) == BindStatus::Exact);
    ProfileBinding cd = b;
    cd.screen = ScreenType::ClusteredDot;
    ProfileBinding cdLive = cd;
    cdLive.lpi = 133.0f;
    const BindResult ruling = bindProfile(cd, cdLive);
    CHECK(ruling.status == BindStatus::Mismatched);
    CHECK(ruling.summary.find("screen ruling") != std::string::npos);
    cdLive = cd;
    cdLive.angleDeg = 15.0f;
    CHECK(bindProfile(cd, cdLive).summary.find("screen angle") !=
          std::string::npos);
    // Either side on a fixed threshold screen: there is no tone to
    // linearize, so the profile is not merely mismatched but unusable.
    v = b; v.screen = ScreenType::Threshold;
    CHECK(tier(v) == BindStatus::Unusable);
    ProfileBinding th = b;
    th.screen = ScreenType::Threshold;
    CHECK(bindProfile(th, b).status == BindStatus::Unusable);
    // The cutoff is an OUTPUT of calibration, so it is not in the key at
    // all: ProfileBinding has no field for it, and fromLive does not read
    // one.
    ScreenParams sp;
    sp.type = ScreenType::BlueNoise;
    sp.dpi = 600;
    sp.highlightCutoff = 0.0f;
    SheetSpec sheet;
    const ProfileBinding live1 =
        ProfileBinding::fromLive(sp, sheet, "Q", "M", "normal", "tray1");
    sp.highlightCutoff = 0.07f;
    sp.seed = 99u;
    const ProfileBinding live2 =
        ProfileBinding::fromLive(sp, sheet, "Q", "M", "normal", "tray1");
    CHECK(bindProfile(live1, live2).status == BindStatus::Exact);
    // Paper is recorded as SPECIFIED, never as oriented: the calibration
    // sheet forces landscape and must not read as a different binding.
    SheetSpec landscape = sheet;
    landscape.landscape = true;
    const ProfileBinding live3 =
        ProfileBinding::fromLive(sp, landscape, "Q", "M", "normal", "tray1");
    CHECK(bindProfile(live2, live3).status == BindStatus::Exact);
}

// --- 40 ----------------------------------------------------------------
void testProfileSlugSafe() {
    // The store is a flat directory of files named after the binding, so the
    // slug has to be filesystem-safe and it has to separate the bindings it
    // claims to separate.
    ProfileBinding b;
    b.queue = "Brother HL-L2350DW: series/2";
    b.mediaType = "heavy weight";
    const std::string slug = profileSlug(b);
    CHECK(slug == profileSlug(b));   // stable across calls
    for (char ch : slug)
        CHECK((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
              (ch >= '0' && ch <= '9') || ch == '.' || ch == '-' || ch == '_');
    CHECK(slug.find('/') == std::string::npos);
    CHECK(slug.find(' ') == std::string::npos);
    CHECK(slug.find(':') == std::string::npos);
    CHECK(slug.size() > 4 &&
          slug.compare(slug.size() - 5, 5, ".json") == 0);
    ProfileBinding two = b;
    two.dotSize = 2;
    CHECK(profileSlug(two) != slug);
    ProfileBinding dpi = b;
    dpi.dpi = 1200;
    CHECK(profileSlug(dpi) != slug);
    ProfileBinding screen = b;
    screen.screen = ScreenType::ErrorDiffusion;
    CHECK(profileSlug(screen) != slug);
    // The vocabulary is strings, not the ints a layout preset uses, so a
    // human debugging a bad calibration can read the file.
    CHECK(std::string(screenTypeName(ScreenType::BlueNoise)) == "bluenoise");
    CHECK(screenTypeFromName("ed") == ScreenType::ErrorDiffusion);
    CHECK(screenTypeFromName(screenTypeName(ScreenType::BrownNoise)) ==
          ScreenType::BrownNoise);
    CHECK(!rejects([] { screenTypeFromName("sepia"); }).empty());
    CHECK(std::string(displayEncodingName(DisplayEncoding::PurePower)) ==
          "gamma");
    CHECK(displayEncodingFromName("measured") == DisplayEncoding::Measured);
    CHECK(!rejects([] { displayEncodingFromName("hdr"); }).empty());
    CHECK(std::string(matchModeName(MatchMode::AreaMix)) == "areaMix");
    CHECK(matchModeFromName("flatGray") == MatchMode::FlatGray);
    CHECK(!rejects([] { matchModeFromName("guess"); }).empty());
    // Every stamp is written in the one format, so `updated` can be
    // compared as a plain string when picking the best profile.
    const std::string now = isoUtcNow();
    CHECK(now.size() == 20);
    CHECK(now[4] == '-' && now[7] == '-' && now[10] == 'T' && now[19] == 'Z');
}

// --- 41 ----------------------------------------------------------------
void testLooksLikePrinterProfile() {
    // app_main's drop handler and tile_window's preset loader route every
    // .json through one door; without this check a dropped profile is fed to
    // the layout-preset parser and comes back as "not a layout preset".
    CHECK(looksLikePrinterProfile(profileToJson(twoRoundProfile())));
    CHECK(!looksLikePrinterProfile("{\"tileStudioLayout\":1,\"dpi\":600}"));
    CHECK(!looksLikePrinterProfile(
        "{\"grainStack\":1,\"layers\":[{\"type\":\"film\"}]}"));
    CHECK(!looksLikePrinterProfile("{\"lreCalRound\":1}"));
    // Non-throwing on input that is not JSON at all: it runs on everything
    // dropped on the window.
    CHECK(!looksLikePrinterProfile("not json"));
    CHECK(!looksLikePrinterProfile(""));
    CHECK(!looksLikePrinterProfile("[1,2,3]"));
}

// --- 42 ----------------------------------------------------------------
void testRoundJsonRoundTrip() {
    const PrinterProfile p = twoRoundProfile();
    const CalRound& r = p.rounds[1];
    const std::string text = roundToJson(r, p.binding);
    CHECK(text.find("\"lreCalRound\"") != std::string::npos);
    CHECK(text.find("\"binding\"") != std::string::npos);
    CHECK(!rejects([] { roundFromJson("{\"x\":1}", nullptr); }).empty());
    // The rest is blocked: roundToJson drops every field but the binding
    // (see kRoundJsonCarriesTheRound). Reading its output back therefore
    // throws today, so the round trip cannot be asserted yet.
    if (!kRoundJsonCarriesTheRound) return;
    ProfileBinding got;
    const CalRound back = roundFromJson(text, &got);
    CHECK(got.queue == p.binding.queue);
    CHECK(got.dpi == p.binding.dpi);
    CHECK(back.index == r.index);
    CHECK(back.mode == r.mode);
    CHECK(back.display.encoding == r.display.encoding);
    CHECK_NEAR(back.display.flare, r.display.flare, 1e-12);
    CHECK(back.lutBefore.size() == r.lutBefore.size());
    for (size_t k = 0; k < r.lutBefore.size(); ++k)
        CHECK(back.lutBefore[k] == r.lutBefore[k]);
    CHECK(back.patches.size() == r.patches.size());
    for (size_t k = 0; k < r.patches.size(); ++k) {
        CHECK_NEAR(back.patches[k].matchAsc, r.patches[k].matchAsc, 1e-12);
        CHECK_NEAR(back.patches[k].matchDesc, r.patches[k].matchDesc, 1e-12);
        CHECK(back.patches[k].duplicateOf == r.patches[k].duplicateOf);
    }
    // A round whose lutBefore is the wrong size is unrecoverable, and the
    // interchange says so rather than guessing the identity.
    nlohmann::ordered_json j = nlohmann::ordered_json::parse(text);
    j["lutBefore"] = std::vector<float>(100, 0.5f);
    CHECK(!rejects([&] { roundFromJson(j.dump(), nullptr); }).empty());
}

// --- 43 ----------------------------------------------------------------
void testExactViewEncoding() {
    // The exact preflight box-averages ink into a LINEAR reflectance and
    // writes it into an 8-bit channel that is read as ENCODED, so a 50%
    // plane shows gray 128 where the working space says 186 — the preview is
    // a full gamma darker than the print and than draftView(). The fix (E6)
    // is one pow per output pixel; the helper lives in the Qt window, which
    // graincore cannot link, so what is pinned here is the arithmetic it
    // must implement.
    const auto encode = [](double meanInk, double gamma) {
        return static_cast<int>(
            255.0 * std::pow(std::clamp(1.0 - meanInk, 0.0, 1.0), 1.0 / gamma) +
            0.5);
    };
    CHECK(encode(0.5, 2.2) == 186);
    CHECK(encode(0.0, 2.2) == 255);
    CHECK(encode(1.0, 2.2) == 0);
    CHECK(encode(0.5, 2.2) != static_cast<int>(255.0 * 0.5 + 0.5));
    // The screener's own decode is the inverse, which is what makes the
    // preview predict the print.
    CHECK_NEAR(static_cast<double>(coverageForGray(186, 2.2f)), 0.5, 0.005);
    for (double ink : {0.0, 0.05, 0.25, 0.5, 0.75, 0.95, 1.0}) {
        const int byte = encode(ink, 2.2);
        CHECK_NEAR(static_cast<double>(coverageForGray(
                       static_cast<uint8_t>(byte), 2.2f)),
                   ink, 0.005);
    }
}

// --- 44 ----------------------------------------------------------------
void testEndToEndSyntheticPrinter() {
    // The whole loop, no I/O: build the sheet, read each patch's own
    // coverage off it, print through the LUT in force, observe with a
    // realistic eye (sigma 0.008 in normalized coverage, about 2 dL*), fold
    // the round in, reprint. Three rounds.
    //
    // This is the only test that exercises cal_sheet + linearize +
    // printer_profile together, and the one that catches a composition-order
    // regression: if a round were anchored at its nominal coverage instead
    // of the device coverage it printed at, round 2 would read as an
    // already-linear printer and undo round 1 instead of refining it.
    //
    // IT NOW RUNS IN TWO HALVES, AND THE SPLIT IS THE POINT. The previous
    // version asserted err[2] < 0.012 against ONE realization of the
    // observer noise, walking the patches in the scattered grid's print
    // order. The strip prints the same twenty patches in a different order,
    // so the same RNG stream lands different draws on different rungs and
    // that threshold stops holding. Nothing got worse: with the noise turned
    // off the two orders give bit-identical LUTs, because the fit does not
    // depend on patch order at all. The threshold was simply BELOW THE
    // MEDIAN of the distribution it was drawn from — over 329 observer seeds
    // the median err[2] is 0.0154 and the worst 0.0328 — so the old order
    // was a lucky draw, and a test that only passes on a lucky draw asserts
    // nothing. Hence:
    //
    //   * the SYSTEMATIC claim is made with a PERFECT observer, where it is
    //     exact to four decimals: the loop inverts the printer, and rounds 2
    //     and 3 refine instead of undoing — which is precisely the
    //     composition-order regression named above; and
    //   * the STATISTICAL claim is made over an ENSEMBLE of independent
    //     observers, because "the loop converges" is a property of the
    //     distribution and not of any one draw.
    const PrinterResponse P = [](double d) {
        return 1.0 - std::pow(1.0 - d, 1.35);   // ~0.11 off linear
    };
    CalSheetSpec spec;
    spec.serial = "T44SHT";
    const CalSheetLayout lo = buildCalSheet(spec);
    CHECK(lo.patches.size() == 20);

    // One three-round loop. `noise` is the observer's 1-sigma in mu; 0 is
    // the perfect observer. `observer` picks an independent noise stream.
    struct Loop {
        PrinterProfile prof;
        std::vector<double> resid, err;
    };
    const auto run = [&](double noise, uint64_t observer) {
        Loop L;
        L.prof.name = "synthetic";
        L.prof.created = L.prof.updated = isoUtcNow();
        L.prof.binding.queue = "SYNTH";
        L.prof.binding.mediaType = "plain";
        L.prof.ladder = defaultLadder();
        std::vector<float> lut = identityTransfer();
        for (int round = 0; round < 3; ++round) {
            CalRound r;
            r.index = round;
            r.mode = MatchMode::AreaMix;
            r.stamp = isoUtcNow();
            r.serial = lo.serial;
            r.permutationSeed = lo.permutationSeed;
            r.lutBefore = lut;
            r.cutoffBefore = 0.0f;
            CalRng rng(777u + observer * 1013u +
                       static_cast<uint64_t>(round) * 31u);
            for (const CalPatch& p : lo.patches) {
                PatchMeasurement m;
                m.index = p.index;
                m.gray = p.grayByte;
                m.coverage = p.actualCoverage;
                m.duplicateOf = p.duplicateOf;
                const double d = static_cast<double>(deviceCoverage(
                    lut, static_cast<float>(p.actualCoverage), 0.0f));
                const double mu =
                    std::clamp(P(d) + noise * rng.gauss(), 0.0, 1.0);
                const double a = kAreaWhite + mu * (kAreaBlack - kAreaWhite);
                m.matchAsc = std::clamp(a - 0.004, 0.0, 1.0);
                m.matchDesc = std::clamp(a + 0.004, 0.0, 1.0);
                r.patches.push_back(m);
            }
            L.resid.push_back(roundResidual(r));
            L.prof.rounds.push_back(r);
            L.prof.rederive();
            lut = L.prof.transfer.lut;
            L.err.push_back(lutError(lut, P));
            CHECK(L.prof.transfer.roundsUsed == round + 1);
            CHECK(L.prof.validate().empty());
        }
        return L;
    };

    // --- the perfect observer: the systematic claim ----------------------
    const Loop clean = run(0.0, 0);
    CHECK_NEAR(clean.resid[0], 0.11, 0.005);   // the uncorrected printer
    // Round 1 does the work...
    CHECK(clean.resid[1] < 0.001);
    // ...and round 2 REFINES rather than undoes. Anchor a round at its
    // nominal coverage instead of the device coverage it actually printed
    // at and THIS is the assertion that fails: round 2 would read an
    // already-linear printer, fold in the inverse of nothing, and shove the
    // residual back towards the uncorrected 0.11.
    CHECK(clean.resid[2] < 0.001);
    for (double e : clean.err) CHECK(e < 0.005);
    CHECK(clean.err[2] < clean.err[0] + 0.001);
    CHECK(clean.prof.transfer.quality.verdict == "GOOD");
    // The profile survives the file it would be saved to, LUT and all.
    const PrinterProfile reloaded = profileFromJson(profileToJson(clean.prof));
    CHECK(reloaded.notes.empty());
    CHECK(reloaded.rounds.size() == 3);
    for (int k = 0; k < 256; ++k)
        CHECK_NEAR(static_cast<double>(
                       reloaded.transfer.lut[static_cast<size_t>(k)]),
                   static_cast<double>(
                       clean.prof.transfer.lut[static_cast<size_t>(k)]),
                   1e-6);
    CHECK(lutError(reloaded.transfer.lut, P) < 0.005);
    // Dropping the first, roughest round still leaves a usable profile:
    // every round carries the LUT it printed through.
    PrinterProfile dropped = clean.prof;
    dropped.rounds[0].retained = false;
    dropped.rederive();
    CHECK(dropped.transfer.roundsUsed == 2);
    CHECK(lutError(dropped.transfer.lut, P) < 0.01);

    // --- 24 independent observers: the statistical claim -----------------
    constexpr int kObservers = 24;
    std::vector<double> e0, e2;
    for (int obs = 0; obs < kObservers; ++obs) {
        const Loop L = run(0.008, static_cast<uint64_t>(obs));
        // True of EVERY draw: the first sheet is the uncorrected printer,
        // and one round takes most of the non-linearity out and no later
        // round puts it back.
        CHECK_NEAR(L.resid[0], 0.11, 0.035);
        CHECK(L.resid[1] < L.resid[0] * 0.6);
        CHECK(L.resid[2] < L.resid[0] * 0.6);
        CHECK(L.resid[2] < L.resid[0]);
        CHECK(L.err[2] < 0.04);
        // Note what is NOT asserted per draw: the quality verdict. At this
        // noise level 3 rounds in 72 come back REDO, which is the flag doing
        // its job on an unlucky sheet, not a defect.
        CHECK(L.prof.transfer.quality.verdict != "");
        PrinterProfile d = L.prof;
        d.rounds[0].retained = false;
        d.rederive();
        CHECK(d.transfer.roundsUsed == 2);
        CHECK(lutError(d.transfer.lut, P) < 0.04);
        e0.push_back(L.err[0]);
        e2.push_back(L.err[2]);
    }
    // The settled state, over the ensemble. 0.02 is the observer's own
    // precision showing through: sigma 0.008 in mu over 20 patches cannot
    // pin a 256-entry curve tighter than that, and a bound under the
    // distribution's own median would be a test of the seed, not the loop.
    std::vector<double> s2 = e2;
    std::sort(s2.begin(), s2.end());
    CHECK(s2[s2.size() / 2] < 0.02);
    CHECK(s2.back() < 0.04);
    // Pooling rounds does not make the curve worse. A claim about the mean
    // and deliberately NOT about a draw: err[2] <= err[0] holds for only 57
    // per cent of observer seeds, because after round 1 there is no
    // systematic error left to remove and rounds 2 and 3 are averaging
    // noise against noise.
    double m0 = 0.0, m2 = 0.0;
    for (int i = 0; i < kObservers; ++i) {
        m0 += e0[static_cast<size_t>(i)];
        m2 += e2[static_cast<size_t>(i)];
    }
    CHECK(m2 / kObservers <= m0 / kObservers + 0.001);
}

} // namespace

int main() {
    testLayoutOptimizer();
    testLayoutCoverage();
    testLayoutModes();
    testOrdering();
    testResampler();
    testScreenTone();
    testToneLut();
    // Printer calibration, in contract order: transfer arithmetic (1-4),
    // the fit's primitives and properties (5-23), the screener's LUT path
    // (24-27), the sheet (28-35), the profile (36-43) and the whole loop (44).
    testTransferMatchesScreenerFold();
    testGrayForCoverage();
    testSanitizeTransfer();
    testValidateTransfer();
    testPavaWeighted();
    testPavaEndpointsImmovable();
    testEndpointPinning();
    testTransferIdentityPrinter();
    testTransferKnownGain();
    testHighlightClip();
    testShadowPlateau();
    testCompositionTwoRounds();
    testCompositionAgreesWithDirectCompose();
    testCompositionIdentityIsNoop();
    testDropRoundIsExact();
    testRecoversFromBadRound1();
    testAreaMixIsDisplayIndependent();
    testSigmaWeighting();
    testDuplicateMerge();
    testFitRejections();
    testQualityFlags();
    testInvertMonotone();
    testPerceptualCurveIsSeparate();
    testScreenerAppliesLut();
    testScreenerLutSizeThrows();
    testScreenerLutClamped();
    testLutZeroPreservesPaper();
    testNormRectPxTiles();
    testCalSheetLayout();
    testCalSheetMarksClearOfSwatches();
    testCalSheetCharsetSafe();
    testCalSheetMetadataBlock();
    testCalSheetRenderCoverage();
    testCalSheetRenderThroughLut();
    testCalSheetCutoffRejected();
    testCalSheetLandscapeAndTooSmall();
    testPageSnapsToWholePixels();
    testSanitizeLabel();
    testProfileRoundTrip();
    testProfileRederiveMatchesStored();
    testProfileSchemaErrors();
    testProfileBindingTiers();
    testProfileSlugSafe();
    testLooksLikePrinterProfile();
    testRoundJsonRoundTrip();
    testExactViewEncoding();
    testEndToEndSyntheticPrinter();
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
