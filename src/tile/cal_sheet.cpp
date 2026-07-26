#include "tile/cal_sheet.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <utility>

#include "io/pdf_io.h"
#include "screen/transfer.h"
#include "tile/marks.h"

namespace grain::tile {

const double kDefaultLadder[16] = {0.00, 0.02, 0.04, 0.07, 0.10, 0.15,
                                   0.20, 0.30, 0.40, 0.50, 0.60, 0.70,
                                   0.80, 0.90, 0.95, 1.00};

namespace {

// --- the sheet, in millimetres ----------------------------------------
// Everything here is physical and converted with mmToPx(), so 300 and 1200
// dpi and Letter come out right without a second table — unlike
// drawPixelGrid (tilerip/main.cpp:504-530), whose raw pixel constants
// silently assume 600 dpi.
constexpr double kTitleHmm = 9.0, kTitleCapMm = 4.5;
constexpr double kSetupHmm = 5.0, kSetupCapMm = 2.5;
constexpr double kRampHmm = 10.0, kCombHmm = 10.0;
constexpr double kCaptionCapMm = 2.5;
constexpr double kCaptionRuleMm = 0.8;   // tick rule under the comb
constexpr double kCaptionLeadMm = 0.3;   // leading inside the caption stack

// THE SWATCH STRIP STARTS AT THE TOP OF THE PRINTABLE AREA. NOT NEGOTIABLE,
// AND NOTHING IS EVER PLACED ABOVE IT.
//
// The strip exists to be held against something: a display showing the
// on-screen twin, another sheet, a physical step wedge. That only works if
// the swatches reach the paper's edge, so any band of text above them —
// title, setup line, proof ramp — defeats the entire layout by holding the
// tone away from the edge by its own height. Every one of those now stacks
// BELOW the strip, and the slack from the kMaxSwatchHmm cap falls below it
// too rather than being shared top and bottom: centring the block would
// walk the swatches back off the edge, which is the same bug wearing a
// smaller number.
//
// The residual gap is the printer's own unprintable border (4.32 mm on the
// HL-L2xxx, and no raster can cross it). Trim along the top edge of the
// strip and the cut edge lands exactly on the first swatch, giving a true
// zero-gap butt joint — which is why no trim mark, tick or rule is placed
// above the strip either: there is nothing up there to cut around.
constexpr double kStripYmm = 0.0;
constexpr double kFooterUpMm = 7.0;      // footer band top, from the bottom
constexpr double kFooterHmm = 6.0, kFooterCapMm = 2.5, kFooterPadMm = 0.5;
constexpr int kCombCells = 21;

// --- the label band, beneath each strip row ---------------------------
// Stacked downward from the swatch's bottom edge:
//   kTickOffsetMm of clear air, so no ink touches the measurement field
//   kTickArmMm    the boundary tick that says where one swatch ends
//   kLabelLeadMm  leading
//   kStepCapMm    the step number
//   kLabelLeadMm  leading                     } only when the nominal
//   kValueCapMm   the nominal coverage, "NN PCT" } coverage is printed
//   kLabelBotPadMm breathing room before the next row's swatch
constexpr double kTickOffsetMm = 0.8;
constexpr double kTickArmMm = 2.5;
constexpr double kTickThickMm = 0.25;
constexpr double kLabelLeadMm = 0.5;
constexpr double kStepCapMm = 2.6;
constexpr double kValueCapMm = 2.0;
constexpr double kLabelBotPadMm = 0.8;
// Type is centred in its swatch column and must not run into its
// neighbour's: a label wider than this fraction of the column is set
// smaller instead. Type is physical, so the shrink is computed in
// millimetres once here and not per renderer in pixels.
constexpr double kLabelFitFrac = 0.92;

// --- swatch sizing -----------------------------------------------------
// Below 8 mm tall a swatch is a line, not a field: the eye cannot adapt to
// it and the null it supports is worthless. Above 40 mm the extra paper
// buys nothing and the strip block starts to crowd the metadata, so the
// surplus becomes symmetric breathing space instead.
constexpr double kMinSwatchHmm = 8.0;
constexpr double kMaxSwatchHmm = 40.0;
// The repeat strip is deliberately SHORTER than the main strip. It is a
// consistency check, not a measurement ladder, and a strip the same height
// as the main one reads as a second ladder the observer must also match.
constexpr double kRepeatHFrac = 0.6;
constexpr double kRepeatGapMm = 5.0;

// --- the metadata block ------------------------------------------------
constexpr double kMetaGapMm = 4.0;        // air between strip and divider
constexpr double kMetaRuleMm = 0.25;
constexpr double kMetaHeadGapMm = 2.0;    // under the divider rule
constexpr double kMetaLabelCapMm = 1.8;
constexpr double kMetaValueCapMm = 2.6;
constexpr double kMetaLeadMm = 0.5;
constexpr double kMetaValueRuleGapMm = 0.4;
constexpr double kMetaRowGapMm = 2.2;
constexpr double kMetaGutterMm = 4.0;     // between field columns
constexpr int kMetaMaxCols = 4;           // 16 entries -> 4 x 4, still legible
constexpr double kNotesCapMm = 2.0;
constexpr double kNotesLeadMm = 1.2;
constexpr double kNotePitchMm = 7.0;      // handwriting needs the height
constexpr double kMetaBottomMm = 2.0;     // block foot above the footer band

// Furniture lines start here, not at x = 0: the printable edge is exactly
// where the engine's positional tolerance runs out, and a title whose
// first glyph is shaved reads as a defective print.
constexpr double kTextInsetMm = 2.0;

// One decimal, for error messages a user reads in a dialog. snprintf, not
// a stream: nothing in graincore may pull in <iostream>.
std::string fmt1(double v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.1f", v);
    return buf;
}

uint64_t splitmix64(uint64_t& state) {
    uint64_t z = (state += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

// FNV-1a. The serial is the thing the user can write on the sheet and read
// back, so it — not the clock — is what the repeat strip's order hangs off:
// two sheets with the same serial are the same sheet.
uint64_t hashString(const std::string& s) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : s) {
        h ^= c;
        h *= 1099511628211ull;
    }
    return h;
}

// Glyph scale for a physical cap height (marks.cpp:155-156). 7 rows tall.
int capScale(double capMm, int dpi) {
    return std::max(
        1, static_cast<int>(std::lround(mmToPx(capMm, dpi) / 7.0)));
}
int64_t textWidthPx(const std::string& s, int scale) {
    return 6LL * scale * static_cast<int64_t>(s.size());
}
int64_t textHeightPx(int scale) { return 7LL * scale; }

// The largest cap height at which `s` still fits inside `boxWmm`. drawText
// advances 6*scale px per glyph and stands 7*scale px tall
// (marks.cpp:98-108), so a cap of c mm is 6/7 * c mm wide per character —
// dpi-independent, which is the whole reason this is solved once in the
// layout instead of twice in the two renderers.
double capToFit(double capMm, const std::string& s, double boxWmm) {
    if (s.empty() || !(boxWmm > 0.0)) return capMm;
    const double maxCap = boxWmm * kLabelFitFrac * 7.0 /
                          (6.0 * static_cast<double>(s.size()));
    return std::min(capMm, maxCap);
}

// Height of one label band. The nominal caps are used, not the shrunk
// per-swatch ones, so every row on the sheet has the same band and the
// strip pitch stays uniform.
double labelBandMm(bool withValue) {
    double h = kTickOffsetMm + kTickArmMm + kLabelLeadMm + kStepCapMm;
    if (withValue) h += kLabelLeadMm + kValueCapMm;
    return h + kLabelBotPadMm;
}

// The metadata block's shape, solved from nothing but the counts. It is
// solved BEFORE the strip because the block's height is fixed by its
// content while the swatches take whatever is left — the swatches are the
// elastic thing on this sheet, the form is not.
struct MetaMetrics {
    int fields = 0;      // info entries + write-ins
    int cols = 0;
    int rows = 0;
    int notes = 0;
    double fieldRowMm = 0;
    double heightMm = 0; // divider to last rule; 0 when there is no block
};

MetaMetrics metaMetrics(size_t infoN, size_t writeN, int notesLines) {
    MetaMetrics m;
    m.fields = static_cast<int>(infoN + writeN);
    m.notes = std::max(0, notesLines);
    m.fieldRowMm = kMetaLabelCapMm + kMetaLeadMm + kMetaValueCapMm +
                   kMetaValueRuleGapMm + kMetaRuleMm + kMetaRowGapMm;
    if (m.fields <= 0 && m.notes <= 0) return m;
    if (m.fields > 0) {
        m.cols = std::min(kMetaMaxCols, m.fields);
        m.rows = (m.fields + m.cols - 1) / m.cols;
    }
    m.heightMm = kMetaRuleMm + kMetaHeadGapMm +
                 static_cast<double>(m.rows) * m.fieldRowMm;
    if (m.notes > 0)
        m.heightMm += kNotesCapMm + kNotesLeadMm +
                      static_cast<double>(m.notes) * kNotePitchMm;
    return m;
}

} // namespace

// --- the single rounding rule -----------------------------------------

PxRect normRectPx(double nx, double ny, double nw, double nh, int64_t W,
                  int64_t H) {
    // Both edges are rounded from their normalized value and the size is
    // the difference, so two rects that share an edge value land on the
    // same pixel column: no seam, no double-inked overlap. Callers that
    // tile must therefore derive the shared edge from one expression, as
    // the strip rows and the comb do.
    auto edge = [](double v, int64_t n) -> int64_t {
        if (!(v > 0.0)) return 0;                  // also catches NaN
        if (v >= 1.0) return n;
        return std::llround(v * static_cast<double>(n));
    };
    const int64_t x0 = edge(nx, W), x1 = edge(nx + nw, W);
    const int64_t y0 = edge(ny, H), y1 = edge(ny + nh, H);
    return {x0, y0, std::max<int64_t>(0, x1 - x0),
            std::max<int64_t>(0, y1 - y0)};
}

// --- text ---------------------------------------------------------------

std::string sanitizeLabel(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char raw : s) {
        const char u =
            static_cast<char>(std::toupper(static_cast<unsigned char>(raw)));
        char g;
        if ((u >= '0' && u <= '9') || (u >= 'A' && u <= 'Z') || u == '/' ||
            u == '.' || u == '-' || u == ' ')
            g = u;
        else if (u == '\t' || u == '\n' || u == '\r')
            g = ' ';
        else
            g = '-';   // '_', '%', punctuation, anything the font lacks
        // Collapse runs of the two fillers: a dropped word should read as
        // one dash, not as one dash per character it used to be.
        if ((g == '-' || g == ' ') && !out.empty() && out.back() == g)
            continue;
        out.push_back(g);
    }
    size_t b = 0, e = out.size();
    while (b < e && out[b] == ' ') ++b;
    while (e > b && out[e - 1] == ' ') --e;
    return out.substr(b, e - b);
}

std::string calSerial(uint64_t v) {
    // Mixed before truncation: the raw value is usually a clock reading,
    // whose low bits alone would make two sheets printed a second apart
    // read as near-identical serials.
    uint64_t s = v;
    const uint64_t h = splitmix64(s);
    static const char* kHex = "0123456789ABCDEF";
    std::string out(6, '0');
    for (int i = 0; i < 6; ++i)
        out[static_cast<size_t>(5 - i)] = kHex[(h >> (4 * i)) & 0xFull];
    return out;
}

// --- layout -------------------------------------------------------------

PosterLayout calSheetPageLayout(const CalSheetSpec& spec) {
    PosterSpec ps;
    ps.sheet = spec.sheet;
    // Landscape is forced, and forced from a canonical portrait: a caller
    // who already swapped the dimensions by hand must not end up with a
    // portrait sheet because the flag then rotates it back.
    if (ps.sheet.paperW > ps.sheet.paperH)
        std::swap(ps.sheet.paperW, ps.sheet.paperH);
    ps.sheet.landscape = true;
    ps.dpi = spec.dpi;
    ps.mode = SizeMode::Grid;
    ps.gridCols = ps.gridRows = 1;
    ps.overlap = 0.0;
    ps.marginLeft = ps.marginRight = ps.marginTop = ps.marginBottom = 0.0;
    ps.trimMarks = ps.regMarks = ps.labels = false;
    // The "source" is the printable area itself, so the art rect is the
    // whole sheet and nothing about this page depends on an image.
    const int64_t sw = std::max<int64_t>(
        1, std::llround(mmToPx(ps.sheet.printableW(), ps.dpi)));
    const int64_t sh = std::max<int64_t>(
        1, std::llround(mmToPx(ps.sheet.printableH(), ps.dpi)));
    return solveLayout(ps, sw, sh);
}

int CalSheetLayout::whiteIndex() const {
    for (const CalPatch& p : patches)
        if (p.actualCoverage <= 0.0) return p.index;
    return -1;
}

int CalSheetLayout::blackIndex() const {
    for (const CalPatch& p : patches)
        if (p.actualCoverage >= 1.0) return p.index;
    return -1;
}

std::vector<int> CalSheetLayout::matchOrder() const {
    std::vector<int> out;
    out.reserve(patches.size());
    const int w = whiteIndex(), b = blackIndex();
    if (w >= 0) out.push_back(w);
    if (b >= 0 && b != w) out.push_back(b);
    std::vector<int> rest;
    rest.reserve(patches.size());
    for (const CalPatch& p : patches)
        if (p.index != w && p.index != b) rest.push_back(p.index);
    // The PAPER is a monotone ladder now, but the order the observer is
    // walked through it in need not be, and scrambling the visit order
    // costs the print nothing: it stops the wizard marching up the ramp,
    // which is the interpolation the old scattered grid was guarding
    // against. Deterministic in the seed, so a session reproduces.
    uint64_t rng = permutationSeed != 0 ? permutationSeed : 0x5EEDCA15ull;
    for (size_t i = rest.size(); i > 1; --i) {
        const size_t j = static_cast<size_t>(
            splitmix64(rng) % static_cast<uint64_t>(i));
        std::swap(rest[i - 1], rest[j]);
    }
    out.insert(out.end(), rest.begin(), rest.end());
    return out;
}

int CalSheetLayout::patchAt(double nx, double ny) const {
    for (const CalPatch& p : patches)
        if (nx >= p.nx && nx < p.nx + p.nw && ny >= p.ny && ny < p.ny + p.nh)
            return p.index;
    return -1;
}

CalSheetLayout buildCalSheet(const CalSheetSpec& spec) {
    if (!(spec.grayGamma > 0.0f))
        throw std::runtime_error("gray gamma must be greater than 0");
    if (!(spec.minSwatchWmm > 0.0))
        throw std::runtime_error(
            "the minimum swatch width must be greater than 0 mm");

    const PosterLayout page = calSheetPageLayout(spec);

    CalSheetLayout lo;
    lo.dpi = spec.dpi;
    lo.grayGamma = spec.grayGamma;
    lo.pxW = page.sheetPxW;
    lo.pxH = page.sheetPxH;
    // The SNAPPED physical size, not the nominal one: normalized
    // coordinates are turned back into pixels by multiplying by pxW/pxH,
    // so the millimetre span they divide must be the one those pixels
    // actually cover.
    lo.printableWmm = pxToMm(static_cast<double>(lo.pxW), lo.dpi);
    lo.printableHmm = pxToMm(static_cast<double>(lo.pxH), lo.dpi);
    lo.paperWmm = page.paperWmm;
    lo.paperHmm = page.paperHmm;
    lo.contentOriginXmm = page.contentOriginXmm;
    lo.contentOriginYmm = page.contentOriginYmm;
    lo.minSwatchWmm = spec.minSwatchWmm;
    lo.showPatchValues = spec.showPatchValues;

    const double wMm = lo.printableWmm, hMm = lo.printableHmm;
    if (!(wMm > 0.0) || !(hMm > 0.0))
        throw std::runtime_error("the calibration sheet has no printable area");

    // --- the ladder ----------------------------------------------------
    std::vector<double> cov = spec.coverages;
    if (cov.empty())
        cov.assign(std::begin(kDefaultLadder), std::end(kDefaultLadder));
    std::vector<int> dups = spec.duplicates;
    if (dups.empty() && !cov.empty()) {
        // Both endpoints plus two interior rungs at the thirds. On the
        // 16-rung default ladder this is exactly {0, 5, 10, 15} — paper
        // white, 0.15, 0.60, solid black — and it stays sensible on a
        // 21- or 37-rung ladder instead of pointing off the end of it.
        const int n = static_cast<int>(cov.size());
        for (int d : {0, n / 3, (2 * n) / 3, n - 1})
            if (std::find(dups.begin(), dups.end(), d) == dups.end())
                dups.push_back(d);
        std::sort(dups.begin(), dups.end());
    }

    for (size_t k = 0; k < cov.size(); ++k) {
        if (!(cov[k] >= 0.0 && cov[k] <= 1.0))
            throw std::runtime_error(
                "calibration ladder rungs must lie in 0..1 coverage");
        if (k > 0 && !(cov[k] > cov[k - 1]))
            throw std::runtime_error(
                "the calibration ladder must ascend strictly");
    }
    if (cov.size() < 2 || cov.front() != 0.0 || cov.back() != 1.0)
        throw std::runtime_error(
            "the calibration ladder must start at 0.0 (paper white) and end "
            "at 1.0 (solid black) — both endpoints anchor the fit");
    for (int d : dups)
        if (d < 0 || d >= static_cast<int>(cov.size()))
            throw std::runtime_error(
                "duplicate rung " + std::to_string(d) +
                " is not on the calibration ladder");

    // Throws when two rungs collide on one gray byte.
    const std::vector<uint8_t> grays =
        screen::patchGrays(cov, spec.grayGamma);

    // --- serial and seed ------------------------------------------------
    lo.serial = sanitizeLabel(spec.serial);
    if (lo.serial.empty())
        lo.serial = calSerial(static_cast<uint64_t>(
            std::chrono::system_clock::now().time_since_epoch().count()));
    lo.permutationSeed =
        spec.permutationSeed != 0 ? spec.permutationSeed : hashString(lo.serial);
    if (lo.permutationSeed == 0) lo.permutationSeed = 0x5EEDCA15ull;

    // --- how many rows the strip needs ----------------------------------
    // The row count is DERIVED from the size floor, never hard-coded: as
    // many swatches per row as the printable width can carry at
    // minSwatchWmm, then as many rows as that takes. Every row is itself
    // full-width and contiguous, so the number of swatches per row differs
    // by at most one and the widest row sets the common swatch width.
    const int rungs = static_cast<int>(cov.size());
    // Capped before the cast: a caller who passes a micrometre floor must
    // get a sane number back, not undefined behaviour from a double that
    // no longer fits an int.
    const int perRowCap = static_cast<int>(
        std::min(4096.0, std::floor(wMm / spec.minSwatchWmm)));
    if (perRowCap < 1)
        throw std::runtime_error(
            "a calibration swatch may not be narrower than " +
            fmt1(spec.minSwatchWmm) + " mm, but this printable area is only " +
            fmt1(wMm) + " mm wide — set the minimum swatch width to at most " +
            fmt1(wMm) + " mm, or print on larger paper.");
    const int stripRows = (rungs + perRowCap - 1) / perRowCap;
    const int perRowBase = rungs / stripRows;
    const int perRowExtra = rungs % stripRows;
    const int perRowMax = perRowBase + (perRowExtra > 0 ? 1 : 0);
    const double swatchWmm = wMm / static_cast<double>(perRowMax);

    const int repeatCount = static_cast<int>(dups.size());
    if (repeatCount > perRowMax)
        throw std::runtime_error(
            "the repeat strip carries " + std::to_string(repeatCount) +
            " swatches but only " + std::to_string(perRowMax) +
            " fit across this sheet at " + fmt1(swatchWmm) +
            " mm each — use at most " + std::to_string(perRowMax) +
            " duplicate rungs, or print on larger paper.");

    // --- the vertical budget --------------------------------------------
    // The metadata block's height is fixed by its content; the swatches
    // take what is left. Solving the form first is deliberate — a sheet
    // whose fields ran off the bottom edge is unusable, where a sheet whose
    // swatches are a few millimetres shorter is merely less comfortable.
    const MetaMetrics meta =
        metaMetrics(spec.info.size(), spec.writeIn.size(), spec.notesLines);
    const double stripTopMm = kStripYmm;   // 0.0 — flush to the paper edge
    const double metaBotMm = hMm - kFooterUpMm - kMetaBottomMm;
    const double metaTopMm = metaBotMm - meta.heightMm;
    // Everything that is not a swatch is reserved from the BOTTOM upward, in
    // reading order: footer, metadata block, setup line, title, proof band.
    // The strip then takes the whole remaining top of the page.
    const double captionStackMm =
        kCaptionRuleMm + kCaptionLeadMm + kCaptionCapMm * 0.8 +
        kCaptionLeadMm + kCaptionCapMm;
    const double proofBlockMm =
        spec.showProof ? kRampHmm + kCombHmm + captionStackMm : 0.0;
    const double setupTopMm = metaTopMm - kMetaGapMm - kSetupHmm;
    const double titleTopMm = setupTopMm - kTitleHmm;
    const double proofTopMm =
        spec.showProof ? titleTopMm - kMetaGapMm - proofBlockMm : titleTopMm;
    const double stripBotMm = proofTopMm - kMetaGapMm;
    const double availMm = stripBotMm - stripTopMm;
    if (!(availMm > 0.0))
        throw std::runtime_error(
            "the title, proof band, metadata block and footer leave no height "
            "for the swatch strip on this sheet — drop note lines or metadata "
            "entries, turn the proof band off, or print on larger paper.");

    const double bandMm = labelBandMm(spec.showPatchValues);
    const double repBandMm = labelBandMm(false);
    const bool hasRepeat = repeatCount > 0;
    const double repExtraMm =
        hasRepeat ? kRepeatGapMm + repBandMm : 0.0;
    const double denom =
        static_cast<double>(stripRows) + (hasRepeat ? kRepeatHFrac : 0.0);
    double swatchHmm =
        (availMm - static_cast<double>(stripRows) * bandMm - repExtraMm) /
        denom;
    if (!(swatchHmm >= kMinSwatchHmm)) {
        // Name a configuration that works rather than only what failed.
        const double repFloor =
            hasRepeat ? kRepeatGapMm + repBandMm + kRepeatHFrac * kMinSwatchHmm
                      : 0.0;
        const int rowsFit = static_cast<int>(
            std::floor((availMm - repFloor) / (kMinSwatchHmm + bandMm)));
        std::string fix;
        if (rowsFit >= 1)
            fix = "This sheet holds " + std::to_string(rowsFit) +
                  " strip rows, i.e. about " +
                  std::to_string(rowsFit * perRowCap) +
                  " ladder rungs. Shorten the ladder to that, ";
        else
            fix = "Print the calibration sheet on larger paper, ";
        throw std::runtime_error(
            "the strip block has " + fmt1(availMm) + " mm of height for " +
            std::to_string(stripRows) + (stripRows == 1 ? " row" : " rows") +
            " of swatches plus their label bands and the repeat strip, "
            "which leaves " + fmt1(swatchHmm) +
            " mm per swatch — under the " + fmt1(kMinSwatchHmm) +
            " mm a swatch needs before a visual match means anything. " + fix +
            "or reclaim height by raising the minimum swatch width (fewer, "
            "wider swatches per row), dropping note lines and metadata "
            "entries, or turning the proof band off.");
    }
    swatchHmm = std::min(swatchHmm, kMaxSwatchHmm);
    const double repHmm = hasRepeat ? kRepeatHFrac * swatchHmm : 0.0;
    // Any surplus from the kMaxSwatchHmm cap simply stays as blank paper
    // between the bottom of the strip block and the proof band, because the
    // strip is pinned to the top edge and every band below it is anchored to
    // the bottom of the page. There is deliberately no centring term: air
    // above the first swatch would hold the tone off the paper edge, which is
    // the one thing this layout exists to prevent.
    const double stripYmm = stripTopMm;


    lo.stripRows = stripRows;
    lo.repeatCount = repeatCount;
    lo.swatchWmm = swatchWmm;
    lo.swatchHmm = swatchHmm;
    lo.repeatSwatchHmm = repHmm;
    lo.labelBandMm = bandMm;
    lo.repeatLabelBandMm = repBandMm;

    // --- the swatches ----------------------------------------------------
    // One helper, used by the main rows and the repeat strip alike, so the
    // two cannot disagree about how a swatch is placed. `count` is the
    // divisor the row tiles on: x0 and x1 come out of the SAME expression
    // for the shared edge, which is what normRectPx needs to tile exactly.
    auto place = [&](CalPatch& p, int col, int count, double yMm, double heightMm,
                     double bandTopMm, bool withValue) {
        const double x0 = static_cast<double>(col) / static_cast<double>(count);
        const double x1 =
            static_cast<double>(col + 1) / static_cast<double>(count);
        p.stripCol = col;
        p.nx = x0;
        p.nw = x1 - x0;
        p.ny = yMm / hMm;
        p.nh = heightMm / hMm;
        p.labelNx = p.nx;
        p.labelNw = p.nw;
        p.tickNy = (bandTopMm + kTickOffsetMm) / hMm;
        p.tickNh = kTickArmMm / hMm;
        const double stepTopMm =
            bandTopMm + kTickOffsetMm + kTickArmMm + kLabelLeadMm;
        const double colWmm = wMm / static_cast<double>(count);
        p.labelNy = stepTopMm / hMm;
        p.labelCapMm = capToFit(kStepCapMm, p.label, colWmm);
        if (withValue && !p.valueText.empty()) {
            p.valueNy = (stepTopMm + kStepCapMm + kLabelLeadMm) / hMm;
            p.valueCapMm = capToFit(kValueCapMm, p.valueText, colWmm);
        }
    };

    lo.patches.reserve(static_cast<size_t>(rungs + repeatCount));
    int rung = 0;
    for (int r = 0; r < stripRows; ++r) {
        const int count = perRowBase + (r < perRowExtra ? 1 : 0);
        const double yMm =
            stripYmm + static_cast<double>(r) * (swatchHmm + bandMm);
        for (int c = 0; c < count; ++c, ++rung) {
            CalPatch p;
            p.index = static_cast<int>(lo.patches.size());
            p.stripRow = r;
            p.isRepeat = false;
            p.rowEnd = (c + 1 == count);
            p.ladderPos = rung;
            p.label = std::to_string(rung + 1);
            p.nominalCoverage = cov[static_cast<size_t>(rung)];
            p.grayByte = grays[static_cast<size_t>(rung)];
            p.actualCoverage = static_cast<double>(
                screen::coverageForGray(p.grayByte, spec.grayGamma));
            // Both endpoints anchor the normalization every other swatch is
            // read through, so neither may be skipped.
            p.required = p.actualCoverage <= 0.0 || p.actualCoverage >= 1.0;
            p.duplicateOf = -1;
            if (spec.showPatchValues)
                p.valueText =
                    std::to_string(std::lround(p.nominalCoverage * 100.0)) +
                    " PCT";
            place(p, c, count, yMm, swatchHmm, yMm + swatchHmm,
                  spec.showPatchValues);
            lo.patches.push_back(std::move(p));
        }
    }

    if (hasRepeat) {
        // The repeat strip's ORDER is scrambled, not its labels: laid out
        // ascending it would announce which rungs it repeats, which is
        // exactly the knowledge that turns the repeatability figure into a
        // tautology. R1..Rk say nothing, and only duplicateOf knows.
        std::vector<int> order = dups;
        uint64_t rng = lo.permutationSeed;
        for (size_t i = order.size(); i > 1; --i) {
            const size_t j = static_cast<size_t>(
                splitmix64(rng) % static_cast<uint64_t>(i));
            std::swap(order[i - 1], order[j]);
        }
        const double yMm = stripYmm +
                           static_cast<double>(stripRows) * (swatchHmm + bandMm) +
                           kRepeatGapMm;
        for (size_t k = 0; k < order.size(); ++k) {
            const int rp = order[k];
            CalPatch p;
            p.index = static_cast<int>(lo.patches.size());
            p.stripRow = stripRows;
            p.isRepeat = true;
            p.rowEnd = (k + 1 == order.size());
            p.ladderPos = rp;
            p.label = "R" + std::to_string(k + 1);
            p.valueText.clear();          // never, on a repeat
            p.nominalCoverage = cov[static_cast<size_t>(rp)];
            p.grayByte = grays[static_cast<size_t>(rp)];
            p.actualCoverage = static_cast<double>(
                screen::coverageForGray(p.grayByte, spec.grayGamma));
            p.required = p.actualCoverage <= 0.0 || p.actualCoverage >= 1.0;
            // The main strip is emitted in ascending order from index 0, so
            // a rung's index IS its ladder position.
            p.duplicateOf = rp;
            place(p, static_cast<int>(k), perRowMax, yMm, repHmm, yMm + repHmm,
                  false);
            lo.patches.push_back(std::move(p));
        }
    }

    // --- fixed furniture, ALL of it below the strip -----------------------
    // Each band's top comes from the reserved stack solved above, measured
    // from the BOTTOM of the page, so the strip keeps the paper edge no
    // matter how tall the metadata block grows. They are deliberately NOT
    // nudged up to meet a short strip: when the kMaxSwatchHmm cap leaves
    // slack, that slack becomes blank paper between the strip and the proof
    // band, and the lower bands stay put. Shifting them by the slack instead
    // would let the setup line cross the metadata divider once the slack
    // exceeded kMetaGapMm.
    const double proofYmm = proofTopMm;
    const double titleYmm = titleTopMm;
    const double setupYmm = setupTopMm;
    if (spec.showProof) {
        lo.proofNx = 0.0;
        lo.proofNw = 1.0;
        lo.proofNy = proofYmm / hMm;
        lo.rampNh = kRampHmm / hMm;
        lo.combNh = kCombHmm / hMm;
        lo.proofNh = lo.rampNh + lo.combNh;
        lo.proofCaptionNy = (proofYmm + kRampHmm + kCombHmm) / hMm;
        lo.proofCaptionCapMm = kCaptionCapMm;
        lo.proofCaption = sanitizeLabel(
            "SMOOTHNESS CHECK 0 TO 100 PCT LOOK FOR BANDING AND STEPS");
    }
    lo.titleNy = (titleYmm + (kTitleHmm - kTitleCapMm) * 0.5) / hMm;
    lo.titleCapMm = kTitleCapMm;
    lo.setupNy = (setupYmm + (kSetupHmm - kSetupCapMm) * 0.5) / hMm;
    lo.setupCapMm = kSetupCapMm;
    lo.combCells = kCombCells;
    // The footer sits at the FOOT of its band, not centred in it.
    lo.footerNy =
        (hMm - kFooterUpMm + kFooterHmm - kFooterCapMm - kFooterPadMm) / hMm;
    lo.footerCapMm = kFooterCapMm;
    lo.tickArmMm = kTickArmMm;
    lo.tickThickMm = kTickThickMm;
    lo.tickOffsetMm = kTickOffsetMm;

    // --- the metadata block ----------------------------------------------
    lo.metaRuleThickMm = kMetaRuleMm;
    lo.metaNx = kTextInsetMm / wMm;
    lo.metaNw = (wMm - 2.0 * kTextInsetMm) / wMm;
    if (meta.heightMm > 0.0) {
        lo.metaDividerNy = metaTopMm / hMm;
        double yMm = metaTopMm + kMetaRuleMm + kMetaHeadGapMm;
        if (meta.fields > 0) {
            const double colWmm =
                (wMm - 2.0 * kTextInsetMm) / static_cast<double>(meta.cols);
            const double ruleWmm = std::max(1.0, colWmm - kMetaGutterMm);
            lo.infoFields.reserve(static_cast<size_t>(meta.fields));
            for (int i = 0; i < meta.fields; ++i) {
                CalInfoField f;
                const size_t n = static_cast<size_t>(i);
                if (n < spec.info.size()) {
                    f.label = sanitizeLabel(spec.info[n].first);
                    f.value = sanitizeLabel(spec.info[n].second);
                } else {
                    f.label = sanitizeLabel(
                        spec.writeIn[n - spec.info.size()]);
                    f.writeIn = true;
                }
                const int r = i / meta.cols, c = i % meta.cols;
                const double topMm =
                    yMm + static_cast<double>(r) * meta.fieldRowMm;
                f.nx = (kTextInsetMm + static_cast<double>(c) * colWmm) / wMm;
                f.nw = ruleWmm / wMm;
                f.labelNy = topMm / hMm;
                f.labelCapMm = capToFit(kMetaLabelCapMm, f.label, ruleWmm);
                f.valueNy = (topMm + kMetaLabelCapMm + kMetaLeadMm) / hMm;
                f.valueCapMm = capToFit(kMetaValueCapMm, f.value, ruleWmm);
                f.ruleNy = (topMm + kMetaLabelCapMm + kMetaLeadMm +
                            kMetaValueCapMm + kMetaValueRuleGapMm) / hMm;
                lo.infoFields.push_back(std::move(f));
            }
            yMm += static_cast<double>(meta.rows) * meta.fieldRowMm;
        }
        if (meta.notes > 0) {
            lo.notesLabel = sanitizeLabel("NOTES");
            lo.notesNy = yMm / hMm;
            lo.notesCapMm = kNotesCapMm;
            yMm += kNotesCapMm + kNotesLeadMm;
            lo.noteRuleNy.reserve(static_cast<size_t>(meta.notes));
            for (int i = 0; i < meta.notes; ++i)
                // The rule sits at the FOOT of its line's pitch: the ink is
                // the baseline the hand writes on, not a ceiling over it.
                lo.noteRuleNy.push_back(
                    (yMm + static_cast<double>(i + 1) * kNotePitchMm -
                     kMetaRuleMm) / hMm);
        }
    }

    lo.titleText = sanitizeLabel(
        "LRE LINEARIZE ROUND " + std::to_string(spec.roundIndex + 1) + " " +
        (spec.corrected ? "CORRECTED" : "UNCORRECTED") + " SERIAL " +
        lo.serial);
    lo.setupText = sanitizeLabel(spec.setupNote);
    // The serial repeats in the footer because that is the edge that
    // survives being clipped to a board, and a sheet whose serial is lost
    // cannot be matched to its round.
    lo.footerText = sanitizeLabel(
        "MATCH ON SCREEN DO NOT GUESS HOLD THE ANGLE WHERE THE DARKEST "
        "SWATCH LOOKS DARKEST " +
        lo.serial);
    return lo;
}

// --- rendering -----------------------------------------------------------

void renderCalSheet(const CalSheetLayout& lo, const PosterLayout& page,
                    const screen::ScreenParams& sp, screen::BitPlane& out,
                    int threads) {
    if (sp.highlightCutoff > 0.0f)
        throw std::runtime_error(
            "the highlight cutoff must be 0 while measuring: it is a "
            "discontinuous floor applied after the transfer, so it would "
            "crush exactly the highlights this round is measuring. Measure "
            "at 0 and take the recommended cutoff from the result.");
    screen::validateTransfer(sp.lut);
    if (lo.pxW <= 0 || lo.pxH <= 0)
        throw std::runtime_error("the calibration sheet has no pixels");
    if (static_cast<int64_t>(page.sheetPxW) != lo.pxW ||
        static_cast<int64_t>(page.sheetPxH) != lo.pxH)
        throw std::runtime_error(
            "the page layout does not match the calibration sheet — build "
            "both from the same spec");
    if (sp.dpi != lo.dpi)
        throw std::runtime_error(
            "the calibration sheet is laid out at " + std::to_string(lo.dpi) +
            " dpi but the screen is set to " + std::to_string(sp.dpi) +
            " dpi — measure in the screen you print with");
    if (std::fabs(static_cast<double>(sp.grayGamma) -
                  static_cast<double>(lo.grayGamma)) > 1e-6)
        throw std::runtime_error(
            "the calibration sheet's patches were chosen on gray gamma " +
            fmt1(static_cast<double>(lo.grayGamma)) +
            " but the screen decodes at " +
            fmt1(static_cast<double>(sp.grayGamma)) +
            " — the sheet would print a different ladder than it records");

    const int64_t W = lo.pxW, H = lo.pxH;
    const int dpi = lo.dpi;
    auto px = [dpi](double mm) {
        return static_cast<int64_t>(std::llround(mmToPx(mm, dpi)));
    };

    // Every rectangle on this sheet, resolved once through the one
    // rounding rule the widget also calls.
    std::vector<std::pair<PxRect, uint8_t>> fields;
    fields.reserve(lo.patches.size());
    for (const CalPatch& p : lo.patches)
        fields.emplace_back(patchRectPx(p, W, H), p.grayByte);

    PxRect ramp{}, comb{};
    if (lo.proofNh > 0.0) {
        ramp = normRectPx(lo.proofNx, lo.proofNy, lo.proofNw, lo.rampNh, W, H);
        comb = normRectPx(lo.proofNx, lo.proofNy + lo.rampNh, lo.proofNw,
                          lo.combNh, W, H);
    }

    // The two proof rows are identical for every scanline of their band,
    // so they are built once and memcpy'd.
    std::vector<uint8_t> rampRow, combRow;
    if (ramp.w > 0 && ramp.h > 0) {
        rampRow.assign(static_cast<size_t>(W), 255);
        for (int64_t i = 0; i < ramp.w; ++i) {
            const double c =
                ramp.w > 1 ? static_cast<double>(i) /
                                 static_cast<double>(ramp.w - 1)
                           : 0.0;
            rampRow[static_cast<size_t>(ramp.x + i)] =
                screen::grayForCoverage(c, lo.grayGamma);
        }
    }
    // The comb is an EVEN division of 0..1 in combCells steps, not the
    // patch ladder: the ladder is front-loaded into the highlights, and a
    // comb whose steps are unequal by design cannot answer the one question
    // it is on the sheet to answer — is any step bigger than its
    // neighbours. 21 cells puts a step every 5 pct.
    if (comb.w > 0 && comb.h > 0 && lo.combCells > 0) {
        combRow.assign(static_cast<size_t>(W), 255);
        const double n = static_cast<double>(lo.combCells);
        for (int k = 0; k < lo.combCells; ++k) {
            const double x0 = lo.proofNx + lo.proofNw * (k / n);
            const double x1 = lo.proofNx + lo.proofNw * ((k + 1) / n);
            const PxRect cell =
                normRectPx(x0, lo.proofNy + lo.rampNh, x1 - x0, lo.combNh,
                           W, H);
            const double c =
                lo.combCells > 1
                    ? static_cast<double>(k) /
                          static_cast<double>(lo.combCells - 1)
                    : 0.0;
            const uint8_t g = screen::grayForCoverage(c, lo.grayGamma);
            if (cell.w > 0)
                std::memset(combRow.data() + cell.x, g,
                            static_cast<size_t>(cell.w));
        }
    }

    // 64 rows at a time: the mask screens parallelize per push, so the
    // wedge's one-row-per-push loop leaves every core but one idle.
    constexpr int64_t kBandRows = 64;
    screen::PlaneScreener sc(W, H, sp, out, threads); // ctor resets `out`
    std::vector<uint8_t> band(static_cast<size_t>(kBandRows * W), 255);
    for (int64_t y0 = 0; y0 < H; y0 += kBandRows) {
        const int64_t rows = std::min(kBandRows, H - y0);
        std::memset(band.data(), 255, static_cast<size_t>(rows * W));
        for (int64_t r = 0; r < rows; ++r) {
            const int64_t y = y0 + r;
            uint8_t* dst = band.data() + static_cast<size_t>(r * W);
            if (!rampRow.empty() && y >= ramp.y && y < ramp.y + ramp.h)
                std::memcpy(dst, rampRow.data(), static_cast<size_t>(W));
            else if (!combRow.empty() && y >= comb.y && y < comb.y + comb.h)
                std::memcpy(dst, combRow.data(), static_cast<size_t>(W));
            for (const auto& f : fields) {
                if (y < f.first.y || y >= f.first.y + f.first.h) continue;
                if (f.first.w > 0)
                    std::memset(dst + f.first.x, f.second,
                                static_cast<size_t>(f.first.w));
            }
        }
        sc.pushRows(band.data(), rows);
    }

    // --- raw ink, straight into the finished plane ----------------------
    // Marks are stamped unscreened so they stay solid whatever the screen
    // does; under ErrorDiffusion the residual bleeds a pixel or two past a
    // swatch edge, which is harmless because measurement counts ink strictly
    // inside patchRectPx and the nearest mark is kTickOffsetMm away.
    auto ink = [&out, W, H](int64_t x, int64_t y) {
        if (x >= 0 && y >= 0 && x < W && y < H) out.setInk(x, y);
    };
    auto fill = [&ink](int64_t x, int64_t y, int64_t w, int64_t h) {
        for (int64_t yy = y; yy < y + h; ++yy)
            for (int64_t xx = x; xx < x + w; ++xx) ink(xx, yy);
    };
    auto text = [&](const std::string& s, int64_t x, int64_t y, double capMm) {
        // EVERY printed string passes here: the font silently advances the
        // pen for a glyph it lacks, so an unsupported character is blank on
        // paper and invisible in the code that put it there.
        drawText(sanitizeLabel(s).c_str(), x, y, capScale(capMm, dpi), ink);
    };
    // Centred in a pixel box. Each renderer centres at its OWN resolution
    // from the same normalized box, which is why the layout stores the box
    // and not a pre-solved text origin.
    auto textCentred = [&](const std::string& s, int64_t bx, int64_t bw,
                           int64_t y, double capMm) {
        const std::string t = sanitizeLabel(s);
        if (t.empty() || !(capMm > 0.0)) return;
        const int scale = capScale(capMm, dpi);
        const int64_t tw = textWidthPx(t, scale);
        int64_t tx = bx + (bw - tw) / 2;
        tx = std::clamp<int64_t>(tx, 0, std::max<int64_t>(0, W - tw));
        drawText(t.c_str(), tx, y, scale, ink);
    };

    const double Hd = static_cast<double>(H);
    const int64_t textX = px(kTextInsetMm);
    text(lo.titleText, textX, std::llround(lo.titleNy * Hd), lo.titleCapMm);
    text(lo.setupText, textX, std::llround(lo.setupNy * Hd), lo.setupCapMm);

    if (lo.proofNh > 0.0 && ramp.w > 0) {
        const int64_t capY = std::llround(lo.proofCaptionNy * Hd);
        const int64_t ruleH = std::max<int64_t>(1, px(kCaptionRuleMm));
        const int64_t lead = std::max<int64_t>(1, px(kCaptionLeadMm));
        const int64_t thick = std::max<int64_t>(1, px(lo.tickThickMm));
        const double tickCapMm = lo.proofCaptionCapMm * 0.8;
        const int tickScale = capScale(tickCapMm, dpi);
        const int64_t numY = capY + ruleH + lead;
        for (int i = 0; i <= 4; ++i) {
            const double f = static_cast<double>(i) / 4.0;
            const int64_t x =
                ramp.x + std::llround(f * static_cast<double>(ramp.w - 1));
            fill(x - thick / 2, capY, thick, ruleH);
            const std::string num = std::to_string(i * 25);
            const int64_t tw = textWidthPx(num, tickScale);
            int64_t tx = x - tw / 2;
            if (i == 0) tx = x;
            if (i == 4) tx = x - tw;
            tx = std::clamp<int64_t>(tx, 0, std::max<int64_t>(0, W - tw));
            text(num, tx, numY, tickCapMm);
        }
        text(lo.proofCaption, textX, numY + textHeightPx(tickScale) + lead,
             lo.proofCaptionCapMm);
    }

    text(lo.footerText, textX, std::llround(lo.footerNy * Hd), lo.footerCapMm);

    // --- the strip's ticks and labels ------------------------------------
    const int64_t tickW = std::max<int64_t>(1, px(lo.tickThickMm));
    for (size_t i = 0; i < lo.patches.size(); ++i) {
        const CalPatch& p = lo.patches[i];
        // The tick is the ONLY thing tying a label to its swatch, and it
        // stands clear of the field: the c == 0 swatch is entirely
        // unprinted, and a keyline round it would put a contrast edge
        // against the one field that must stay pure paper.
        const PxRect t = normRectPx(p.nx, p.tickNy, p.nw, p.tickNh, W, H);
        if (t.h > 0) {
            fill(t.x, t.y, tickW, t.h);
            if (p.rowEnd) fill(t.x + t.w - tickW, t.y, tickW, t.h);
        }
        const PxRect lb = normRectPx(p.labelNx, p.labelNy, p.labelNw, 0.0, W, H);
        textCentred(p.label, lb.x, lb.w, std::llround(p.labelNy * Hd),
                    p.labelCapMm);
        if (!p.valueText.empty() && p.valueCapMm > 0.0)
            textCentred(p.valueText, lb.x, lb.w, std::llround(p.valueNy * Hd),
                        p.valueCapMm);
    }

    // --- the metadata block ----------------------------------------------
    const int64_t metaRuleH = std::max<int64_t>(1, px(lo.metaRuleThickMm));
    if (lo.metaDividerNy > 0.0) {
        const PxRect d =
            normRectPx(lo.metaNx, lo.metaDividerNy, lo.metaNw, 0.0, W, H);
        fill(d.x, d.y, d.w, metaRuleH);
    }
    for (const CalInfoField& f : lo.infoFields) {
        const PxRect box = normRectPx(f.nx, f.ruleNy, f.nw, 0.0, W, H);
        text(f.label, box.x, std::llround(f.labelNy * Hd), f.labelCapMm);
        // A write-in field prints its label and its rule and nothing else:
        // the blank IS the point.
        if (!f.value.empty())
            text(f.value, box.x, std::llround(f.valueNy * Hd), f.valueCapMm);
        fill(box.x, box.y, box.w, metaRuleH);
    }
    if (!lo.notesLabel.empty())
        text(lo.notesLabel, std::llround(lo.metaNx * static_cast<double>(W)),
             std::llround(lo.notesNy * Hd), lo.notesCapMm);
    for (double ny : lo.noteRuleNy) {
        const PxRect n = normRectPx(lo.metaNx, ny, lo.metaNw, 0.0, W, H);
        fill(n.x, n.y, n.w, metaRuleH);
    }
}

void writeCalSheetPdf(const PosterLayout& page, const screen::BitPlane& bits,
                      const std::string& path) {
    if (bits.w != static_cast<int64_t>(page.sheetPxW) ||
        bits.h != static_cast<int64_t>(page.sheetPxH))
        throw std::runtime_error(
            "the rendered calibration sheet does not match its page layout");
    PdfWriter pdf(path);
    PdfImagePage img;
    img.pageWmm = page.paperWmm;
    img.pageHmm = page.paperHmm;
    img.imgXmm = page.contentOriginXmm;
    img.imgYmm = page.contentOriginYmm;
    img.imgWmm = pxToMm(static_cast<double>(page.sheetPxW), page.dpi);
    img.imgHmm = pxToMm(static_cast<double>(page.sheetPxH), page.dpi);
    img.data = bits.bits.data();
    img.w = bits.w;
    img.h = bits.h;
    img.strideBytes = bits.stride;
    img.bitsPerComponent = 1;
    pdf.addImagePage(img);
    pdf.finish();
}

} // namespace grain::tile
