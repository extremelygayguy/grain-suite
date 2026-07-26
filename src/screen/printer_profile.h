// A per printer x paper x screen calibration profile: the binding it is
// only valid for, every raw measurement round (so it can be re-derived,
// continued, or partially discarded without reprinting anything), and the
// derived transfer LUT.
//
// The raw rounds are the SOURCE OF TRUTH and the LUT is a cache:
// loadProfile() always re-derives, and a stored LUT that disagrees by more
// than 1e-5 is replaced and noted. That is what makes "drop the round I
// measured badly" a correct operation rather than an approximation.
#pragma once
#include <optional>
#include <string>
#include <vector>

#include "screen/linearize.h"
#include "screen/screen.h"
#include "tile/layout.h"

namespace grain::screen {

// Everything a transfer LUT is only valid for.
//
// Physical dot gain is a PERIMETER effect, so anything that changes dot
// geometry invalidates the profile. Deliberately ABSENT:
//   grayGamma       — the LUT's domain is coverage, so it is formally
//                     gamma-invariant; only the SET of sampled coverages
//                     changes (recorded separately, informational)
//   seed            — the blue-noise mask is a full threshold permutation
//                     per tile (screen.cpp:148-153), so a reseed changes
//                     WHICH dots, not HOW MANY
//   highlightCutoff — an OUTPUT of calibration, not an input. Putting it
//                     in the key would make the profile refuse to apply
//                     the instant the user accepts the cutoff the wizard
//                     recommends
//   blueMix         — only the parked screen types use it, and they are
//                     not calibratable
struct ProfileBinding {
    std::string queue, mediaType, quality, source;
    int dpi = 600;
    ScreenType screen = ScreenType::BlueNoise;
    int dotSize = 1;
    float lpi = 106.0f;      // ClusteredDot only; compared only for it
    float angleDeg = 45.0f;  // ClusteredDot only
    // Recorded, never part of the match:
    double paperW = 210.0, paperH = 297.0, hardwareMargin = 4.32;
    double grayGamma = 2.2;

    static ProfileBinding fromLive(const ScreenParams& sp,
                                   const tile::SheetSpec& sheet,
                                   const std::string& queue,
                                   const std::string& mediaType,
                                   const std::string& quality,
                                   const std::string& source);
};

enum class BindStatus {
    Exact,      // apply silently
    Tolerated,  // apply, and tell the user exactly what differs
    Mismatched, // do NOT apply; offer recalibration or an explicit override
    Unusable,   // this screen type has no tone to linearize (Threshold:
                // maskThreshold returns a constant, screen.cpp:428-429, so
                // a monotone LUT only relocates one black/white cut point)
};

struct BindResult {
    BindStatus status = BindStatus::Mismatched;
    std::vector<std::string> differences; // one human sentence per field
    std::string summary;                  // one line for the status pill
};
BindResult bindProfile(const ProfileBinding& profile,
                       const ProfileBinding& live);

struct PrinterProfile {
    int version = 1;
    std::string name, created, updated;   // ISO-8601 UTC
    bool approved = false;                // only approved profiles auto-apply
    int approvedRound = 0;
    ProfileBinding binding;
    MatchMode mode = MatchMode::AreaMix;
    int cols = 5, rows = 4;
    std::vector<double> ladder;           // the coverage rungs used
    std::vector<CalRound> rounds;         // raw, chronological
    TransferFit transfer;                 // ALWAYS recomputed by rederive()
    std::vector<float> lutPrevious;       // the last approved LUT, for a
                                          // one-click revert
    // Non-fatal repairs the reader made, in the reader's words: a stored
    // LUT that disagreed with the rounds it claims to come from, a patch
    // coverage recomputed from its gray byte. They are NOT errors — the
    // file loaded and the profile is usable — but they say the file on
    // disk is no longer exactly what is in memory, so validate() reports
    // them after any hard error and a save writes the repaired truth.
    std::vector<std::string> notes;

    void rederive();                      // retained rounds -> transfer
    std::string validate() const;         // "" when clean; see below
    int retainedRoundCount() const;
    const CalRound* lastRetainedRound() const;
};

// Hard errors from validate():
//   1. transfer.lut is neither empty nor exactly 256 entries
//   2. lut[0] != 0.0f        (would ink every paper margin)
//   3. lut[255] != 1.0f
//   4. non-monotone, or an entry outside [0,1]
//   5. binding.screen == ScreenType::Threshold
//   6. a round whose lutBefore is not 256 entries
//   7. version != 1

// JSON. Both throw std::runtime_error with a QMessageBox-ready message.
std::string profileToJson(const PrinterProfile& p);      // dump(2) + "\n"
PrinterProfile profileFromJson(const std::string& text); // calls rederive()
PrinterProfile loadProfile(const std::string& path);
// Atomic: writes <path>.tmp then renames, after moving any existing file
// to <path>.bak. A wrecked profile is always one rename from recovery.
void saveProfile(const PrinterProfile& p, const std::string& path);

// True when the text carries the "lrePrinterProfile" magic key. Used to
// route a dropped .json away from loadLayoutPresetFile, which currently
// receives every .json (app_main.cpp:41-42) and throws "not a Laser Raster
// Engine layout preset" on a profile.
bool looksLikePrinterProfile(const std::string& text);

// ------------------------------------------------------------ the store

// "<queue>__<media>__<screen>-d<dotSize>__<dpi>.json", every component
// through slugify(): [A-Za-z0-9._-] kept, everything else -> '_'.
std::string profileSlug(const ProfileBinding& b);
// In order: $LRE_PROFILE_DIR, userProfileDir(), ./presets/printers.
std::vector<std::string> profileSearchPaths();
// macOS: ~/Library/Application Support/GrainTextureGenerator/
//        Laser Raster Engine/printers      (created on demand)
// else:  $XDG_DATA_HOME (or ~/.local/share)/LaserRasterEngine/printers
// This is the only writable leg. presets/printers/ is a read-only seed and
// is dev-only until the project gains install() rules (it has none today).
std::string userProfileDir();

struct ProfileHit {
    PrinterProfile profile;
    std::string path;
    BindResult bind;
};
// Best APPROVED profile for `live`. Exact beats Tolerated; newer `updated`
// breaks ties; Mismatched and Unusable are never returned. Unreadable or
// malformed files are skipped, never fatal.
std::optional<ProfileHit> findProfileFor(const ProfileBinding& live);

// Screen type <-> profile/CLI vocabulary. STRINGS, not the ints
// settingsToJson uses (tile_window.cpp:470) — that format already needed a
// rescue clause for parked enum values, and a profile should be readable
// by a human debugging a bad calibration.
//   "bluenoise" | "clustered" | "ed" | "white" | "threshold"
// The three parked spectral screens ("pink" | "brown" | "value") are named
// too: a total mapping costs three lines and keeps a profile written for
// one of them round-trippable if they are ever unparked.
const char* screenTypeName(ScreenType t);
ScreenType screenTypeFromName(const std::string& s); // throws on unknown

// The display encoding's profile/CLI vocabulary, same argument. Lives here
// rather than in linearize.h because it exists only for serialization.
//   "srgb" | "gamma" | "measured"        (matches --display)
const char* displayEncodingName(DisplayEncoding e);
DisplayEncoding displayEncodingFromName(const std::string& s); // throws

// Now, as "2026-07-24T10:12:04Z". Every stamp in a profile is written in
// this one format so `updated` can be compared as a plain string.
std::string isoUtcNow();

// The CLI's standalone measurement interchange (magic "lreCalRound": 1).
// The round's own fields sit at the root beside `binding`, so a file can be
// hand-authored without nesting.
std::string roundToJson(const CalRound& r, const ProfileBinding& b);
CalRound roundFromJson(const std::string& text, ProfileBinding* outBinding);

} // namespace grain::screen
