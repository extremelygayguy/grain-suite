# LRE — design document

A tiled-poster RIP for mono laser printers, built as a **separate application**
on the existing `graincore` engine. Turns one large image into an N×M grid of
sheets with explicit control over everything Photoshop's print-tiling hides:
sheet count, overlap, page ordering, margins — plus the two things no
consumer tool offers at all: **our own screening (dither) with a pixel-exact
preflight**, and **per-job media/print settings without a driver dialog**.

**Guiding principle — no printer driver in the pipeline; the preview is
the print.** LRE screens the image itself and emits the final 1-bit
raster at the printer's device resolution; it never hands a printer
driver a continuous-tone image to resample or re-halftone. The goal is
the most direct access to the target Brother HL-L2xxx laser attainable:
give the engine pre-screened, device-resolution pixels so any processing
on the printer's side is a mathematical no-op, and the dots on paper are
exactly the dots the on-screen preflight shows — pixel-perfect by
construction. Everything below (device-resolution poster plane,
1-bit screening, the §1 pixel-grid validation, stage-3 driverless
submission) serves that one goal.

Status: stages 1+2 and the GUI are **built** (2026-07-20): `src/tile/`,
`src/screen/`, `src/io/resample_reader.*`, `src/io/pdf_io.*`, `lre`
CLI, Laser Raster Engine GUI (`src/tilegui/`, shared design system in
`src/gui/style_kit.*`), tests in `tests/tile_tests.cpp`.

**Stage 3 partially built (2026-07-21) — direct print submission.** §1
validated on real hardware: printed to the HL-L2350DW over driverless
IPP-over-USB; the pixel-grid target confirmed 1:1 pixel delivery (dot
ladder discriminates 1/2/4/9px cleanly; isolated 1px drops out, 2×2
reliable → **min dot ≈ 2px**), so `print-scaling=none` + pre-screened
pages = pixel-perfect. Printer reports **600dpi** max (driverless) and
**4.32mm** hardware margin (now the default). Submission path built:
`src/io/print_cups.*` (list queues, read live `lpoptions -l` caps,
`lp`-submit with forced `print-scaling=none`); `lre --print/--printers/
--print-caps/--quality/--media-type/--source/--copies`; Laser Raster Engine
**Print…** dialog (⌘P) populated live from the queue's own option set.
**Correction (2026-07-25): the printer does NOT accept native 1-bit.** An
earlier note here proposed a PWG-raster `black_1` path on the strength of
`cupsd` advertising `black_1` on the queue. That is a CUPS-level fiction,
not a device capability: the AirPrint PPD declares
`*ColorModel Gray: <</cupsColorSpace 18/cupsBitsPerColor 8/…>>` (sGray,
**8 bits**) with `*APURFVersion: 1.4`, and dumping the raster the real
filter chain produces confirms sGray/8bpp at every quality. The genuinely
more direct path is **self-produced Apple Raster**: the PPD carries
`*cupsFilter2: "image/urf image/urf 10 -"`, so URF we generate ourselves
passes to the backend untouched. Pure 0/255 bytes in an 8-bit channel are
still a mathematical no-op for any downstream threshold, so 1:1 delivery
holds — it just costs 8× the bytes.

**1200 dpi IS reachable (2026-07-25).** Resolution is not a settable
option — `lpoptions -l` offers none and the queue reports
`printer-resolution-supported = 600dpi` — but the PPD maps quality to
resolution directly:

```
*cupsPrintQuality Draft:  HWResolution [300 300]
*cupsPrintQuality Normal: HWResolution [600 600]
*cupsPrintQuality High:   HWResolution [1200 1200]
```

Verified by running the real chain offline and reading the raster header:
`-o cupsPrintQuality=High` yields `HWResolution = 1200x1200`, 9513 x 13623 px.
**Consequence: `--dpi` and the quality flag must agree.** A 1200 dpi plane
submitted at Normal is downsampled to 600 and comes back with 242 distinct
grey levels — the screen is destroyed. The submission path therefore derives
quality from dpi unless the user overrides it.

**Page sizes must snap to whole device pixels (2026-07-25).** A4 in mm is
not an integer number of device pixels (210 mm at 1200 dpi = 9921.26 px), so
anything positioned from the page edge inherits a fractional offset and the
renderer resamples every edge. Measured on the pixelgrid target at 1200 dpi:
A4 as-declared gives 4 distinct raster values and **13.94% blended pixels**
(0/255 plus a symmetric pair either side of mid-grey — the signature of a
constant sub-pixel phase); the same page snapped to 9920 x 14030 px gives
**2 values and 0.0000% blending**, i.e. exactly the dots we screened. The
snap costs 27 microns of page size and leaves the printable area unchanged.
This was invisible in the §1 loupe validation because a 12%-grey edge pixel
never develops toner.

Still to do: measured tone calibration is now built (visual-match
linearization, `src/screen/linearize.*`); what remains is a self-produced
URF writer and settling whether HQ1200 is true 1200x1200 addressability or
600 dpi plus enhancement — only a print-and-measure test answers that.

**Scope decision (2026-07-20)**: grain-stack integration was removed from
the RIP. LRE is a print utility: it consumes a *finished* image
(artistic processing — grain, stipple — happens in Grain Studio, which
exports the file the RIP tiles and screens). References to running the
grain stack inside the RIP elsewhere in this document are superseded; the
"stack is the screen" idea survives as the Threshold screen applied to
already-dithered artwork.

---

## 1. Target hardware — findings (verified 2026-07-19)

| | HL-L2350DW | HL-L2400DWE |
|---|---|---|
| Page languages | none (host-based/GDI) | none (host-based/GDI) |
| PCL / BR-Script | ✗ (starts at HL-L2370DW) | ✗ (starts at HL-L2460DN) |
| macOS path | AirPrint / driverless IPP | AirPrint **required** on macOS |
| Resolution | 600×600, HQ1200, 1200×1200 | up to 1200×1200 |
| Memory | 64 MB | 64 MB |

Consequences:

- **Raw page-language jobs (port 9100 PCL/PostScript) are impossible.** Not a
  loss — the driverless IPP path replaces them.
- **Both CUPS queues are IPP Everywhere queues** (confirmed locally via
  `lpoptions -l`: option vocabulary is IPP-standard). Everything below is
  settable per job from the command line / IPP attributes, no dialog:
  - `MediaType`: `stationery`, `stationery-lightweight`,
    `stationery-heavyweight`, `stationery-bond`, `labels`,
    `com.brother-thicker` (fuser-temperature bump), envelopes…
  - `cupsPrintQuality`: `Draft` / `Normal` / `High`
  - `media`: A4, Letter, …, `Custom.WIDTHxHEIGHT`
  - `ColorModel=Gray`, duplex, input tray (`manual` feed matters for heavy
    art stock)
- **Dither-bypass strategy**: driverless printing delivers device-resolution
  raster to the printer. We submit pages whose pixels are already pure
  black/white at device resolution; any downstream halftone/threshold is a
  mathematical no-op, so the printer prints *our* screen dot-for-dot.

### The validation experiment (first task once a printer is on)

1. Query capabilities: `ipptool -tv ipp://<host>/ipp/print
   get-printer-attributes.test` → read `urf-supported` (raster resolutions,
   e.g. `RS600`) and `pwg-raster-document-resolution-supported`.
2. Print a **pixel-grid target**: single-pixel checkerboard patches, 1px
   line pairs, and isolated-dot fields at the layout DPI, submitted as an
   exact-size PDF via `lp`. Inspect with a loupe.
   - Pixels survive 1:1 → the whole pipeline is validated.
   - Softened/resampled → fall back to generating PWG raster ourselves and
     submitting it as the document format (the printer accepts it natively;
     this skips CUPS's PDF rasterizer).
3. Print a **ruler target** to measure the true hardware margin (nominal
   4.23 mm) per printer; store in the printer profile.

---

## 2. What the engine already gives us

- `graincore` is a static library; CLI, GUI, and tools are separate
  executables (`CMakeLists.txt:40-112`). LRE is a fourth target — a
  separate app, as desired, with zero changes to Grain Studio.
- **Coordinate purity** (`src/core/pipeline.h:1-7`): every grain model is a
  pure function of *global* coordinates, so band/tile boundaries leave no
  seams. For posters this is the killer property: a sheet is just a crop of
  the global poster plane, so grain and screens are continuous across sheet
  seams, and overlap zones printed on two different sheets carry
  *bit-identical* content that registers on assembly.
- Out-of-core band streaming: peak memory O(width × tileSize) regardless of
  poster height.
- `applyGrain(reader, writer, stack, cm, opt)` streams any `ImageReader` →
  `ImageWriter`; readers/writers are small virtual interfaces
  (`src/io/image_io.h`) — easy to adapt.

## 3. Coordinate model — the one big decision

**The poster plane is the master coordinate system**: the final assembled
artwork at device resolution (e.g. 2×3 A4 portrait, 10 mm overlap, 600 dpi
→ ≈ 9,700 × 20,700 px). All rendering, grain, and screening happen in
poster-plane coordinates. Sheets are axis-aligned crops.

That implies **resampling the source happens *before* the grain stack**, not
after: grain frequency and stipple dot size are then defined at print scale
(a 3 px dot is a 3/600-inch dot, period), and enlarging the source can never
soften the grain. Mechanism: a `ResampleReader : ImageReader` adapter that
wraps the source reader and produces poster-resolution rows on the fly
(streamed, keeping only the source-row window a Lanczos-3 kernel needs).
Each output pixel is a pure function of global poster coordinates, so this
composes with the pipeline invariant. `applyGrain` then runs unmodified at
poster resolution.

Scale check, 2×3 A4 at 600 dpi: poster plane ≈ 200 MP grayscale streamed in
bands (fine), and the **screened result is 1-bit packed ≈ 25 MB** — it fits
trivially in RAM (even 1200 dpi ≈ 100 MB). So the pipeline materializes the
screened poster bitplane once, and everything downstream (sheet extraction,
preflight, marks) is cheap slicing of that plane.

## 4. Architecture

New code, all inside this repo:

```
src/tile/            layout solver + sheet model        (library, tested)
src/screen/          1-bit screening engines            (library, tested)
src/io/pdf_io.cpp    minimal PDF writer (1-bit + gray)  (library, tested)
src/lre/main.cpp CLI                                 (app target: lre)
```

### 4.1 Layout solver (`src/tile/layout.h`)

Input — `PosterSpec`:
- sheet: paper size (A4/Letter/custom), orientation, per-printer hardware
  margin, optional extra user margin;
- geometry, exactly one of: `grid R×C` (poster size is derived), `size W×H mm`
  (grid is derived), or `scale` (source px → print px ratio, grid derived);
- `overlap` in mm per interior edge; style `symmetric` (both sheets print
  the shared zone; cut line marked) or `flap` (right/bottom sheet carries a
  glue flap);
- `outerMargin` mm — border of the *assembled* poster;
- marks: trim ticks, registration crosses (inside overlap zones only),
  sheet labels (`R2C1`, placed in flap/overlap so they're covered on
  assembly), optional assembly-map page;
- ordering: `row-major` | `column-major` | `serpentine` (controls output
  page order and label numbering).

Output — `PosterLayout`: poster pixel dimensions at DPI, and per sheet:
grid position, poster-plane pixel rect (content), printable-area rect,
overlap sub-rects, mark geometry, output page index.

Rules:
- All arithmetic in mm (double), snapped once to whole device pixels;
  interior sheet boundaries land on exact shared pixel columns/rows, so the
  two prints of an overlap zone are bit-identical crops.
- Layout works in **printable area** (paper minus hardware margin) from the
  start — no silent clipping.
- Pure functions, no I/O → property-tested (§7).

### 4.2 Screening (`src/screen/`)

All screeners consume the streamed grayscale poster plane and emit the
packed 1-bit poster plane. A pre-screen **transfer LUT** (per
printer/paper calibration profile, identity by default) linearizes tone.

| Screen | Coordinate-pure? | Character | Laser-safe? |
|---|---|---|---|
| Blue-noise mask (precomputed void-and-cluster, tileable) | yes | smooth FM, inkjet-like | mid: isolated px in highlights |
| Clustered-dot ordered (classic halftone, angle/lpi params) | yes | traditional halftone rosette-free mono | **best** — dots grow from clusters |
| Error diffusion (serpentine Floyd–Steinberg, Ostromoukhov) | no — sequential | crisp detail | worst for isolated dots |
| None (thresholdless pass-through) | — | for stacks whose *grain layer already is* the screen (ink stipple, pointillist, stochastic at high contrast) | depends on params |

Notes:
- Error diffusion is sequential, so it runs over the **whole poster plane**
  (streamed top-to-bottom) before sheets are cut — seam correctness is
  preserved by construction rather than by purity. Mask/ordered screens are
  pure and could render per-sheet, but since the full bitplane is only
  ~25 MB we always materialize it; one code path.
- **Min-dot constraint**: toner won't reliably develop isolated single
  pixels. Screeners get a `minDot` parameter (suppress clusters below n px
  / prefer clustered growth in the top tones); the calibration ladder
  (§6) tells us each printer's real floor.
- The existing ink-stipple/pointillist/stochastic models are themselves
  near-binary screens — the "None" mode plus a hard threshold makes the
  *artwork's own* stipple the print screen, which is the artistic point of
  this whole project.

### 4.3 Page generation (`src/io/pdf_io.*`)

Minimal dependency-free PDF writer (~300 lines): one image per page, page
size = paper size, image placed at the printable-area origin, 1-bit images
CCITT G4 or Flate-compressed, grayscale (stage-1 fallback) as 8-bit Flate.
DPI is implied by image-size-to-page-size mapping — exact by construction.
Output: one multi-page PDF in output page order, or `--per-sheet` files.
Marks and labels are drawn into the page raster (not PDF vector ops) so
preflight preview and print are the same pixels.

### 4.4 Print submission (`src/lre/`)

Stage 3. Thin wrapper over CUPS command-line tools (no linking against
libcups needed initially):

```
lp -d Brother_HL_L2400DWE -o media=A4 -o ColorModel=Gray \
   -o cupsPrintQuality=High -o MediaType=stationery-heavyweight sheet_03.pdf
```

- `--print <queue>` submits sheets in layout order; `--pause-between` waits
  for Enter between sheets (manual-feed heavy stock).
- Capability probe (`ipptool` get-printer-attributes) cached as a JSON
  **printer profile**: raster resolutions, measured hardware margin,
  min-dot floor, transfer LUT. Profiles live in `presets/printers/`.

### 4.5 Preflight (CLI-first)

- `--dry-run`: prints the resolved layout as text (sheet count, physical
  size, overlap, per-sheet rects) and exits.
- `--preflight out/`: writes a downsampled contact-sheet PNG of the whole
  screened poster with sheet boundaries/overlaps drawn, plus per-sheet
  1:1 crops of any region via `--inspect R2C1@x,y,w,h`.
- A Qt preflight window (poster view with sheet overlay, click-to-zoom to
  actual print pixels, reusing Grain Studio's preview machinery) is Stage 4
  and optional — the CLI artifacts may be enough.

## 5. CLI sketch

```
lre photo.tif --preset stacks/inkposter.json \
    --sheet A4 --grid 2x3 --overlap 10mm --overlap-style symmetric \
    --margins 5,5,5,5 --order serpentine --marks trim,reg,labels \
    --dpi 600 --screen clustered --lpi 106 --angle 45 \
    --out poster.pdf

lre photo.tif --size 600x880mm ...        # size-driven: grid derived
lre --dry-run ...                          # layout report only
lre ... --print Brother_HL_L2400DWE --media stationery-heavyweight \
    --quality high --pause-between
lre --target pixelgrid --dpi 600 --out target.pdf   # validation targets
lre --target wedge --screen clustered --out wedge.pdf # calibration
```

`--preset` reuses the existing grain-stack JSON schema unchanged.

## 6. Calibration

Per printer × paper profile, built once from two prints:

1. **Dot ladder**: fields of isolated 1/2/4/9-px clusters at each
   resolution → the smallest cluster that develops reliably = `minDot`.
2. **Tone wedge**: 21 steps screened with the chosen screen → user compares
   against the preview (or scans it); differences become the transfer LUT
   (JSON, monotone spline). Applied pre-screen (§4.2).

This closes the loop that makes preflight *true*: preview = screened
bitplane = what the drum prints (validated in §1), tone-corrected for the
physical device.

## 7. Testing

- **Layout property tests** (extend `tests/grain_tests.cpp` or new
  `tests/tile_tests.cpp`): tiles exactly cover the poster; overlap zones of
  adjacent sheets map to identical poster-plane pixel rects; grid↔size
  round-trips; snapping never loses/duplicates a pixel row/column;
  printable-area containment; ordering permutations.
- **Seam test**: render a poster two ways — whole plane vs. per-sheet crops
  — assert bit-identical overlap content (this is the coordinate-purity
  guarantee, now enforced for the resampler and screeners too).
- **Screen tests**: tone preservation (mean of screened region ≈ input gray
  within tolerance per screen), minDot constraint honored, ED determinism.
- **PDF**: golden-file byte tests + open-in-Preview smoke test.
- Physical validation targets are generated by the tool itself (§5).

## 8. Milestones

1. **Layout + pages** — `src/tile/` solver with tests, `ResampleReader`,
   PDF writer, `lre` CLI emitting continuous-tone grayscale pages
   (printer's own dither, temporarily) with overlap/marks/labels/ordering.
   *Already beats Photoshop tiling on day one; printable via `lp`.*
2. **Screening** — `src/screen/` engines, 1-bit pages, preflight contact
   sheet + inspect, pixel-grid & wedge targets. *The preflight promise.*
3. **Print path + calibration** — capability probe, printer profiles,
   `--print` submission with media flags, measured margins, minDot + LUT.
   *The "RIP" promise: full control, no dialogs, validated 1:1 pixels.*
4. **(Optional) Qt preflight GUI** — poster/sheet visual inspector.

Each milestone ends in something physically printable.

## 9. Risks & fallbacks

| Risk | Mitigation |
|---|---|
| CUPS PDF rasterizer resamples (breaks 1:1 pixels) | §1 experiment detects it; fallback = submit PWG raster directly |
| AirPrint caps raster at 600 dpi despite 1200 dpi engine | Lay out at what `urf-supported` advertises; 600 dpi 1-bit with our screens is the working assumption anyway |
| Isolated-dot dropout (toner physics) | minDot + clustered-dot default + dot-ladder calibration |
| Paper shrink/skew across sheets (fuser heat) | generous default overlap (10 mm), registration crosses inside overlap |
| Hardware margin varies from nominal 4.23 mm | ruler target, per-printer measured value in profile |
| 64 MB printer RAM vs. big 1200 dpi jobs | pages stream as compressed raster; if jobs stall, drop to 600 dpi (High-quality screening at 600 is the design center) |
