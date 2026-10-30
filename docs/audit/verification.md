# Grain Studio audit verification

This ledger separates source inspection, executable assertions, actual test
execution, and observations that require a person using the native app. A
test's presence in source is never recorded as a passing execution.

## Verified integration state

- Branch: `integrate/task21-prereqs`
- Reviewed head before Task 52 closure: `9138935`
- Base: local `main` at `8d46c8d`
- Integration delta: 43 commits before this closure commit
- Working tree was clean before Task 52 work began.

## Commands actually executed on 2026-09-19

| Check | Result | Evidence boundary |
|---|---|---|
| `cmake --build build --target grain_tests -j4` | PASS | Core target compiled and linked. Existing compiler warnings remained. |
| `./build/grain_tests` | PASS | Printed `all tests passed`; includes Task 21 region/profile fixtures. |
| `cmake --build build --target GrainStudio grain_ui_tests -j4` | PASS | Grain Studio and UI-test target compiled and linked. |
| `ctest --test-dir build --output-on-failure -E '^grain_tests$'` | PASS, 3/3 | `tile_tests`, `lre_ui_tests`, and `grain_ui_tests` executed. |
| `git diff --check` for the Task 21 working diff | PASS | No whitespace errors in the Task 21 patch. |
| `python3 tools/audit_static.py --repo . --check` | PASS | 192 product source/test/preset files hashed; 23 preset JSON fixtures parsed; required source contracts found. |
| Native Grain Studio smoke check with **Open Test Target → Small (1600 × 1200)** | PASS | The generated 16-bit, three-channel target loaded, rendered, and reached `pixel-perfect (full-res)` without an error dialog or crash. |
| `cmake --build build --target grain_tests -j4` after Task 15 | PASS | Physical Grain support/coordinate helpers and assertions compiled and linked. |
| `./build/grain_tests` after Task 15 | PASS | Printed `all tests passed`, including the new finite-support and global-rounding assertions. |
| Build `grain_tests`, `GrainStudio`, and `graingen` after Task 20 | PASS | Explicit `ReaderOptions` compiled through core, GUI, and CLI call paths. |
| `./build/grain_tests` after Task 20 | PASS | Printed `all tests passed`, including independent RAW-option reader/snapshot assertions. |
| `QT_QPA_PLATFORM=offscreen ./build/grain_ui_tests` after Task 20 | PASS | Existing editing-history and file-safety UI coverage remained green. |
| `graingen apply ... --raw-highlight invalid` | PASS (rejected) | Returned an error naming the accepted values and created no output. |
| `./build/grain_tests` after responsive-load repair | PASS | Printed `all tests passed`; cancellation after one bounded decode band published no partial document. |
| `QT_QPA_PLATFORM=offscreen ./build/grain_ui_tests` after responsive-load repair | PASS | Existing GUI assertions remained green. |
| Native 100 MP target load and Cancel | PASS | A modal progress sheet appeared while snapshot I/O ran off-thread; Cancel returned to the responsive main window without publishing the partial source. |
| Build `GrainStudio`, `grain_tests`, and `grain_ui_tests` after Task 22 | PASS | Immutable render-key and document-identity changes compiled across the affected targets. |
| `QT_QPA_PLATFORM=offscreen ./build/grain_ui_tests` after Task 22 | PASS | Pure state transitions rejected pre-edit, prior-document, and stale-exact callbacks while preserving valid identical-content cache reuse. |
| Build `GrainStudio` and `grain_ui_tests` after Task 23 | PASS | All detached workers were replaced by the owned launcher and linked successfully. |
| `QT_QPA_PLATFORM=offscreen ./build/grain_ui_tests` after Task 23 | PASS | Injected failures before render, during render, and before publication each restored the prior busy count and emitted no success. |
| Full `./build/grain_tests` after large-source load repair | PASS | Printed `all tests passed`; mapped RasterStore I/O and the shared exact UNORM16 quantizer preserved existing core behavior. |
| `QT_QPA_PLATFORM=offscreen ./build/grain_ui_tests` after large-source load repair | PASS | Existing GUI assertions remained green. |
| Native `DSCF0057.RAF` load (11662 × 8746, 208.1 MB) | PASS | The responsive app loaded the image from the external SSD in about 59 seconds; the previous stdio snapshot path remained only 17.5% complete after several minutes. |
| `grain_source_benchmark benchmarks/images/local/fuji-gfx-102mp.raf` | PASS | Warm local Release run completed source development and the immutable 102 MP snapshot in 2.242 seconds. |
| Build `GrainStudio` and `grain_ui_tests` after Task 24 | PASS | Immutable bake identity, unique artifact ownership, and exact-cache policy compiled and linked. |
| `QT_QPA_PLATFORM=offscreen ./build/grain_ui_tests` after Task 24 | PASS | Rejected cross-document and re-decoded bake keys, proved unique artifact lifetime, bypassed Original/ICC suffixes, and matched locked/unlocked UNORM16 pixels for an eligible checkpoint fixture. |
| `git diff --check` and `python3 tools/audit_static.py --repo . --check` after Task 24 | PASS | No whitespace errors; 193 source/text files hashed, 23 preset JSON fixtures parsed, static source checks OK. |
| Build `GrainStudio`, `grain_tests`, and `grain_ui_tests` after live-preview and Task 25 changes | PASS | Throttled continuous-edit wiring, shared decimated geometry, and physical source dimensions compiled across GUI and core targets. |
| `./build/grain_tests` after Task 25 | PASS | Printed `all tests passed`; includes checked ceiling division, invalid steps, retained source extents, and nonempty clipped final cells. |
| `QT_QPA_PLATFORM=offscreen ./build/grain_ui_tests` after live-preview changes | PASS | Existing editing history, gesture grouping, preset replacement, and atomic file-safety assertions remained green. |
| `git diff --check` and `python3 tools/audit_static.py --repo . --check` after Task 25 | PASS | No whitespace errors; 194 source/text files hashed, 23 preset JSON fixtures parsed, static source checks OK. |
| Build `grain_tests`, `GrainStudio`, and `graingen` after Task 26 | PASS | Procedural plate input and planner delegation compiled through core, GUI export, and CLI plate paths. |
| `./build/grain_tests` after Task 26 | PASS | Printed `all tests passed`; plate output matched constant-source plan execution and tile sizes 64/127 with original/composite/original routing. |
| `git diff --check` and `python3 tools/audit_static.py --repo . --check` after Task 26 | PASS | No whitespace errors; 194 source/text files hashed, 23 preset JSON fixtures parsed, static source checks OK. |
| Build `grain_tests`, `GrainStudio`, and `graingen` after Task 27 | PASS | Explicit mono adjustment capability and scalar Invert dispatch compiled through core, GUI, and CLI. |
| `./build/grain_tests` after Task 27 | PASS | Printed `all tests passed`; mono Invert values/amounts/opacity passed and unsupported colour adjustments remained explicit. |
| `git diff --check` and `python3 tools/audit_static.py --repo . --check` after Task 27 | PASS | No whitespace errors; 194 source/text files hashed, 23 preset JSON fixtures parsed, static source checks OK. |
| Build `grain_tests`, `GrainStudio`, and `graingen` after Task 28 | PASS | Single-update PNG transform setup, bounded profile policy, and constructor cleanup compiled through all image-reading clients. |
| `./build/grain_tests` after Task 28 | PASS | Printed `all tests passed`; generated gray-alpha 8/16-bit and tRNS fixtures preserved alpha, Adam7 and Gray-profile promotion were rejected, and truncated input released its file. |
| `git diff --check` and `python3 tools/audit_static.py --repo . --check` after Task 28 | PASS | No whitespace errors; 194 source/text files hashed, 23 preset JSON fixtures parsed, static source checks OK. |
| Build `grain_tests`, `GrainStudio`, and `graingen` after Task 29 | PASS | TIFF alpha-association normalization and strict photometric/sample validation compiled through all image-reading clients. |
| `./build/grain_tests` after Task 29 | PASS | Printed `all tests passed`; associated RGBA was normalized to straight colour at 8/16-bit, alpha-zero RGB was cleared, straight RGBA was preserved, invalid metadata was rejected, and output remained tagged unassociated. |
| `git diff --check` and `python3 tools/audit_static.py --repo . --check` after Task 29 | PASS | No whitespace errors; 194 source/text files hashed, 23 preset JSON fixtures parsed, static source checks OK. |
| Build `grain_tests`, `GrainStudio`, and `graingen` after Task 30 | PASS | Bounded EXIF parsing and TIFF orientation validation compiled through all image-reading clients. |
| `./build/grain_tests` after Task 30 | PASS | Printed `all tests passed`; TIFF and little/big-endian JPEG orientations 1–8 accepted only top-left, missing EXIF remained valid, malformed offsets failed safely, and TIFF output stayed top-left. |
| `git diff --check` and `python3 tools/audit_static.py --repo . --check` after Task 30 | PASS | No whitespace errors; 194 source/text files hashed, 23 preset JSON fixtures parsed, static source checks OK. |
| Build `grain_tests`, `grain_ui_tests`, `GrainStudio`, and `graingen` after Task 31 | PASS | Checked TIFF/PNG finalization and constructor cleanup compiled through core, staged GUI export, app, and CLI paths. |
| `./build/grain_tests` after Task 31 | PASS | Printed `all tests passed`; injected TIFF flush and PNG flush/close failures propagated and a second `finish()` remained safe. |
| `QT_QPA_PLATFORM=offscreen ./build/grain_ui_tests` after Task 31 | PASS | Injected finalization failures prevented staged commit and preserved the complete previous destination. |
| `git diff --check` and `python3 tools/audit_static.py --repo . --check` after Task 31 | PASS | No whitespace errors; 195 source/text files hashed, 23 preset JSON fixtures parsed, static source checks OK. |

These are local macOS results, not a cross-platform bit-identity claim.

## Task 32 verification (2026-09-20)

Executed in a disposable Linux (Ubuntu 24.04, x86_64) cloud build, not on
the native macOS host used for every verification above -- flagged in its
own section, not folded into the "local macOS results" table above, so it
is never mistaken for a same-platform re-run.

Two pre-existing, Linux-only portability issues (unrelated to Task 32 and
outside its file list) blocked configuring `graincore` as shipped:
`src/core/resource_limits.h`'s `size_t`/`uint64_t` `checkedAdd`/`checkedMul`
overloads collide on LP64 Linux, where both typedefs name the same
underlying type (distinct types on Apple's toolchain); `src/screen/screen.h`
relies on a transitive `<memory>` include that libc++ provides but
libstdc++ does not. Both were patched **only in a disposable copy of the
tree used for this one build** (never written back to the repository), so
the actual Task 32 diff compiled and ran unmodified. Neither file is part
of Task 32's scope and neither was touched in the repository. Qt6 was not
installed in this sandbox, so `GrainStudio`, `grain_ui_tests`, and
`lre_ui_tests` were not built or run here; the GUI-side refusal added to
`src/gui/main_window.cpp` is source-inspected only for this task.

| Check | Result | Evidence boundary |
|---|---|---|
| `cmake -G Ninja ... && ninja grain_tests tile_tests` (disposable Linux copy; Task 32 diff unmodified) | PASS | `graincore`, `grain_tests`, and `tile_tests` compiled and linked; only the two unrelated files above were patched, and only in the disposable copy. |
| `./tile_tests` | PASS | Printed `tile_tests: all passed`. |
| `./grain_tests` | PASS | Printed `all tests passed`, including the new `testTask32GrayscaleMonoAndAlphaPolicy`: mono export at grayGamma 1.0/1.8/2.2 (tagged and untagged sources) embedded the requested output profile and, for a tagged source, produced distinct pixel encodings per gamma; RGBA+grayscale threw before any destination file existed on disk; RGB and non-grayscale RGBA export were unaffected. |
| `git diff --check` (actual repository) | PASS | No whitespace errors in the Task 32 diff. |
| `python3 tools/audit_static.py --repo . --check` (actual repository) | PASS | 195 source/text files hashed, 23 preset JSON fixtures parsed, static source checks OK. |

The `exportImage()` refusal was not exercised through the live Qt export
dialog in this run. It is a one-line early-return that mirrors the
existing validation block immediately above it in the same function
(the suffix/overwrite checks), and it deliberately matches `openWriter`'s
own refusal message so GUI and core can never disagree about when
grayscale+alpha is rejected.

## Regional exact preview (2026-09-24)

Native macOS (arm64, Release). The exact preview refine called
`renderSnapshotRegion`, which executed the whole plan over the full image
and discarded rows outside the viewport, so a 1200 × 800 refine of a
102 MP source cost as much as a full export. It now renders only what the
region depends on (each pass covers the next pass's rectangle grown by its
context margin); plans with a whole-image solve, or regions whose grown
source exceeds half the image, still run the full plan. Load histograms
now bin the existing ~500k-sample proxy instead of colour-converting every
source pixel.

| Check | Result | Evidence boundary |
|---|---|---|
| Build `grain_tests`, `GrainStudio`, `grain_ui_tests` | PASS | Executor refactor (per-pass rectangles shared by export and preview) compiled across all targets. |
| `./build/grain_tests` | PASS | Printed `all tests passed`, including new `testRegionalSnapshotMatchesExport`: six regions (interior, corners, edges, one pixel) × default and composite-routed test preset × untagged RGB, wide-gamut RGB ICC and gray ICC matched export rows exactly; a Voronoi global-solve stack fell back to the full plan and matched. |
| `QT_QPA_PLATFORM=offscreen ./build/grain_ui_tests` | PASS | Existing GUI assertions remained green. |
| Scratch harness, `fuji-gfx-102mp.raf`, 1200 × 800 centre region | PASS | Portra 400: 9.66 s → 0.24 s. Region output was bit-identical to the same crop of a full render for Portra 400, Cinestill, Bonkers Halation Stip and Silver Halide. |
| `git diff --check` and `python3 tools/audit_static.py --repo . --check` | PASS | No whitespace errors; static source checks OK. |

Not observed: the live GrainStudio window was not driven for this change.
Fit-view refines still render every source pixel (as the pre-Task-21 slab
renderer also did), so they remain proportional to image size.

## Fit-view render speed (2026-09-24)

Native macOS (arm64, Release). Profiling a full-image render showed
film-grain time dominated by libm `sinf`/`cosf`/`logf` inside Box-Muller,
and halation by its clamped scalar convolution. `core/rng.h` now uses
inline log / cos(2πu) approximations (max abs difference from libm
Box-Muller 5.8e-7 over the full 24-bit input grid); per the owner, old
presets are not required to reproduce old exports bit-for-bit. Halation
reads only its own K-pixel support (not the wider shared pass margin),
skips `pow` for knee 1, and runs a vectorised tap-outer convolution; each
pixel sums its taps in the original order.

| Check | Result | Evidence boundary |
|---|---|---|
| Build all targets | PASS | `rng.h` and `halation.cpp` changes compiled; `-Rpass=loop-vectorize` reports every halation pixel loop vectorised (width 4). |
| `./build/grain_tests` | PASS | Printed `all tests passed`, including tile invariance and `testRegionalSnapshotMatchesExport`. |
| `QT_QPA_PLATFORM=offscreen ./build/grain_ui_tests` | PASS | Existing GUI assertions remained green. |
| Scratch harness, `fuji-gfx-102mp.raf`, full-image render | PASS | Portra 400 10.2 → 4.4 s; Cinestill 25.2 → 7.2 s; Bonkers Halation Stip 29.7 → 16.1 s; Silver Halide 3.4 → 3.5 s (unchanged model). 1200 × 800 region crops remained bit-identical to the full render for all four. |

## Static closure result

`python3 tools/audit_static.py --repo . --check` completed successfully.
The recorded source digest was
`1dca4e96ba6447207ee2dd1a4788e6e2b1e3ac3fc76aba819e11aa78b21e2303`.
The digest is evidence of the inspected checkout, not a substitute for test
execution or a cross-platform reproducibility claim.

## Consolidated owner checks

1. In Grain Studio, compare a tagged non-sRGB image at 100% with its exported
   TIFF in a colour-managed viewer; confirm the exact-preview transition does
   not change composition or colour unexpectedly.
2. Exercise a long edit/navigation session with a large source and global
   Voronoi layer; confirm superseded exact renders cancel responsively and
   memory/scratch use remains acceptable.
3. Exercise native file dialogs, RAW redevelopment, render lock, export, and
   LRE handoff using real files, then undo/redo the relevant document edits.

Automated offscreen tests do not replace these native display and workflow
observations.
