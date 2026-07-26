// lre — tiled-poster RIP for mono laser printing (stages 1+2:
// layout, grain, screening, preflight, PDF; print submission is stage 3).
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "screen/gray_space.h"
#include "screen/tone.h"
#include "io/image_io.h"
#include "io/pdf_io.h"
#include "io/print_cups.h"
#include "io/resample_reader.h"
#include "screen/linearize.h"
#include "screen/plane_writer.h"
#include "screen/printer_profile.h"
#include "screen/screen.h"
#include "screen/transfer.h"
#include "tile/cal_sheet.h"
#include "tile/layout.h"
#include "tile/sheet_raster.h"

namespace {

using namespace grain;

const char* kUsage = R"(lre — tiled poster RIP for mono laser printers

Usage:
  lre <input image> -o <poster.pdf> [options]
  lre --target pixelgrid|wedge|linearize -o <target.pdf> [--dpi N] [screen opts]
  lre --measure <round.json> [--profile FILE] [--approve]
  lre --report <profile.json>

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
  --no-snap             declare the page at its nominal size instead of
                        snapping it down to whole device pixels. A4 is
                        9921.26 px wide at 1200 dpi, so a nominal page puts
                        every edge derived from it on a fractional pixel and
                        the renderer resamples all of them — measured, 13.94%
                        of the pixels came back blended instead of 0.0000%.
                        Snapping is ON by default and costs microns of page;
                        this is for reproducing a print made without it.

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

Calibration (visual match, no instruments). The CLI cannot PERFORM the match
— there is no screen in it. Its jobs are printing the sheets, folding in
measurement files produced elsewhere (the GUI wizard, or a test harness),
and auditing / re-deriving / dropping rounds — all through the same code the
GUI drives, so a headless round trip and a hand-driven one agree exactly:
  --target linearize        write/print the calibration sheet (landscape,
                            one page). With a profile in force it is
                            rendered THROUGH that transfer, so the same
                            command prints the validation sheet next round.
  --cal-round N             round number printed in the sheet header (1)
  --serial CODE             6 chars [0-9A-F] (default: derived from the clock)
  --min-swatch MM           floor on a measurement swatch's width (12). The
                            swatches are ONE CONTIGUOUS ASCENDING STRIP, not
                            a grid: they abut edge to edge so each is nulled
                            against its neighbour across a shared edge. The
                            row count is therefore DERIVED — the strip wraps
                            onto another row rather than let a swatch go
                            narrower than this — so there is no grid to name.
  --no-values               drop the nominal coverage printed under each step
                            number. Values are ON by default because a sheet
                            nobody can read back a week later is worse than
                            the bias they carry — a sheet that says 50 does
                            invite matching what 50 PCT ought to look like.
                            Use this when the ladder is being matched blind.
  --operator NAME           the sheet's OPERATOR field (default: $USER; an
                            unset $USER prints a ruled blank, not a guess)
  --notes N                 full-width ruled note lines under the metadata
                            block (3)
  --round-out FILE.json     alongside the sheet, write the matching round
                            skeleton: which patch got which gray byte, its
                            exact coverage, the hidden duplicates, and the
                            transfer this sheet printed through. Fill in
                            each patch's "asc"/"desc" and feed it back with
                            --measure.
Everything else the sheet's metadata block prints — printer, media, quality
and the resolution it selects, source, resolution, screen, gray gamma,
correction, round, serial, date, time — is filled in from this run. MEASURED
DMAX, MEASURED DMIN and PAPER BATCH are left as labelled blanks, because only
whoever is holding the densitometer can supply them.

  --profile FILE            load a printer profile; its transfer LUT and
                            recommended cutoff apply to every render, poster
                            AND target
  --queue NAME              the queue this run is FOR, without submitting
                            anything. A profile is bound to one queue, so
                            naming it is how a corrected PDF gets rendered
                            to disk. --print NAME implies it.
  --profile-dir DIR         where profiles are looked up and written
  --no-profile              ignore any profile, discovered or given
  --profile-check strict|warn|off
                            how strictly a profile's binding must match the
                            live print settings: strict rejects any
                            difference at all, warn (default) reports the
                            harmless ones and rejects a change of dot
                            geometry, off says nothing. A rejected profile
                            is not applied and not written to — dot gain is
                            a perimeter effect, so a transfer measured on
                            other dot geometry is worse than none.
  --measure FILE.json       fold a matched round into --profile and re-fit
                            (the profile is created if it does not exist)
  --match-mode area|gray    how --measure's values are read (default: as the
                            file itself states, else area)
  --display srgb|gamma|measured   gray mode only: display encoding (srgb)
  --display-gamma G         gray mode only (2.2)
  --flare F                 display veiling glare fraction (0.005)
  --drop-round N            mark round N not retained and re-derive
  --approve                 mark the fitted profile approved
  --fit-out FILE            write the fitted profile here (default: in place)
  --report FILE             print a profile's binding, rounds, diagnostics
                            and transfer as 21 samples, then exit
  --emit-lstar FILE         write the perceptual (L*) tone curve as a --curve
                            string. Load it into TONE — never the transfer.

Output:
  -o, --output FILE     multi-page PDF (required unless --dry-run/--print)
  --preflight FILE.png  whole-poster contact sheet with sheet boundaries
  --dry-run             print the resolved layout and exit

Print (submit straight to a CUPS queue; print-scaling=none is forced so
pre-screened pages land 1:1):
  --print QUEUE         submit the poster to this printer queue
  --printers            list available queues and exit
  --print-caps QUEUE    list a queue's controllable options and exit
  --quality draft|normal|high      cupsPrintQuality. THIS IS THE RESOLUTION
                        CONTROL: resolution is not a settable option on a
                        driverless queue, and the PPD maps Draft/Normal/High
                        to 300/600/1200 dpi. Leave it off and it is derived
                        from --dpi (read from the queue's own PPD when there
                        is one), because submitting a 1200 dpi plane at
                        Normal makes CUPS downsample it to 600 and the screen
                        is annihilated — measured: 242 grey levels, not 2.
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
    // Calibration (visual match, no instruments).
    std::string profilePath, profileDir, measureIn, fitOut, reportIn;
    std::string emitLstar, roundOut;
    // The queue a profile is BOUND to, when nothing is being submitted.
    // Without it the queue is only ever known from --print, and rendering a
    // corrected PDF to disk for a calibrated printer would be impossible:
    // the binding's queue is a hard field, so an empty live queue is a
    // mismatch, not a wildcard.
    std::string bindQueue;
    std::string profileCheck = "warn";   // strict | warn | off
    // Empty means "whatever the round file itself says" rather than a
    // default: silently re-reading a flatGray round as areaMix would
    // reinterpret raw 0..255 codes as 0..1 area fractions, so an override
    // must be something the user actually typed. Same for the two doubles,
    // which have no out-of-band value to spare.
    std::string matchMode;               // area | gray
    std::string displayEnc;              // srgb | gamma | measured
    double displayGamma = 2.2, flare = 0.005;
    bool displayGammaGiven = false, flareGiven = false;
    int calRound = 1, dropRound = -1;
    std::string calSerial;
    // The calibration sheet's shape. There is no grid any more: the
    // measurement swatches are one contiguous ascending strip and the row
    // count falls out of the swatch-width floor, so this is the only knob
    // the layout takes.
    double calMinSwatch = 12.0;
    bool calNoValues = false;
    int calNotes = 3;
    // Printed in the sheet's OPERATOR field. Empty leaves a ruled blank
    // rather than guessing, and $USER is only a default.
    std::string calOperator;
    bool calOperatorGiven = false;
    bool noProfile = false, approve = false;
};

// Printing needs a file to submit; when no -o was named both the poster and
// the target paths fall back to this one scratch PDF.
const char* kTempPrintPdf = "/tmp/lre_print.pdf";

// The queue this run is FOR, whether or not anything is being submitted:
// --print names it and submits, --queue only names it.
const std::string& liveQueue(const Args& a) {
    return a.printQueue.empty() ? a.bindQueue : a.printQueue;
}

std::string readTextFile(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw std::runtime_error("cannot read " + path);
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

void writeTextFile(const std::string& path, const std::string& text) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) throw std::runtime_error("cannot write " + path);
    f << text;
    f.flush();
    if (!f) throw std::runtime_error("failed while writing " + path);
}

bool parsePair(const std::string& s, char sep, double& a, double& b) {
    const size_t i = s.find(sep);
    if (i == std::string::npos) return false;
    a = std::stod(s.substr(0, i));
    b = std::stod(s.substr(i + 1));
    return true;
}

// The CLI spells the match modes "area"/"gray"; the profile format (and
// every error message the engine raises) spells them "areaMix"/"flatGray".
// Translate here so the short spelling exists in exactly one place.
std::string matchModeToken(const std::string& s) {
    if (s == "area" || s == "areaMix") return "areaMix";
    if (s == "gray" || s == "grey" || s == "flatGray") return "flatGray";
    throw std::runtime_error("--match-mode wants area|gray");
}

// THE single interpretation of --profile-check, shared by "apply this LUT to
// this render" and "fold this round into this profile" so the two can never
// disagree about what counts as a mismatch. Reports every difference in the
// engine's own words and returns true when the caller must refuse.
//
// strict rejects any difference at all; warn (the default) rejects only a
// change of dot geometry, because dot gain is a perimeter effect and a
// transfer measured on other geometry is worse than none, while reporting
// the differences that provably cannot change it; off is silent and accepts.
bool bindingRejected(const screen::BindResult& b, const std::string& check,
                     const std::string& what) {
    const bool geometry = b.status == screen::BindStatus::Mismatched ||
                          b.status == screen::BindStatus::Unusable;
    const bool any = geometry || b.status == screen::BindStatus::Tolerated;
    const bool reject = check == "strict"  ? any
                        : check == "warn" ? geometry
                                          : false;
    if (check != "off" && any) {
        std::fprintf(stderr, "%s: %s: %s\n", reject ? "error" : "warning",
                     what.c_str(), b.summary.c_str());
        for (const std::string& d : b.differences)
            std::fprintf(stderr, "  %s\n", d.c_str());
    }
    return reject;
}

// --- print quality IS the resolution control ---------------------------
//
// Resolution is not a settable option on a driverless queue: `lpoptions -l`
// offers none and the printer advertises printer-resolution-supported =
// 600dpi. The PPD is where the truth lives, as three setpagedevice snippets
// (read off the real Brother queues, 2026-07-25):
//
//   *cupsPrintQuality Draft:  "<</cupsInteger1 3 /HWResolution[300 300]>>…"
//   *cupsPrintQuality Normal: "<</cupsInteger1 4 /HWResolution[600 600]>>…"
//   *cupsPrintQuality High:   "<</cupsInteger1 5 /HWResolution[1200 1200]>>…"
//
// So the quality flag decides the device resolution, and a --dpi that
// disagrees with it is not a cosmetic mismatch: a 1200 dpi plane submitted
// at Normal is resampled to 600 by the filter chain and comes back with 242
// distinct grey values where the plane held 2. Every dot we screened is
// gone — the one thing this whole RIP exists to prevent.
//
// Hence: derive the quality from the layout dpi unless the user typed one,
// and read the PPD to confirm the mapping rather than trusting a constant
// (an HL-L2350DW's sibling that tops out at 600 declares High = 600, and
// telling it High means 1200 would be exactly the silent resample again).
// Degrade gracefully: the Epson queue on this same machine maps resolution
// through *Resolution and declares no per-quality HWResolution at all.
const char* const kQualityNames[3] = {"Draft", "Normal", "High"};

struct QualityMap {
    std::string ppdPath;      // "" when no PPD could be read
    int dpi[3] = {0, 0, 0};   // parallel to kQualityNames; 0 = undeclared
    bool known() const { return dpi[0] > 0 || dpi[1] > 0 || dpi[2] > 0; }
    int dpiFor(const std::string& q) const {
        for (int i = 0; i < 3; ++i)
            if (q == kQualityNames[i]) return dpi[i];
        return 0;   // a numeric 3/4/5, or a name this PPD does not map
    }
};

// Parse `*cupsPrintQuality <Name>: "…HWResolution[N N]…"` out of a queue's
// PPD. Only unprefixed lines count: a PPD also carries localized copies
// (*nl.…, *fr.…) and bare `*cupsPrintQuality Draft` lines inside constraint
// blocks, and neither describes this queue's resolution.
QualityMap readQualityMap(const std::string& queue) {
    QualityMap m;
    if (queue.empty()) return m;
    std::vector<std::string> paths;
    // CUPS_SERVERROOT first so a test or a non-standard install still works.
    if (const char* root = std::getenv("CUPS_SERVERROOT"))
        if (*root) paths.push_back(std::string(root) + "/ppd/" + queue + ".ppd");
    paths.push_back("/etc/cups/ppd/" + queue + ".ppd");
    std::ifstream f;
    for (const std::string& p : paths) {
        f.open(p, std::ios::binary);
        if (f) {
            m.ppdPath = p;
            break;
        }
        f.clear();
    }
    if (!f) return m;
    const std::string key = "*cupsPrintQuality ";
    std::string line;
    while (std::getline(f, line)) {
        if (line.size() <= key.size() ||
            line.compare(0, key.size(), key) != 0)
            continue;
        const size_t res = line.find("HWResolution");
        if (res == std::string::npos) continue;
        // The keyword runs to the first ':', '/' (a translation string) or
        // space.
        size_t end = key.size();
        while (end < line.size() && line[end] != ':' && line[end] != '/' &&
               !std::isspace(static_cast<unsigned char>(line[end])))
            ++end;
        const std::string name = line.substr(key.size(), end - key.size());
        // First integer after HWResolution: the x resolution. These engines
        // are square, and a non-square mode is not something this pipeline
        // could screen for anyway.
        size_t i = res;
        while (i < line.size() && !std::isdigit(static_cast<unsigned char>(line[i])))
            ++i;
        if (i >= line.size()) continue;
        int value = 0;
        for (; i < line.size() && std::isdigit(static_cast<unsigned char>(line[i]));
             ++i)
            value = value * 10 + (line[i] - '0');
        if (value <= 0) continue;
        for (int k = 0; k < 3; ++k)
            if (name == kQualityNames[k]) m.dpi[k] = value;
    }
    return m;
}

// cupsPrintQuality is an enum of three names; accept them in any case.
// Anything else passes through untouched, because a queue may legitimately
// take the IPP integers 3/4/5 and it is not this function's business to
// refuse them. (The old code uppercased the first character only, so
// "DRAFT" reached the queue verbatim and was silently ignored.)
std::string canonicalQuality(const std::string& s) {
    std::string low = s;
    std::transform(low.begin(), low.end(), low.begin(), ::tolower);
    if (low == "draft") return kQualityNames[0];
    if (low == "normal") return kQualityNames[1];
    if (low == "high") return kQualityNames[2];
    return s;
}

// The fallback mapping, used only when no PPD declares one.
const char* standardQualityForDpi(int dpi) {
    if (dpi >= 1200) return kQualityNames[2];
    if (dpi >= 600) return kQualityNames[1];
    return kQualityNames[0];
}

// The quality to ask for at `dpi`. Returns the resolution that pick will
// really print at, or 0 when nothing declared it; `why` gets a sentence
// naming the evidence, so a derived value is never unexplained.
int pickQuality(const QualityMap& qm, int dpi, std::string& quality,
                std::string& why) {
    if (!qm.known()) {
        quality = standardQualityForDpi(dpi);
        why = "assuming the standard Draft/Normal/High = 300/600/1200 "
              "mapping — " +
              (qm.ppdPath.empty()
                   ? std::string("no PPD found for this queue")
                   : qm.ppdPath + " declares no HWResolution per quality");
        return 0;
    }
    // An EXACT match or nothing: upsampling a screened plane blurs every dot
    // edge exactly as badly as downsampling drops dots, so "close enough" is
    // not a thing here.
    for (int i = 0; i < 3; ++i)
        if (qm.dpi[i] == dpi) {
            quality = kQualityNames[i];
            why = qm.ppdPath + " maps " + quality + " -> " +
                  std::to_string(dpi) + " dpi";
            return dpi;
        }
    // No exact match. Take the highest declared resolution at or below the
    // layout's, so the plane is only ever downsampled and never interpolated
    // up; if even the lowest declared resolution is above it, take that.
    int best = -1;
    for (int i = 0; i < 3; ++i)
        if (qm.dpi[i] > 0 && qm.dpi[i] <= dpi &&
            (best < 0 || qm.dpi[i] > qm.dpi[best]))
            best = i;
    if (best < 0)
        for (int i = 0; i < 3; ++i)
            if (qm.dpi[i] > 0 && (best < 0 || qm.dpi[i] < qm.dpi[best]))
                best = i;
    quality = kQualityNames[best];
    why = qm.ppdPath + " declares no quality at " + std::to_string(dpi) +
          " dpi; " + quality + " is " + std::to_string(qm.dpi[best]) + " dpi";
    return qm.dpi[best];
}

// One paragraph the user cannot miss, because the failure it describes is
// invisible on screen and total on paper.
void warnResample(int planeDpi, int deviceDpi, const std::string& quality,
                  const std::string& evidence, const std::string& fix) {
    std::fprintf(stderr,
                 "warning: print quality and layout resolution disagree\n"
                 "  the plane is screened at %d dpi, but quality %s prints "
                 "at %d dpi\n"
                 "  (%s)\n"
                 "  CUPS will resample the plane, and a resampled halftone "
                 "is not a halftone:\n"
                 "  measured, a 1200 dpi plane sent at Normal came back with "
                 "242 grey\n"
                 "  values where the plane held 2. %s\n",
                 planeDpi, quality.c_str(), deviceDpi, evidence.c_str(),
                 fix.c_str());
}

// Make --dpi and cupsPrintQuality agree, once, before anything renders,
// binds or submits.
//
// Called from parseArgs after every flag has been seen, so --quality and
// --dpi may appear in either order, and BEFORE resolveProfile so a derived
// quality lands in the binding the profile is matched against. That also
// means the calibration sheet's setup line and its round skeleton record the
// quality that actually produced the sheet's resolution — the whole print
// path shares one resolved value rather than each deriving its own.
void resolveQuality(Args& a) {
    // Nothing on these paths renders, submits or records a binding, so there
    // is no resolution for a quality to agree with and no reason to speak.
    if (a.listPrinters || !a.listCapsQueue.empty() || !a.reportIn.empty() ||
        !a.emitLstar.empty())
        return;
    const int dpi = a.spec.dpi;
    const QualityMap qm = readQualityMap(liveQueue(a));

    if (!a.quality.empty()) {
        a.quality = canonicalQuality(a.quality);
        std::string want, why;
        const int wantDpi = pickQuality(qm, dpi, want, why);
        const int isDpi = qm.dpiFor(a.quality);
        if (isDpi > 0 && isDpi != dpi) {
            // The PPD says outright that this quality is the wrong
            // resolution. Name the flag that fixes it in EITHER direction:
            // both intents are legitimate and only the user knows which.
            std::string fix = "Use --dpi " + std::to_string(isDpi);
            if (wantDpi == dpi) {
                std::string lower = want;
                std::transform(lower.begin(), lower.end(), lower.begin(),
                               ::tolower);
                fix = "Use --quality " + lower + ", or --dpi " +
                      std::to_string(isDpi);
            }
            warnResample(dpi, isDpi, a.quality,
                         qm.ppdPath + " maps " + a.quality + " -> " +
                             std::to_string(isDpi) + " dpi",
                         fix + " to make them agree.");
        } else if (isDpi == dpi) {
            // The PPD confirms they agree. Nothing to say.
        } else if (want != a.quality) {
            // isDpi == 0: this quality is not one the PPD maps (a numeric
            // IPP 3/4/5, or no PPD at all), so the disagreement is UNPROVEN.
            // Say so quietly rather than crying wolf about a mapping nobody
            // declared — and only when it differs from what we would have
            // chosen, since agreeing with the derivation is not news.
            std::fprintf(stderr,
                         "note: --quality %s was given; %d dpi would "
                         "otherwise select %s (%s)\n",
                         a.quality.c_str(), dpi, want.c_str(), why.c_str());
        }
        return;
    }

    std::string want, why;
    const int gotDpi = pickQuality(qm, dpi, want, why);
    a.quality = want;
    if (gotDpi > 0 && gotDpi != dpi)
        warnResample(dpi, gotDpi, want, why,
                     "Use --dpi " + std::to_string(gotDpi) +
                         " to match the queue.");
    else
        std::fprintf(stderr, "quality: %s for %d dpi (%s)\n", want.c_str(),
                     dpi, why.c_str());
}

// Resolve the calibration profile that applies to this run and fold its
// transfer LUT into the screen params.
//
// Called once, after every flag has been seen, so --profile may appear
// before or after --dpi / --screen / --gray-gamma: the binding is always
// matched against the FINAL values. Because PlaneScreener folds
// ScreenParams::lut at construction, this single assignment corrects every
// render — poster, wedge and calibration sheet alike — with no further
// plumbing. That is what makes the print-match-print loop cheap: round 2's
// sheet is round 1's sheet rendered through the LUT round 1 produced, from
// the same command line plus --cal-round 2.
void resolveProfile(Args& a) {
    if (a.profileCheck != "strict" && a.profileCheck != "warn" &&
        a.profileCheck != "off")
        throw std::runtime_error("--profile-check wants strict|warn|off");
    if (a.noProfile) return;
    // The calibrate, report and emit paths open the profile themselves, and
    // --measure legitimately names one that does not exist yet (round 1), so
    // there is nothing to resolve — and nothing to render through. They must
    // also not inherit the render-time binding check: auditing or dropping a
    // round from a profile calibrated for another queue is exactly the
    // moment you need to be able to read it.
    if (!a.measureIn.empty() || !a.reportIn.empty() || !a.emitLstar.empty() ||
        a.dropRound >= 0)
        return;
    // Nor do the two queue queries, which render nothing. The store scan
    // loads AND re-derives every profile it finds, so it is not free enough
    // to run on `lre --printers`.
    if (a.listPrinters || !a.listCapsQueue.empty()) return;

    const screen::ProfileBinding live = screen::ProfileBinding::fromLive(
        a.sp, a.spec.sheet, liveQueue(a), a.mediaType, a.quality, a.source);
    std::optional<screen::ProfileHit> hit;
    if (!a.profilePath.empty()) {
        // Named explicitly: an unreadable path is fatal, because the user
        // asked for THIS file. Load first, judge the binding second.
        screen::PrinterProfile p = screen::loadProfile(a.profilePath);
        screen::BindResult b = screen::bindProfile(p.binding, live);
        hit = screen::ProfileHit{std::move(p), a.profilePath, std::move(b)};
    } else {
        // The store scan only ever returns an APPROVED profile whose
        // binding is Exact or Tolerated, and skips anything unreadable, so
        // an uncalibrated machine simply finds nothing.
        hit = screen::findProfileFor(live);
    }
    if (!hit) return;

    if (bindingRejected(hit->bind, a.profileCheck, hit->path))
        throw std::runtime_error(
            "the profile does not apply to these print settings; recalibrate, "
            "or pass --no-profile to print uncorrected");
    if (!hit->profile.approved)
        std::fprintf(stderr,
                     "note: %s is not approved yet — using it anyway "
                     "because it was named explicitly\n",
                     hit->path.c_str());

    a.sp.lut = hit->profile.transfer.lut;
    // A cutoff given on the command line wins: it is the one calibration
    // output the user is invited to override by eye.
    if (a.sp.highlightCutoff == 0.0f)
        a.sp.highlightCutoff =
            static_cast<float>(hit->profile.transfer.recommendedCutoff);
    if (!a.sp.lut.empty())
        std::fprintf(stderr,
                     "profile %s: %d round(s), max correction %.4f, "
                     "cutoff %.4f\n",
                     hit->path.c_str(), hit->profile.transfer.roundsUsed,
                     hit->profile.transfer.maxCorrection,
                     static_cast<double>(a.sp.highlightCutoff));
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
        else if (k == "--profile") a.profilePath = need();
        else if (k == "--queue") a.bindQueue = need();
        else if (k == "--profile-dir") a.profileDir = need();
        else if (k == "--no-profile") a.noProfile = true;
        else if (k == "--profile-check") a.profileCheck = need();
        else if (k == "--measure") a.measureIn = need();
        else if (k == "--fit-out") a.fitOut = need();
        else if (k == "--report") a.reportIn = need();
        else if (k == "--emit-lstar") a.emitLstar = need();
        else if (k == "--round-out") a.roundOut = need();
        else if (k == "--drop-round") a.dropRound = std::stoi(need());
        else if (k == "--approve") a.approve = true;
        else if (k == "--grid") {
            // The POSTER's sheet grid, and only that: the calibration sheet
            // no longer has a grid to share the flag with. Its swatches are
            // a contiguous strip whose row count is derived from
            // --min-swatch, so nothing here is read by runCalTarget.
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
        else if (k == "--no-snap") a.spec.snapPage = false;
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
        else if (k == "--cal-round") a.calRound = std::stoi(need());
        else if (k == "--serial") a.calSerial = need();
        else if (k == "--min-swatch") a.calMinSwatch = std::stod(need());
        else if (k == "--no-values") a.calNoValues = true;
        else if (k == "--notes") a.calNotes = std::stoi(need());
        else if (k == "--operator") {
            a.calOperator = need();
            a.calOperatorGiven = true;
        }
        else if (k == "--match-mode") a.matchMode = need();
        else if (k == "--display") a.displayEnc = need();
        else if (k == "--display-gamma") {
            a.displayGamma = std::stod(need());
            a.displayGammaGiven = true;
        } else if (k == "--flare") {
            a.flare = std::stod(need());
            a.flareGiven = true;
        }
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
    // --profile-dir is realized through the store's own first search leg, so
    // the codebase keeps exactly one profile lookup order.
    if (!a.profileDir.empty())
        ::setenv("LRE_PROFILE_DIR", a.profileDir.c_str(), 1);
    // Before resolveProfile: a derived quality is part of the live binding a
    // profile is matched against, and part of what a round records about the
    // sheet it printed.
    resolveQuality(a);
    resolveProfile(a);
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

// Submit `pdfPath` to the queue named by --print, if any. A no-op (success)
// when no queue was named.
//
// Lifted out of runPoster's tail because main() returned runTarget(a) before
// any print code ran, so `--target wedge -o t.pdf --print Q` silently
// ignored --print. That mattered least for the wedge and most for the
// calibration sheet, whose entire loop is print-match-print-again: having to
// hand the PDF to a second tool between every round is what turns a two
// minute job into an abandoned one.
int submitIfRequested(const Args& a, const std::string& pdfPath) {
    if (a.printQueue.empty()) return 0;
    std::vector<std::pair<std::string, std::string>> opts;
    opts.emplace_back("print-scaling", "none"); // 1:1, never resample
    opts.emplace_back("ColorModel", "Gray");
    // Already canonical Draft/Normal/High, and already agreed with --dpi:
    // resolveQuality() derived or checked it before anything rendered, so
    // this path only forwards it. Never empty in practice, because the
    // derivation always picks one — the guard is for a queue whose PPD names
    // no quality at all.
    if (!a.quality.empty())
        opts.emplace_back("cupsPrintQuality", a.quality);
    if (!a.mediaType.empty()) opts.emplace_back("MediaType", a.mediaType);
    if (!a.source.empty()) opts.emplace_back("InputSlot", a.source);
    if (a.copies > 1) opts.emplace_back("copies", std::to_string(a.copies));
    std::string msg;
    const bool ok = submitPrintJob(a.printQueue, pdfPath, opts, msg);
    std::fprintf(stderr, "%s %s\n", ok ? "submitted:" : "print FAILED:",
                 msg.c_str());
    return ok ? 0 : 1;
}

int runPoster(const Args& a) {
    auto srcReader = openReader(a.input);
    const ImageInfo srcInfo = srcReader->info();
    const tile::PosterLayout lo =
        tile::solveLayout(a.spec, srcInfo.width, srcInfo.height);
    std::fprintf(stderr, "%s\n", tile::layoutReport(lo).c_str());
    // The declared page, in pixels, always — a page that quietly shrank by a
    // few microns to land on the pixel grid must never be a surprise, and
    // --dry-run is where a user checks geometry before committing toner.
    std::fprintf(stderr, "%s\n", tile::pageReport(lo).c_str());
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
        outPath = kTempPrintPdf;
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

    return submitIfRequested(a, outPath);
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

// The round skeleton that goes with a printed calibration sheet.
//
// Only buildCalSheet knows which cell got which gray byte, what its exact
// pre-LUT coverage is on this gamma's reachable grid, which four cells are
// hidden duplicates, and what permutation put them there. A --measure file
// carrying anything else describes a different sheet. So the same command
// that prints the sheet writes the file that will report it, with the
// observer's two settles left at -1 for the matcher to fill in.
//
// `lutBefore` is the reason this is not optional: it is the transfer this
// sheet was actually printed through, and without it the round's device
// coverages are unrecoverable and any later refit that drops a round is
// silently wrong (linearize.h). It is never empty — round 1 stores the
// explicit identity.
void writeRoundSkeleton(const Args& a, const tile::CalSheetLayout& lo,
                        const screen::ScreenParams& sp) {
    screen::CalRound r;
    r.index = std::max(1, a.calRound) - 1;
    r.stamp = screen::isoUtcNow();
    r.serial = lo.serial;
    r.permutationSeed = lo.permutationSeed;
    r.mode = screen::matchModeFromName(
        matchModeToken(a.matchMode.empty() ? "area" : a.matchMode));
    if (!a.displayEnc.empty())
        r.display.encoding = screen::displayEncodingFromName(a.displayEnc);
    r.display.gamma = a.displayGamma;
    r.display.flare = a.flare;
    r.grayGamma = a.gs.gamma;
    r.lutBefore = sp.lut.empty() ? screen::identityTransfer() : sp.lut;
    r.cutoffBefore = 0.0f;  // a measurement round always runs at 0
    for (const tile::CalPatch& p : lo.patches) {
        screen::PatchMeasurement m;
        m.index = p.index;
        m.gray = p.grayByte;
        m.coverage = p.actualCoverage;
        m.duplicateOf = p.duplicateOf;
        r.patches.push_back(m);
    }
    const screen::ProfileBinding b = screen::ProfileBinding::fromLive(
        sp, a.spec.sheet, liveQueue(a), a.mediaType, a.quality, a.source);
    writeTextFile(a.roundOut, screen::roundToJson(r, b));
    std::fprintf(stderr,
                 "wrote round skeleton %s (%zu patches; fill in asc/desc "
                 "and feed it back with --measure)\n",
                 a.roundOut.c_str(), r.patches.size());
}

// --- what the sheet PRINTS about the job it came from ------------------
//
// graincore has no clock and no user lookup by design, so the date, the
// time and the operator are INPUTS on CalSheetSpec. This is the CLI's half
// of filling them; CalibrationWindow::sheetSpec() is the GUI's, and the two
// use the SAME field labels so a sheet's provenance reads identically
// whichever tool made it.

// Fixed-decimal, no exponent, no trailing garbage. std::to_string always
// gives 6 decimals and substr-truncating it (what the old setup note did)
// turns 2.2 into "2.20" and 10.5 into "10.5" — a different precision per
// magnitude.
std::string fixed(double v, int dec) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%.*f", dec, v);
    return buf;
}

// The biggest coverage the transfer moves, in coverage points. It is the
// one number that says how hard this correction is working: near 0 means
// the printer was already linear, 15 means round N-1 measured a printer a
// long way off. Empty LUT = identity = no correction at all.
double maxCorrectionPct(const std::vector<float>& lut) {
    double worst = 0.0;
    for (size_t i = 0; i < lut.size(); ++i) {
        const double want =
            static_cast<double>(i) / static_cast<double>(lut.size() - 1);
        worst = std::max(worst, std::fabs(static_cast<double>(lut[i]) - want));
    }
    return worst * 100.0;
}

// The OS user, or "" — never a crash and never a guess. An unset $USER is
// normal (cron, a container, a CI runner), and the field then prints as a
// ruled blank for a hand to fill in, which is exactly right.
std::string osUserName() {
    for (const char* key : {"USER", "LOGNAME"})
        if (const char* v = std::getenv(key))
            if (*v) return v;
    return {};
}

// Local wall clock, split into the two fields the sheet carries. Local and
// not UTC: the sheet is a physical object handled in a room, and "was this
// the sheet I printed after lunch" is the question it has to answer. The
// round JSON keeps the UTC stamp for the machines.
//
// No ':' in the time — the 5x7 mark font has no colon glyph, and
// sanitizeLabel would turn 14:05 into 14-05. "14.05" is deliberate.
void localDateTime(std::string& date, std::string& time) {
    const std::time_t t = std::chrono::system_clock::to_time_t(
        std::chrono::system_clock::now());
    std::tm tmv{};
#ifdef _WIN32
    localtime_s(&tmv, &t);
#else
    localtime_r(&t, &tmv);
#endif
    char d[32], h[32];
    std::strftime(d, sizeof d, "%Y-%m-%d", &tmv);
    std::strftime(h, sizeof h, "%H.%M", &tmv);
    date = d;
    time = h;
}

// One line describing the screen, used both in the header echo and in the
// SCREEN field. lpi and angle only mean anything for ClusteredDot; printing
// them for a blue-noise screen would be provenance that is simply false.
std::string screenSummary(const screen::ScreenParams& sp) {
    std::string s = screen::screenTypeName(sp.type);
    if (sp.type == screen::ScreenType::ClusteredDot)
        s += " " + fixed(static_cast<double>(sp.lpi), 0) + " LPI " +
             fixed(static_cast<double>(sp.angleDeg), 0) + " DEG";
    else
        s += " DOT " + std::to_string(sp.dotSize);
    return s;
}

// --target linearize: the visual-match calibration sheet.
//
// One landscape page, rendered through whatever transfer is in force. That
// is the whole trick of the loop: the command that prints round 1's
// uncorrected sheet prints round 2's validation sheet unchanged once a
// profile exists, so "print, match, print again" is one command repeated
// with --cal-round bumped.
int runCalTarget(const Args& a) {
    std::string outPath = a.output;
    if (outPath.empty()) {
        if (a.printQueue.empty())
            throw std::runtime_error("--target needs -o (or --print)");
        outPath = kTempPrintPdf;
    }

    tile::CalSheetSpec cs;
    cs.sheet = a.spec.sheet;      // buildCalSheet forces landscape
    cs.dpi = a.spec.dpi;
    cs.grayGamma = static_cast<float>(a.gs.gamma);
    // The strip's only shape knob: the row count is derived from it.
    cs.minSwatchWmm = a.calMinSwatch;
    cs.showPatchValues = !a.calNoValues;
    cs.notesLines = std::max(0, a.calNotes);
    // The serial is settled HERE rather than left to buildCalSheet, because
    // the metadata block has to print it and the block is an input to the
    // build: deriving it inside would give the header one serial and the
    // SERIAL field another.
    cs.serial = a.calSerial;
    if (cs.serial.empty())
        cs.serial = tile::calSerial(static_cast<uint64_t>(
            std::chrono::system_clock::now().time_since_epoch().count()));
    cs.roundIndex = std::max(1, a.calRound) - 1;  // header prints ROUND N
    // The header must say which sheet the observer is holding: a corrected
    // sheet matched as if it were uncorrected produces a second correction
    // on top of the first.
    cs.corrected = !a.sp.lut.empty();
    // The setup echo is provenance printed on the paper, so a sheet found
    // in a drawer can still be matched to what made it. It is the one-line
    // version; the metadata block below is the same facts in labelled
    // fields, which is what a human actually reads back.
    std::string note = screenSummary(a.sp);
    note += " " + std::to_string(a.spec.dpi) + " DPI GAMMA " +
            fixed(a.gs.gamma, 2);
    if (!liveQueue(a).empty()) note += " " + liveQueue(a);
    if (!a.mediaType.empty()) note += " " + a.mediaType;
    if (!a.quality.empty()) note += " " + a.quality;
    cs.setupNote = note;

    // --- the metadata block ----------------------------------------------
    //
    // Every field we can answer is PRINTED; only what a human must supply is
    // left ruled and blank. An empty value is not an omission — it renders
    // as a labelled blank, so "no media was named" and "write the media
    // here" are the same thing on paper, which is what you want.
    std::string date, time;
    localDateTime(date, time);
    // QUALITY carries the resolution it selects, because on these queues the
    // quality keyword IS the resolution control (see readQualityMap above)
    // and a sheet that records "Normal" without saying 600 dpi has recorded
    // nothing checkable.
    std::string quality = a.quality;
    if (!quality.empty()) {
        const int qdpi = readQualityMap(liveQueue(a)).dpiFor(quality);
        if (qdpi > 0) quality += " " + std::to_string(qdpi) + " DPI";
    }
    std::string correction = "UNCORRECTED";
    if (cs.corrected)
        correction = "CORRECTED MAX " + fixed(maxCorrectionPct(a.sp.lut), 1) +
                     " PCT";
    cs.info = {
        {"PRINTER", liveQueue(a)},
        {"MEDIA", a.mediaType},
        {"QUALITY", quality},
        {"SOURCE", a.source},
        {"RESOLUTION", std::to_string(cs.dpi) + " DPI"},
        {"SCREEN", screenSummary(a.sp)},
        {"GRAY GAMMA", fixed(a.gs.gamma, 2)},
        {"CORRECTION", correction},
        {"ROUND", std::to_string(cs.roundIndex + 1)},
        {"SERIAL", cs.serial},
        {"DATE", date},
        {"TIME", time},
        {"OPERATOR", a.calOperatorGiven ? a.calOperator : osUserName()},
    };
    // The three numbers the sheet has nowhere else to record and the engine
    // can never know: they come off a densitometer and out of a paper wrapper.
    cs.writeIn = {"MEASURED DMAX", "MEASURED DMIN", "PAPER BATCH"};

    const tile::CalSheetLayout lo = tile::buildCalSheet(cs);
    const tile::PosterLayout page = tile::calSheetPageLayout(cs);

    // A measurement round runs with NO highlight cutoff. The cutoff is a
    // discontinuous floor applied AFTER the transfer (screen.cpp), so it
    // would crush exactly the highlights this sheet exists to measure —
    // renderCalSheet refuses one outright. It is an OUTPUT of the fit, not
    // an input, so dropping it here costs nothing: the poster prints with
    // it, the measurement does not.
    screen::ScreenParams sp = a.sp;
    if (sp.highlightCutoff > 0.0f) {
        std::fprintf(stderr,
                     "note: highlight cutoff %.4f is not applied to the "
                     "calibration sheet (it would crush the highlights "
                     "being measured)\n",
                     static_cast<double>(sp.highlightCutoff));
        sp.highlightCutoff = 0.0f;
    }
    sp.dpi = cs.dpi;               // renderCalSheet insists these agree
    sp.grayGamma = cs.grayGamma;

    screen::BitPlane bits;
    tile::renderCalSheet(lo, page, sp, bits, a.threads);
    tile::writeCalSheetPdf(page, bits, outPath);
    // The strip, as SOLVED — the row count and the swatch width are outputs
    // of the layout, not settings, so echoing what was asked for would tell
    // the user nothing about the sheet they are holding.
    std::fprintf(stderr,
                 "wrote calibration sheet %s: round %d, serial %s, %zu "
                 "swatches in %d strip row%s of %.1f mm (+%d repeats), "
                 "%s, %d dpi, %.1f x %.1f mm landscape\n",
                 outPath.c_str(), cs.roundIndex + 1, lo.serial.c_str(),
                 lo.patches.size(), lo.stripRows,
                 lo.stripRows == 1 ? "" : "s", lo.swatchWmm, lo.repeatCount,
                 cs.corrected ? "CORRECTED" : "UNCORRECTED", lo.dpi,
                 page.paperWmm, page.paperHmm);
    std::fprintf(stderr, "metadata block: %zu printed field%s, %zu write-in "
                         "blank%s, %d note line%s\n",
                 cs.info.size(), cs.info.size() == 1 ? "" : "s",
                 cs.writeIn.size(), cs.writeIn.size() == 1 ? "" : "s",
                 cs.notesLines, cs.notesLines == 1 ? "" : "s");
    std::fprintf(stderr, "%s\n", tile::pageReport(page).c_str());
    if (!a.roundOut.empty()) writeRoundSkeleton(a, lo, sp);
    return submitIfRequested(a, outPath);
}

int runTarget(const Args& a) {
    if (a.target == "linearize") return runCalTarget(a);
    // Same rule as the poster path: printing needs a file to submit, so an
    // absent -o is only an error when nothing is going to a queue either.
    std::string outPath = a.output;
    if (outPath.empty()) {
        if (a.printQueue.empty())
            throw std::runtime_error("--target needs -o (or --print)");
        outPath = kTempPrintPdf;
    }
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
            // " PCT", not "%": the 5x7 mark font (marks.cpp:17-59) has no
            // '%' glyph and drawText still advances the pen for an unknown
            // one, so every band used to print "50 " with a silent gap.
            tile::drawText((std::to_string(pct) + " PCT").c_str(), 40,
                           bandTop + (H / steps) / 2 - 35, 10, ink);
        }
    } else {
        throw std::runtime_error("unknown target: " + a.target +
                                 " (pixelgrid|wedge|linearize)");
    }

    PdfWriter pdf(outPath);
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
                 outPath.c_str(), lo.dpi);
    // The pixelgrid target is the one that MEASURES page-edge resampling, so
    // its own page geometry is part of the result, not a footnote.
    std::fprintf(stderr, "%s\n", tile::pageReport(lo).c_str());
    return submitIfRequested(a, outPath);
}

// --- calibration: fold, audit, re-derive ------------------------------

// One human-readable audit of a profile: what it is only valid for, every
// round that went into it INCLUDING the dropped ones (a calibration whose
// history you cannot see is one you cannot trust), the fit's diagnostics,
// and — with `samples` — the transfer itself as 21 evenly spaced values.
void printProfileSummary(const screen::PrinterProfile& p,
                         const std::string& path, bool samples) {
    const screen::ProfileBinding& b = p.binding;
    std::fprintf(stdout, "%s\n", path.c_str());
    std::fprintf(stdout, "  name       %s\n",
                 p.name.empty() ? "(unnamed)" : p.name.c_str());
    // Only an approved profile is ever auto-applied by the store scan, so
    // "NO" is the single most useful word in this report.
    const std::string approval =
        p.approved ? "yes (after round " + std::to_string(p.approvedRound) + ")"
                   : "NO — it will not auto-apply";
    std::fprintf(stdout, "  approved   %s\n", approval.c_str());
    std::fprintf(stdout, "  created    %s\n  updated    %s\n",
                 p.created.c_str(), p.updated.c_str());
    std::fprintf(stdout, "  binding    queue %s / media %s / quality %s / "
                         "source %s\n",
                 b.queue.empty() ? "-" : b.queue.c_str(),
                 b.mediaType.empty() ? "-" : b.mediaType.c_str(),
                 b.quality.empty() ? "-" : b.quality.c_str(),
                 b.source.empty() ? "-" : b.source.c_str());
    std::fprintf(stdout, "             %s dot %d, %d dpi",
                 screen::screenTypeName(b.screen), b.dotSize, b.dpi);
    if (b.screen == screen::ScreenType::ClusteredDot)
        std::fprintf(stdout, ", %.1f lpi at %.1f deg",
                     static_cast<double>(b.lpi),
                     static_cast<double>(b.angleDeg));
    std::fprintf(stdout, "\n             paper %.1f x %.1f mm, hw margin "
                         "%.2f mm, gray gamma %.2f (recorded only)\n",
                 b.paperW, b.paperH, b.hardwareMargin, b.grayGamma);
    std::fprintf(stdout, "  grid       %dx%d, match mode %s\n", p.cols, p.rows,
                 screen::matchModeName(p.mode));

    std::fprintf(stdout, "  rounds     %d retained of %zu\n",
                 p.retainedRoundCount(), p.rounds.size());
    for (const screen::CalRound& r : p.rounds) {
        std::fprintf(stdout, "    round %d  %-8s serial %-6s %s  %zu patches",
                     r.index + 1, r.retained ? "retained" : "DROPPED",
                     r.serial.empty() ? "-" : r.serial.c_str(),
                     r.stamp.empty() ? "-" : r.stamp.c_str(),
                     r.patches.size());
        // Scoring a round means normalizing it, which throws on a round that
        // is not matched far enough to be scored yet. That is information,
        // not a failure: print the reason and carry on.
        try {
            const screen::RoundQuality q =
                screen::normalizeRound(r, 1.0, screen::FitOptions{}).q;
            std::fprintf(stdout,
                         "\n              %s  sigma %.2f dL*, duplicates "
                         "%.2f dL*, paper uniformity %.2f dL*\n",
                         q.verdict.c_str(), q.sigmaLstar, q.duplicateLstar,
                         q.whiteUniformityLstar);
            std::fprintf(stdout,
                         "              residual before correction: rms "
                         "%.4f, max %.4f; %d inversion(s)\n",
                         q.residualRms, q.residualMax, q.inversions);
            for (const std::string& n : q.notes)
                std::fprintf(stdout, "              - %s\n", n.c_str());
        } catch (const std::exception& e) {
            std::fprintf(stdout, "\n              not scorable: %s\n",
                         e.what());
        }
    }

    const screen::TransferFit& t = p.transfer;
    if (t.lut.empty()) {
        std::fprintf(stdout, "  transfer   none (no retained rounds; the "
                             "screener runs uncorrected)\n");
    } else {
        std::fprintf(stdout,
                     "  transfer   max correction %.4f, ink onset %.4f, "
                     "shadow plateau %.4f\n",
                     t.maxCorrection, t.inkOnsetCoverage, t.shadowPlateau);
        std::fprintf(stdout,
                     "             recommended cutoff %.4f, %d patch(es) "
                     "over %d round(s), %d skipped\n",
                     t.recommendedCutoff, t.patchesUsed, t.roundsUsed,
                     t.patchesSkipped);
        if (samples) {
            // 21 samples read through applyTransfer, i.e. through exactly
            // the arithmetic the screener's fold uses — so what is printed
            // here is what the plane will command, not an approximation.
            std::fprintf(stdout, "             c -> T(c):\n");
            for (int i = 0; i <= 20; ++i) {
                const float c = static_cast<float>(i) / 20.0f;
                std::fprintf(stdout, "               %.2f -> %.4f\n",
                             static_cast<double>(c),
                             static_cast<double>(
                                 screen::applyTransfer(t.lut, c)));
            }
        }
    }
    const std::string problems = p.validate();
    if (!problems.empty())
        std::fprintf(stdout, "  notes\n    %s\n", problems.c_str());
}

// A profile's transfer is only defined for the screen it was measured on.
// Threshold has no tone to linearize at all (maskThreshold is a constant),
// so a monotone LUT would only relocate one black/white cut point — refusing
// is the honest answer, not applying something that looks like a curve.
void refuseUnlinearizable(const screen::ProfileBinding& b) {
    if (b.screen == screen::ScreenType::Threshold)
        throw std::runtime_error(
            "a fixed threshold screen has no tone to linearize; calibrate "
            "the screen you will actually print with");
}

// The writable profile store for this run: --profile-dir if given (it was
// pushed into the store's own first search leg), else the user store.
std::string writableProfileDir(const Args& a) {
    return a.profileDir.empty() ? screen::userProfileDir() : a.profileDir;
}

// --measure / --drop-round: fold a matched round in, re-derive from ALL
// retained rounds, and save.
//
// The raw rounds are the source of truth and the LUT is a cache, so this
// never composes corrections on top of each other: it re-fits the printer's
// response from every retained round at once, each re-anchored to the device
// coverage it was actually printed at. That is exactly why dropping a badly
// matched round is a correct operation rather than an apology.
int runCalibrate(const Args& a) {
    screen::ProfileBinding roundBinding;
    std::optional<screen::CalRound> incoming;
    if (!a.measureIn.empty()) {
        incoming =
            screen::roundFromJson(readTextFile(a.measureIn), &roundBinding);
        // Overrides apply only when the user actually typed them: a round
        // file that says flatGray must never be silently re-read as areaMix,
        // because the same numbers then mean 0..255 codes instead of 0..1
        // area fractions and the fit would be nonsense that looks fine.
        if (!a.matchMode.empty())
            incoming->mode =
                screen::matchModeFromName(matchModeToken(a.matchMode));
        if (!a.displayEnc.empty())
            incoming->display.encoding =
                screen::displayEncodingFromName(a.displayEnc);
        if (a.displayGammaGiven) incoming->display.gamma = a.displayGamma;
        if (a.flareGiven) incoming->display.flare = a.flare;
    }

    // Where the profile lives. Without --profile the round's own binding
    // names it, through the same slug the store and the GUI use.
    std::string path = a.profilePath;
    if (path.empty()) {
        if (!incoming)
            throw std::runtime_error(
                "--drop-round needs --profile to say which profile to "
                "re-derive");
        path = (std::filesystem::path(writableProfileDir(a)) /
                screen::profileSlug(roundBinding))
                   .string();
    }

    screen::PrinterProfile prof;
    const bool fresh = !std::filesystem::exists(path);
    if (fresh) {
        if (!incoming)
            throw std::runtime_error("no printer profile at " + path);
        // Round 1: the round's own binding IS the profile's binding, since
        // it records the settings the sheet was printed under.
        prof.binding = roundBinding;
        prof.created = screen::isoUtcNow();
        // The slug without its extension: a name, not a filename.
        prof.name = screen::profileSlug(roundBinding);
        if (prof.name.size() > 5 &&
            prof.name.compare(prof.name.size() - 5, 5, ".json") == 0)
            prof.name.resize(prof.name.size() - 5);
        prof.mode = incoming->mode;
        // PrinterProfile::cols/rows are left at their defaults. They were
        // the sheet's patch grid, and the sheet has no grid any more — the
        // swatches are one contiguous strip whose row count the layout
        // derives. The field survives only as the cell-naming hint
        // printer_profile.cpp gives a round's JSON, so inventing a number
        // here from a flag that no longer describes the paper would be a
        // lie recorded in a file that outlives the sheet.
        //
        // The ladder is provenance: the distinct coverages this sheet asked
        // for, ascending. Nothing reads it, everything debugging does.
        for (const screen::PatchMeasurement& m : incoming->patches)
            prof.ladder.push_back(m.coverage);
        std::sort(prof.ladder.begin(), prof.ladder.end());
        prof.ladder.erase(std::unique(prof.ladder.begin(), prof.ladder.end()),
                          prof.ladder.end());
    } else {
        prof = screen::loadProfile(path);
        if (incoming &&
            bindingRejected(screen::bindProfile(prof.binding, roundBinding),
                            a.profileCheck, path))
            throw std::runtime_error(
                "this round was measured under different print settings than "
                "the profile it would join; calibrate it into a profile of "
                "its own instead");
    }
    refuseUnlinearizable(prof.binding);

    // The LUT as it stands BEFORE this fit, kept so approving a new one
    // leaves the last approved table one command from being restored.
    const std::vector<float> priorLut = prof.transfer.lut;

    if (incoming) {
        // The round's position in the profile is the profile's business, not
        // the file's: a hand-authored index would collide or leave a hole.
        incoming->index = static_cast<int>(prof.rounds.size());
        if (incoming->stamp.empty()) incoming->stamp = screen::isoUtcNow();
        prof.rounds.push_back(*incoming);
    }
    if (a.dropRound >= 0) {
        // 1-based, matching what the sheet header prints and what --report
        // lists, because that is the only number the user has ever seen.
        if (a.dropRound < 1 ||
            a.dropRound > static_cast<int>(prof.rounds.size()))
            throw std::runtime_error(
                "--drop-round wants a round between 1 and " +
                std::to_string(prof.rounds.size()));
        prof.rounds[static_cast<size_t>(a.dropRound) - 1].retained = false;
        std::fprintf(stderr, "round %d marked not retained\n", a.dropRound);
        // An approved profile auto-applies to every later render. Dropping a
        // round changes the fitted LUT, so the table the user actually
        // approved no longer exists and the approval is a claim about
        // something gone. Withdraw it unless this same command re-approves
        // the new fit: a silently auto-applying correction nobody has looked
        // at is the one failure mode this whole feature exists to avoid.
        if (prof.approved && !a.approve) {
            prof.approved = false;
            std::fprintf(stderr,
                         "approval withdrawn: the LUT it was granted for no "
                         "longer exists. Re-run with --approve after "
                         "checking a validation sheet.\n");
        }
    }
    if (prof.rounds.empty())
        throw std::runtime_error("this profile has no measurement rounds");

    prof.rederive();  // retained rounds -> transfer; throws with a sentence
    prof.updated = screen::isoUtcNow();
    if (prof.created.empty()) prof.created = prof.updated;
    if (a.approve) {
        if (prof.approved && !priorLut.empty()) prof.lutPrevious = priorLut;
        prof.approved = true;
        prof.approvedRound = prof.retainedRoundCount();
    }

    const std::string dest = a.fitOut.empty() ? path : a.fitOut;
    screen::saveProfile(prof, dest);
    printProfileSummary(prof, dest, false);
    // The number that decides whether to print another sheet. The header's
    // own guidance: below ~0.015 accept, do not iterate.
    if (const screen::CalRound* last = prof.lastRetainedRound()) {
        try {
            const double res = screen::roundResidual(*last);
            std::fprintf(stdout,
                         "  last round was already within %.4f of linear "
                         "— %s\n",
                         res,
                         res < 0.015
                             ? "good enough, accept it"
                             : "print another sheet through this profile");
        } catch (const std::exception&) {
            // Unscorable rounds are already reported by the summary above.
        }
    }
    if (!a.approve)
        std::fprintf(stdout,
                     "  not approved — re-run with --approve once a "
                     "validation sheet looks right\n");
    return 0;
}

int runProfileReport(const Args& a) {
    const screen::PrinterProfile p = screen::loadProfile(a.reportIn);
    printProfileSummary(p, a.reportIn, true);
    return 0;
}

// --emit-lstar: the perceptual re-spacing, as a --curve string.
//
// Deliberately NOT part of the transfer, and the file says so out loud. An
// L*-aimed LUT shifts mid-tone by ~0.22 coverage, which is a legitimate
// creative choice and a catastrophic linearization: the screener's model is
// reflectance = 1 - coverage, so it would stop the preflight predicting the
// print. It belongs in TONE, strictly upstream of the screener.
int runEmitLstar(const Args& a) {
    if (a.profilePath.empty() && a.reportIn.empty())
        throw std::runtime_error(
            "--emit-lstar needs --profile (or --report) to take the paper "
            "and toner endpoints from");
    const screen::PrinterProfile p = screen::loadProfile(
        a.profilePath.empty() ? a.reportIn : a.profilePath);

    // The endpoints belong to the round that measured them where they are
    // recoverable. In AreaMix the endpoint matches are area fractions, not
    // luminances, so there is nothing to recover and the defaults stand —
    // which is honest: no instrument was used.
    double paperY = 0.90, tonerY = 0.04;
    std::string where = "generic paper/toner defaults (no instrument)";
    if (const screen::CalRound* r = p.lastRetainedRound()) {
        if (r->mode == screen::MatchMode::FlatGray) {
            try {
                const screen::RoundQuality q =
                    screen::normalizeRound(*r, 1.0, screen::FitOptions{}).q;
                paperY = r->display.luminance(q.whiteMatch);
                tonerY = r->display.luminance(q.blackMatch);
                where = "round " + std::to_string(r->index + 1) +
                        "'s own flatGray endpoint matches";
            } catch (const std::exception&) {
                // Keep the defaults; the round is not scorable.
            }
        }
    }
    const Curve c = screen::perceptualToneCurve(
        paperY, tonerY, static_cast<float>(a.gs.gamma));

    std::string s;
    for (const CurvePoint& pt : c.points()) {
        char buf[64];
        std::snprintf(buf, sizeof buf, "%s%.6f:%.6f", s.empty() ? "" : ",",
                      static_cast<double>(pt.x), static_cast<double>(pt.y));
        s += buf;
    }
    writeTextFile(a.emitLstar, s + "\n");
    std::fprintf(stderr,
                 "wrote %s: %zu-point L* tone curve from %s, for gray gamma "
                 "%.2f.\nPass it to --curve (TONE), never to a transfer.\n",
                 a.emitLstar.c_str(), c.points().size(), where.c_str(),
                 a.gs.gamma);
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
        if (!a.emitLstar.empty()) return runEmitLstar(a);
        if (!a.reportIn.empty()) return runProfileReport(a);
        if (!a.measureIn.empty() || a.dropRound >= 0) return runCalibrate(a);
        if (!a.target.empty()) return runTarget(a);
        if (a.input.empty())
            throw std::runtime_error("an input image is required");
        return runPoster(a);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "error: %s\n\n%s", e.what(), kUsage);
        return 1;
    }
}
