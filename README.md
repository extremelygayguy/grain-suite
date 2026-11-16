# Grain Suite

Two applications built on one shared C++ engine (`graincore`):

- **Grain Studio** (+ `graingen` CLI) — non-destructive, physically-grounded
  grain and texture generation for fine-art printing and web delivery.
- **Laser Raster Engine** (+ `lre` CLI) — a tiled-poster print RIP for mono
  laser printers: screens artwork to 1-bit at device resolution and lays
  it out across a grid of sheets (see the LRE section below).

The rest of this document covers the engine and Grain Studio; Laser Raster Engine
has its own section further down.

## Grain Texture Generator (engine + Grain Studio)

Non-destructive, physically-grounded grain texture generation for fine-art
printing and web delivery. This repository contains the **Phase 1 core
engine** from the product specification: an out-of-core tiled rendering
pipeline, the three core grain models, JSON grain-stack presets, and a CLI.

## Status: Phase 1 (core engine + core grain models)

| Spec item | Status |
|---|---|
| Out-of-core tiled rendering pipeline | ✅ streaming bands, O(width × tileSize) memory |
| Film grain (signal-dependent, tone-modulated, stock profiles) | ✅ |
| Stochastic grain (Boolean disc model, scale-invariant) | ✅ |
| Spectral synthesis (white/blue/pink/brown, band-pass, anisotropy) | ✅ |
| Crystallographic grain (silver-halide simulation, after Aurélien Pierre) | ✅ |
| Halation (tinted highlight glow, seam-free neighborhood pipeline) | ✅ |
| Base characteristics (WB, gamma, levels, brightness, contrast, curve, saturation, vibrancy, clarity) | ✅ |
| Per-layer grain response (shadow/highlight ramp, R/G/B channel gains) | ✅ |
| Grain stacks with per-layer opacity + blend modes | ✅ |
| JSON presets (spec schema) | ✅ |
| TIFF + PNG export, 8/16-bit, ICC pass-through, DPI metadata | ✅ |
| Camera RAW input (DNG, CR2/CR3, NEF, ARW, RAF, ORF, RW2, … via LibRaw) | ✅ |
| Pointillist / stipple rendering (dots, polygons, strokes; tone-adaptive) | ✅ |
| Hue-bucket stipple color + B&W mixer adjustment layer (per-hue remap) | ✅ |
| Ink stipple (Texturelabs-style thresholded-noise chain) | ✅ |
| Grain-plate export for external compositing | ✅ |
| Qt 6 GUI (Grain Studio) with live preview | ✅ |
| GPU backends, remaining grain models, batch export | Phase 2/3 |

## Building (macOS)

```sh
brew install cmake ninja libtiff libpng little-cms2 nlohmann-json fftw libraw qt
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build
```

Qt is only needed for the GUI; without it the build produces the CLI alone.

`build/GrainStudio.app` and `build/LaserRasterEngine.app` link Homebrew Qt
and image libraries out of `/opt/homebrew`, so they only run on a machine
with the same `brew install`. To hand the apps to someone else, build
self-contained copies:

```sh
./tools/package_macos.sh          # add --skip-tests to skip the suites
```

That builds, runs the suites, bundles Qt and the image libraries into each
app, strips the Homebrew edges `macdeployqt` leaves behind, signs them, and
writes `pkg/GrainStudio-and-LRE-macos.zip`. It fails rather than shipping a
bundle that still links `/opt/homebrew` — such a bundle runs on the machine
that built it and fails on every other Mac.

The zip holds both apps side by side. Keep them together: Grain Studio
launches Laser Raster Engine from a sibling `LaserRasterEngine.app`, so the
LRE hand-off only works while they sit in the same folder.

Both apps are ad-hoc signed, so the first launch on another Mac needs
right-click → Open.

Windows: the code is portable C++20 with cross-platform dependencies
(libtiff, libpng, FFTW, LCMS2, nlohmann-json via vcpkg); a CI/vcpkg setup is
Phase 3 work.

## Grain Studio (GUI)

```sh
open build/GrainStudio.app            # or pass an image:
./build/GrainStudio.app/Contents/MacOS/GrainStudio photo.tif
```

- **Center**: live preview viewport — drag to pan, scroll wheel or the
  toolbar combo to zoom (Fit / 50% / 100% / 200%). The preview is two-pass:
  while you scrub controls you see an instant draft (grain approximated on
  the decimated raster), and the moment you pause, the visible region is
  re-rendered at *full resolution* with exact export coordinates in the
  background, box-downsampled, and swapped in (a centered "Refining
  preview…" badge shows while it runs). A traffic light in the status bar
  tracks accuracy: **amber** = draft/refining, **green** = pixel-perfect,
  **red** = preview disabled (Space toggles it; the original image is
  shown) or a broken stack. Renders are skipped entirely when neither the
  view nor any setting changed, so dragging a fit-zoomed image around costs
  nothing. At 100%+ zoom the first pass is already export-exact.
- **Left — Base Characteristics**: develop adjustments applied before any
  grain. Tone (gamma, highlight-preserving brightness, contrast, clarity),
  histogram-backed **Levels** (RGB/Red/Green/Blue tabs; draggable input
  black/mid/white and output black/white handles over the image histogram),
  histogram-backed **Curve** (RGB/Luma/Red/Green/Blue tabs; click to add
  points, drag to shape, double-click to remove; smooth monotone
  interpolation matching the engine exactly), Color (temperature, tint,
  saturation, vibrancy), and a Halation group. Every slider has a ↺ reset.
- **Right — Signal Flow**: the routing diagram *is* the stack. Click a box
  to select it (settings open below), drag boxes vertically to reorder,
  click a box's dot to enable/disable, right-click or press Delete to
  remove. Every model parameter, opacity, blend mode, Input routing,
  shadow/highlight grain response, per-channel R/G/B gains, and seed (with
  randomize) live in the settings panel. Edits re-render the preview live
  (debounced, threaded, never blocks the UI).
- **Menus & shortcuts**: File → Open Recent (last 10 files); View → Zoom
  to 100% (⌘1), Zoom to Fit & Center (⌘0), Zoom to 200% (⌘2); Open ⌘O,
  Export ⌘E, Save Preset ⌘S, Space toggles preview.
- **Editing history**: Edit → Undo (⌘Z) / Redo (⇧⌘Z) restores layer
  additions, deletion, duplication, order, parameters, routing, seeds, base
  adjustments, and preset loading. A slider or curve drag is one undo step.
  History holds up to 200 steps for the current image; opening another image
  starts fresh history with the current look. History is in memory only.
- **Saving safely**: presets are written atomically and failed writes report
  an error. Image and optional grain-plate exports render to temporary files
  first, then each destination is replaced atomically. Both existing output
  paths are included in the overwrite prompt, and exporting over the source
  image is rejected. Temporary staging requires additional free disk space;
  the two final file replacements are separate transactions.
- **Base Output histogram**: measures the base point adjustments before
  grain, effect layers, and neighbourhood effects; it is not a final-render
  histogram.
- **Routing & Signal Flow**: every layer has an *Input* switch. "original
  image" = parallel tap — the layer renders from the source and its result
  sums into the chain (stacking two stipples this way sums their inks; a
  legitimate creative choice). "composite below" = checkpoint — everything
  beneath is materialized first and becomes the layer's input, so stipple
  can stipple stipple. The **Signal Flow** diagram draws the routing live —
  green source rail, chain layers inline, tap layers on amber branches with
  sum-joins, checkpoints in blue restarting the rail — and is itself the
  editing surface (select, drag-reorder, toggle, remove).
- **Settings menu**: "Open test chart at launch" (on by default) —
  starting the app without a file loads the standard evaluation chart, so
  there is always something to grade against.
- **Drag & drop**: drop a TIFF/PNG/JPEG or any camera RAW file (DNG,
  CR2/CR3, NEF, ARW, RAF, ORF, RW2, …) anywhere on the window to open it;
  drop a preset .json to load the grain stack. RAW files are developed
  neutrally via LibRaw — as-shot white balance, sRGB primaries and gamma,
  16-bit — then graded with Base Characteristics like any other source
  (expect a several-second decode on large sensors).
- **File menu**: Open Image (⌘O), Load/Save Preset (⌘S) — the same JSON format
  as the CLI — and Export (⌘E) with bit depth / DPI / compression / grain
  plate options. Export re-streams from disk through the out-of-core
  pipeline with a progress bar, so file size is not limited by preview
  memory (preview accepts up to 1GP; source decode buffers are bounded to 32 MiB or one row).

- **Controls**: add layers through **+ Grain**, **+ Adjustment**, or **+ Effect**.
  Double-click a slider to reset its neutral/default value, or use a section's
  reset button to reset that section. Keyboard arrows still nudge values.
  **Gamma offset** is actual gamma minus one: offset 0 means gamma 1, +0.2
  means gamma 1.2, and −0.2 means gamma 0.8. HDR sliders darken to the left
  and brighten to the right; existing highlight-recovery presets retain
  their appearance and display a negative adjustment.
- **Film Grain size**: displayed in full-resolution source pixels. Legacy
  physical-size presets are converted for display without rewriting the
  look; editing the size stores an explicit pixel pitch that stays fixed
  across image resolutions. Status remains in the floating preview pill;
  source and render diagnostics occupy one line at the bottom.

## CLI usage

```sh
# Apply a grain stack to an image (TIFF or PNG in/out)
./build/graingen apply -i photo.tif -o photo_grain.tif \
    -p presets/portra400_stochastic.json --bit-depth 16 --dpi 300

# Also export the grain alone over mid-gray (for Photoshop compositing)
./build/graingen apply -i photo.tif -o out.tif -p presets/trix_pushed.json \
    --grain-plate grain_plate.tif

# Standalone grain plate at arbitrary dimensions
./build/graingen plate -o plate.tif -p presets/blue_noise_web.json \
    --width 4096 --height 4096

# Test chart (tonal ramp + patches) for evaluating grain response
./build/graingen demo -o chart.png --width 1600 --height 1200
```

Master intensity: `--opacity-scale 0.5` halves every layer's opacity.
Reproducibility: every layer has an integer `seed`; identical seeds produce
bit-identical output, on any machine, at any tile size.

## LRE — tiled poster printing (lre CLI + Laser Raster Engine GUI)

A separate application pair on the same engine for printing larger-than-A4
artwork on mono laser printers as a tiled grid of sheets (design doc:
`docs/lre-plan.md`).

**Design goal — no printer driver, pixel-perfect from the preview.**
LRE does its own screening: it produces the final 1-bit raster at the
printer's device resolution and never lets a printer driver resample or
re-halftone the image. The aim is the most direct access to the target
Brother HL-L2xxx laser possible — feed it pre-screened, device-resolution
pixels so the printer's own processing is a mathematical no-op, and what
lands on paper is exactly the dot pattern the on-screen preflight shows.
The preview is the print. (Direct driverless submission is stage 3; until
then the pre-screened pages print pixel-exact through any standard PDF
workflow, since the dots are already final.) It is strictly a **print utility**: it takes a
finished image — author any grain/stipple treatment in Grain Studio first
and export it — and handles layout, screening, and paging. It is a purely
**gray environment all the way down**: sources of any color space are
ICC-converted once, up front, into a Gray Gamma working space (2.2 by
default; rendering intent and black point compensation selectable), tone
adjustments (Photoshop-style levels + PCHIP curve, the same editors as
Grain Studio) are applied in 16-bit float and quantized to 8-bit exactly
once, and the 8-bit plane is screened to 1-bit dots. The poster plane at
device resolution is the master coordinate system: the source is
Lanczos-resampled to print scale, screening (seedable blue / white noise,
clustered-dot, error-diffusion, and threshold for already-dithered art)
produces the exact 1-bit dot pattern the printer will lay down, and
sheets are crops of that one plane — dither continuous across sheet seams, overlap zones
bit-identical on both sheets. Continuous-tone exports tag their pages
CalGray with the working gamma. Overlap, page order, margins, trim/
registration marks and sheet labels are all explicit parameters. The
printer's hardware margin is absolute and sets the maximum printable
area; per-edge user margins inset the image inside it without changing
the tiling. Output is a multi-page PDF (exact pixel placement, driver
halftoning is a no-op on pre-screened pages).

```sh
# 2x3 A4 poster, blue-noise screen, preflight contact sheet
./build/lre artwork.tif --grid 2x3 --overlap 10 \
    -o poster.pdf --preflight preflight.png

# Layout report only / physical validation targets
./build/lre photo.tif --grid 2x3 --dry-run
./build/lre --target pixelgrid -o target.pdf   # 1:1 pixel delivery test
./build/lre --target wedge --screen clustered -o wedge.pdf

# Headless GUI smoke test (renders preflight, exports, quits)
./build/LaserRasterEngine.app/Contents/MacOS/TileStudio photo.tif --export-pdf out.pdf
```

Physical dimensions display in mm, cm, decimal inches, decimal feet, or
fractional inches (carpenter's fractions, snapped to 16ths); the engine
is millimetres throughout and units are a display/entry layer.

**Laser Raster Engine** (`build/LaserRasterEngine.app`) shares the studio design system
(`src/gui/style_kit.*`): layout/screen controls left, poster viewport with
sheet overlay (amber boundaries, shaded overlaps, page order labels)
center, instant continuous-tone draft while editing, and ⌘R renders the
pixel-exact screened preflight in the background (green pill when the
viewport shows the true dots). Multiple images open as document tabs —
each job keeps its own layout/color/tone/screen settings (new images
inherit the current ones), Batch → Apply Current Settings pushes one
setup to every open image, File → Save/Load Layout Preset stores the
full print setup as JSON (drag a preset .json onto the window to load
it), and Export All PDFs batch-renders every job into a folder as
`<name>_poster.pdf`. Direct print submission (IPP/`lp`) is stage 3 —
export prints through any standard PDF workflow meanwhile.

## Architecture

### Seam-free out-of-core rendering

Every grain model is a **pure function of global pixel coordinates and the
layer seed** (coordinate-hash RNG in `src/core/rng.h`):

- *Film grain*: smooth lattice value-noise sampled at the dye-cloud pitch.
- *Stochastic*: discs are generated per fixed spatial cell from cell-index
  hashes; any tile sees exactly the discs that overlap it.
- *Spectral*: fixed 256-px synthesis blocks at 50% overlap with sqrt-Hann
  windows (Σw² = 1), each block's phases hashed from its block index.

Consequence: the image can be processed in bands/tiles of any size with **no
overlap blending and no seams** — the test suite asserts bit-identical output
across tile sizes 64/128/512. Peak memory is one band
(`imageWidth × tileSize × channels × 4` bytes), independent of image height;
a 48MP image processes in ~110MB RSS.

### Color management

Pixels are decoded to 32-bit float. Sources with an embedded ICC profile are
linearized through Little CMS into a linear-sRGB working space and re-encoded
to the source profile on export (profile bytes are passed through to the
output file). Grain compositing itself happens in the *encoded* (display-
gamma) domain — that is the standard, perceptually uniform domain for grain
response and for Photoshop-style blend modes; tone modulation reads encoded
luma. Profile-free sources are treated as sRGB.

### Blend modes

`add` (default; physically additive grain), `overlay`, `softLight` (Pegtop),
`hardLight`, `screen`, `multiply`. Each mode's grain layer is centered on the
mode's neutral color, so zero grain is always a no-op.

## Preset schema

```json
{
  "name": "Kodak Portra 400 + Stochastic",
  "grainLayers": [
    {
      "type": "filmGrain",
      "parameters": {"stockProfile": "kodakPortra400", "iso": 400,
                     "colorSaturation": 75, "seed": 12345},
      "opacity": 0.8,
      "blendMode": "overlay"
    }
  ]
}
```

Layer types and key parameters (sliders specified as 0–100% in the spec
accept 0–1 or 0–100):

- **filmGrain** — `stockProfile` (kodakPortra400, kodakPortra800,
  kodakGold200, fujiSuperia400, ilfordHp5, kodakTriX, custom), `iso`
  (50–6400, push/pull), `grainSize` (µm, 35mm-frame equivalent),
  `grainSizePx` (direct pixel override), `colorSaturation`, `toneCurve`
  (array of [x,y] points; default peaks at mid-gray), `amplitude`, `seed`.
- **stochastic** — `density` (packing fraction), `discSizeMin`/`discSizeMax`
  (px), `colorNoise` + `colorNoiseAmount`, `amplitude`, `seed`.
- **spectral** — `spectrumType` (white/blue/pink/brown/custom),
  `customExponent`, `freqLow`/`freqHigh` (cycles/px), `anisotropy` + `angle`,
  `amplitudeModulation` (tone-modulated) + `toneCurve`, `amplitude`, `seed`.
- **crystal** — silver-halide emulsion simulation after Aurélien Pierre's
  *Stochastic photographic grain synthesis from crystallographic structure
  simulation* (2023). Polygonal crystals (3–10 vertices, normally
  distributed around hexagonal habits; log-normal sizes) in `layers`
  independent emulsion layers; per-pixel development probability follows
  exposure, and the image is *reconstructed* from developed crystal density
  rather than having noise added — then print-blended so shadows carry the
  texture and highlights stay clean. Parameters: `grainSize` (px median
  circumradius), `variability` (log-normal sigma), `layers`, `filling`
  (per-layer coverage), `sensitivity` (EV shift of the development map),
  `amplitude`, `seed`. Engine adaptations for seam-free streaming: crystal
  geometry hashed per spatial cell, and the original's global mean
  compensation replaced by exact tone-local normalization (unbiased at
  every tone, no global pass needed).

- **halation** — highlight glow from light reflecting off the film base
  (the CineStill look). `threshold` (encoded luma where glow starts),
  `radius` (µm on a 36mm frame; `radiusPx` override), `strength`, `knee`,
  `tint` ([r,g,b], default red-orange — the red-sensitive layer sits nearest
  the base). Deterministic (no seed); default blend mode is `screen`.
  Halation is the engine's first *neighborhood* model: it requests a padded
  luma margin and the pipeline streams edge-clamped input-image luma with
  look-ahead rows, so halos bleed across tile boundaries with output still
  bit-identical at any tile size.

- **pointillist** — rebuilds the image from discrete art marks with
  tone-adaptive density (darker = denser, like pen stipple; `invertTone`
  flips it). `markType` (dot/square/polygon/line), `sizeMin`/`sizeMax`,
  `vertices`, `angle` + `angleRange`, `warp` (shape distortion / stroke
  wobble), line `lengthMin`/`lengthMax`/`segments`/`radial`,
  `spacingMin`/`spacingMax` (density bounds, px), `warpMin`/`warpMax`
  (each mark draws its own distortion from the range; legacy `warp` sets
  both), `phases` (stacked
  passes), `colorMode` (image/fixed/jitter) with `markColor`/`jitter`,
  `background`, `overpaint` (marks over the photo instead of paper),
  `seed`. At opacity 1 the layer replaces the photo with the artwork;
  lower opacity blends back. Marks sample image color through the padded
  RGB context, so rendering stays tile-invariant. `colorMode: "buckets"`
  snaps mark hues to discrete buckets (`buckets`, default 6 = R/Y/G/C/B/M;
  `bucketSaturation` pushes them vivid) — pair with a blackWhite layer for
  per-hue tonal control.
- **inkStipple** — thresholded-noise stippling after the Texturelabs
  smart-filter chain; unlike pointillist's placed marks, dots *emerge* from
  the signal flow and clump organically in shadows. `blurRadius` (px),
  `lift` (output-black lift: keeps shadows dotted, not solid), `noiseAmount`
  (uniform noise before the Hard-Mix threshold), `minRadius` (Minimum-filter
  dot growth), `rippleAmount`/`rippleScale` (hand-inked distortion),
  `sharpen`, `inkMode` (fixed/image/buckets with `buckets`/
  `bucketSaturation`), `ink`/`paper` colors, `overpaint`, `seed`.
- **blackWhite** — an *adjustment layer* (transforms the composite beneath
  it, Photoshop B&W-style): `reds`/`yellows`/`greens`/`cyans`/`blues`/
  `magentas` in −2..3 (PS −200%..300%). Push a hue to 3 to wash it into a
  drawn-in highlight, to −2 to crush it black. Neutral grays are untouched;
  `opacity` fades the conversion. Combined with bucket stipple this
  reproduces the classic "smart-filter stipple + B&W" Photoshop workflow
  as a ~1KB editable preset (see presets/stipple_bucket_bw.json).

Per layer: `opacity`, `blendMode`, `enabled`, plus grain response controls:
`shadows`/`highlights` (grain weight ramps between them with luminance,
both default 1) and `channelGains` (`[r, g, b]` multipliers on the grain,
e.g. `[0.8, 0.9, 1.4]` for blue-layer-heavy stock behavior).

### Base characteristics

An optional top-level `"base"` object holds develop-style adjustments
applied to the image *before* any grain layer renders (exact no-op when
absent). Point ops in order: `whiteBalance` (`temp`/`tint`, linear-light,
luma-normalized), `gamma`, `levels` (`inBlack`/`inWhite`/`gamma`/`outBlack`/
`outWhite`, plus optional per-channel `red`/`green`/`blue` sub-objects),
`brightness` (highlight-preserving: white never clips), `contrast`, `curve`
(RGB points array; also `curveLuma`, `curveRed`, `curveGreen`, `curveBlue` —
all smooth monotone PCHIP), `saturation`, `vibrancy` (protects
already-saturated colors). Neighborhood effects: `clarity`
(`{amount, radius}` local contrast) and `halation` (same parameters as the
layer form, plus `enabled`) run as hidden layers ahead of the grain stack.

```json
"base": {
  "gamma": 1.1, "contrast": 0.2, "whiteBalance": {"temp": 0.3},
  "clarity": {"amount": 0.4},
  "halation": {"threshold": 0.62, "radius": 700, "strength": 0.8}
}
```

## Source layout

```
src/core    rng, color (LCMS2), curves, blend modes, grain stack, pipeline
src/io      streaming TIFF (libtiff) and PNG (libpng) readers/writers
src/grain   film_grain, stochastic, spectral, crystal, halation models
src/cli     graingen command-line tool
presets/    built-in example grain stacks
tests/      determinism, tile-invariance, color, blend, channel tests
```

## Known Phase 1 limitations

- Tiled-TIFF *input* is rejected (strip/scanline TIFFs only); output is
  strip-based. JPEG is input-only (lossy source warning applies); EXR and
  JPEG/WebP *output* are not yet implemented.
- RAW development is intentionally neutral (no highlight recovery, lens
  corrections, or noise reduction) — it is a grain tool, not a raw
  developer; develop elsewhere first if you need those, then bring the
  TIFF.
- CPU only; Metal/CUDA backends are Phase 3.
- Gray sources with exotic ICC profiles fall back to the sRGB curve.
- Halftone, Voronoi, Gabor, sensor-noise, reticulation and custom-LUT models
  are Phase 2.
