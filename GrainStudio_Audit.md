# Grain Studio 0.1.0 — source audit and implementation pack

Audit date: 18 September 2026. Target: the source snapshot in **Grain App Claude.zip**. The application and its tests were **not built, launched or executed**. Calculations, source inspection, archive inspection, hashing and report-consistency checks are not application runtime tests.

**Verdict:** keep the coordinate-hashed generators. Rewrite the execution/storage boundaries that make their results depend on context, pass construction and document state. Fix the local control, parser and I/O defects separately. The current application cannot support the requested exact, partition-independent, profiled 16-bit workflow at arbitrary supported image sizes simply by adding a radius control or changing one rounding operation.

“CONFIRMED” below means provable from the supplied source or archive metadata. It does not mean reproduced at the UI. “SUSPECTED” is reserved for unresolved behavior; none is assigned to an implementation task. “DESIGN” means an intentional behavior, missing feature or policy choice, and appears in Section 4. Contract-implementation tasks for the explicitly requested slider behavior are identified as such, not disguised as observed native-widget bugs.

## Section 1 — Architecture

### 1.1 Scope, provenance and the source/binary boundary

This repository contains **two applications**. This audit covers Grain Studio: its GUI, its nineteen registered layer types, base processing, reachable image readers/writers, core rendering, colour management, preview/GPU integration, presets, undo, export and `graingen` CLI. Laser Raster Engine has its own GUI and screening pipeline. Its full application is not silently included; shared helpers used by Grain Studio, grayscale export and the outbound LRE handoff are included. A fix to shared `style_kit`, `parallelFor`, reader APIs or grayscale code must preserve sibling-app compatibility. Registration and target boundaries are in `src/core/stack.cpp:378–442` and `CMakeLists.txt`; exact source hashes are supplied separately.

Archive evidence (full computed hashes also appear in `source_manifest.json`):

| Artifact | SHA-256 | Interpretation |
|---|---|---|
| Original uploaded executable | `df9db22ea9bce5a65b2b05d4a63eacf2be87cf92aee3eeaa7f07195deb536c92` | Same bytes as the project build executable. |
| Project `build/GrainStudio.app/Contents/MacOS/GrainStudio` | `df9db22ea9bce5a65b2b05d4a63eacf2be87cf92aee3eeaa7f07195deb536c92` | Binary identity is established, not dirty-source build provenance. |
| Project `dist/GrainStudio.app/Contents/MacOS/GrainStudio` | `0d2363c6e86cb740c1de447e04adcd87aed4e24fb65d9a9053823176b7e9085f` | Different binary; quarantined as a behavioral reference. |

Both bundle metadata files identify version 0.1.0, which is insufficient to establish source provenance.

The included Git HEAD is `09da9854348fa23da80f79535565be28cb48bd98`, dated 8 September 2026, with subject “Add edit history, safe exports, and UI test coverage.” The worktree is modified: CMake, flow diagram, MainWindow, panel layout, a sibling-app window and both UI test sources have edits; `tools/flow_preview.cpp` is untracked. Those working files, not a reconstruction of HEAD, are the audited source. The manifest records them.

**CONFIRMED — provenance limitation; REPAIR of release bookkeeping, not evidence of a functional source/binary mismatch.** The source-to-shipped-build relationship is **undetermined**. What would settle it: an owner-confirmed build commit plus dirty diff, or a build manifest associating source hashes with the executable. Until then, claims here apply to source, not to observed behavior of either binary. If the owner reports behavior that contradicts a cited path, stop treating that affected path as the shipped implementation; do not invent a patch against presumed binary internals.

### 1.2 Determinism: not a wholesale RNG rewrite

`hashCoords(seed,x,y,stream)` hashes global coordinates (`src/core/rng.h:13–26`); `u01` uses a fixed 24-bit selection (`:30–31`). Local `Pcg32` objects do not by themselves mean sequential-RNG-per-output-tile. In Pointillist, for example, each generator is seeded from the **global home cell** and phase, and the source deliberately consumes per-mark randomness before acceptance branches (`src/grain/pointillist.cpp:209–229`). That architecture is reusable.

The render interface already carries global origin and full-image dimensions (`src/grain/grain_model.h:12–37`). Spectral noise uses fixed global blocks rather than a fresh full-image FFT chosen by export tile size (`src/grain/spectral.cpp:18–34, 139–177`). Most field/mark algorithms therefore do not need to be replaced by a new hash family. A rewrite of every model would discard useful compatibility without fixing the actual pipeline defects.

However, **the application-level exactness contract is not currently satisfied**. Independent source-proven reasons are:

- **Context routing:** `original` is documented as post-base source, but pass splitting replaces its reader after a composite checkpoint. Zero-margin models receive running-composite luma regardless of the selected input. An A(original) → B(composite) → C(original) chain does not have a reliable immutable original source for C (`src/core/stack.h:47–51`; `src/core/pipeline.cpp:90–113, 235–249`). REWRITE: explicit source/composite stage dependencies, then bounded execution. Tasks 10, 12.
- **Incomplete context:** the pipeline clips requested support to 512 pixels; Voronoi can request more even at default settings (`src/core/pipeline.cpp:219–224`; `src/grain/voronoi_stipple.cpp:47–75`). REPAIR of the generic support contract, plus the iterative rewrite below. Tasks 13, 18.
- **Surplus context changes kernels:** Halation, hidden Clarity and High Pass can choose their actual convolution extent from the shared supplied margin. Another layer’s larger support can change their taps (`src/grain/halation.cpp:23–36`; `src/grain/clarity.cpp:19–32`; `src/grain/high_pass.cpp:9–39`). Local REPAIR: each kernel must use its own support, not all available padding. Task 14.
- **Physical sampling:** the declared filter reach uses 3σ although the implemented finite RNG can sample farther; rounding after subtracting the tile origin also breaks translation invariance at half ties (`src/grain/physical_grain.cpp:44–46, 75–87, 134–141`; `src/core/rng.h:55–59`). Local REPAIR, no RNG replacement. Task 15.
- **Different processing paths:** crop preview and export do not share the same ICC boundary handling (`src/core/pipeline.cpp:195–215, 341–347, 419–442`; `src/gui/main_window.cpp:2951–2955, 3051–3056`). REWRITE of shared execution semantics. Tasks 9, 21.

All five are **CONFIRMED source defects or contract failures**. A visible seam in a particular owner image remains **undetermined** without that image and observation; source proves insufficient context and divergent paths, not a specific screenshot.

#### The exact guarantee that can be specified

Use this contract for implementation: **the same immutable decoded source, source profile, dimensions, canonical parameters, seed, supported CPU backend and numerical environment produce identical final sample bytes regardless of output tile partition or tile visitation order**. Compare decoded output samples in tests; TIFF/PNG container byte identity is a stricter separate policy involving metadata, compression libraries and encoder configuration.

Do not claim identity between GPU draft and CPU exact paths, between unrelated compiler/libm/FFTW/LCMS builds, or between two differently sized outputs without defining scale semantics. Several physical parameters explicitly multiply by image width/36,000 (`src/grain/physical_grain.cpp:27–31`; `src/grain/halation.cpp:16–20`). “Same parameters at any size” can mean repeatability at each chosen size; it cannot also imply an unchanged pixel-scale field across all sizes under that physical-size convention. This ambiguity belongs to the owner, not to an implementer’s silent reinterpretation.

Finally, **no processing-tile seams** is not the same requirement as **a texture whose left/right and top/bottom edges repeat seamlessly**. Global coordinate hashes solve the former prerequisite, not periodic boundary conditions. The second is a DESIGN question in Section 4.

### 1.3 Iterative models: one real case, not an invented reaction–diffusion engine

Grain Studio registers **Voronoi Stipple** with Relax and Adaptive placement. There is no registered reaction–diffusion model here. Halftone belongs to the sibling LRE pipeline, not this nineteen-layer Grain Studio inventory (`src/core/stack.cpp:378–442`; `src/grain/voronoi_stipple.cpp:40–45`).

Voronoi is a bounded, synchronous, finite-iteration solver. It reinitialises cell/site arrays in each padded render region, moves sites, may split/remove adaptive sites, swaps generations and performs a separate final mass pass (`src/grain/voronoi_stipple.cpp:115–139, 384–461`). An independent zero-overlap tile solve is not equivalent to the full field. Finite overlap can work **only with a complete dependency bound and the same global initialization, tie order, source sampling and boundary rules**.

The existing request is approximately `ceil(min(2800, effectiveIterations*4.5*spacing + 2*spacing + maxRadius))`. Default Adaptive spacing 16 / 8 iterations / Auto radius 4 requests **612 pixels**; Relax with Auto radius 16 requests **624**. The pipeline supplies at most 512. At spacing 64, Relax/Auto and a requested 12 iterations, the constructor silently reduces the count to **9** (`src/grain/voronoi_stipple.cpp:57–75`). Both discrepancies are CONFIRMED. The UI’s iteration integer is therefore not always the consumed integer.

The current comment asserting that the cone is sufficient is not a proof. A site can move up to `0.7*spacing` each step relative to its **previous position**, not its home cell, and final mass requires another dependency evaluation (`:361–371, 447–461`). The adequacy of the existing tighter `4.5*n` bound after repairing the 512 cap is **undetermined**; it should not be promoted to a confirmed exactness guarantee.

**Selected implementation architecture:** retain the CPU arithmetic but extract a global, immutable-previous-generation solver. Use disk-backed home-cell pages, run the requested iterations once per exact render identity, then rasterise the completed site field into arbitrary output tiles. This avoids rerunning a huge padded relaxation for every output tile. The blast radius is the Voronoi state/solver interface, global density access, stage executor and cache identity—not all procedural noise models. Tasks 16, 17, 18 deliberately split extraction, storage and integration.

For a finite global domain, the tasks specify a deliberately conservative proposed padding bound:

`H = ceil(R + 4 + s*(n+2)*(6 + 0.7*n))`

Here `s` is full-resolution spacing, `R` resolved maximum dot radius and `n` the requested 0…12 iterations. This is an engineering derivation for the current **finite-neighbor CPU algorithm**, not a runtime measurement or the minimum necessary halo. A home-cell site is within `(.5+.7n)s` of its home centre. Sampling adds `1.6s`; the searched 5×5 home-cell neighborhood adds at most `2.5s` from the sample to a candidate home centre. There are at most `n+1` backward state-dependency edges including final mass, plus source-cell extrema used by `blankAround`. The extra constants conservatively cover initial/raster/source reach and rounding. The implementation must retain this explicit dependency accounting; changing split movement, neighbor radius, blank-cell tests or sampling requires updating the proof (`src/grain/voronoi_stipple.cpp:18–30, 183–214, 276–293, 361–371, 421–431, 447–461`).

The formula gives **1,864 pixels** for `s=16,n=8,R=4`, and **12,971 pixels** for `s=64,n=12,R=64`. That is precisely why the proposed implementation does **not** allocate one giant padded colour image per tile. It uses global source access and bounded state pages. If the configured RAM/disk budget cannot hold the job’s resources, it must reject the requested operation before output creation, not silently reduce iterations. It does not promise a practical render time for a 40k-square Adaptive job.

For a future local-stencil reaction–diffusion solver, `N` synchronous iterations with stencil radius `r` require at least `N*r` dependency reach, plus any initialization/filter support, under explicitly fixed boundaries. An equilibrium solve with no fixed iteration bound has no general fixed-halo guarantee. This is reasoning about a future model, not a task against nonexistent code.

### 1.4 Fake precision: one shared UI limitation plus several different consumption rules

The shared factory gives every slider exactly **1,001 positions**. Decimal fields use zero decimals for an integer declaration and otherwise at least two decimals; numeric stepping uses the last displayed decimal. Slider displacement instead maps the parameter’s entire range into 1,000 intervals (`src/gui/style_kit.cpp:212–238`). Thus a field step of .01 does not imply a slider step of .01. Native track/key behavior is delegated to Qt style; its actual macOS interaction is undetermined. The requested jump/modifier behavior must become explicit application code.

This does **not** explain all ineffective decimal values:

| Case | Source conclusion | Disposition |
|---|---|---|
| Motion radius | Only `ceil(radius)` is consumed as kernel length; 6.01 and 6.99 select the same length. | CONFIRMED / REPAIR: preserve fractional contribution; retain exact integer kernels. Task 43. |
| Kuwahara radius | Integer neighborhood window, capped at 16. | CONFIRMED display/effective mismatch / REPAIR: show integer 1…16 and canonicalise effective legacy values. Task 43. |
| Surface radius | Fractional sigma survives, but constructor caps it at 16 while UI offers 64. | CONFIRMED / REPAIR: continuous .5…16, not an integer-only slider. Task 43. |
| Voronoi iterations | Integer, but silently reduced by context-budget logic. | CONFIRMED / REWRITE: execute requested count or reject the resource request. Task 18. |
| Ink Stipple noise amount | A shared percentage helper divides values >1 by 100, although this parameter’s domain is 0…2. | CONFIRMED / REPAIR: 1.01 must remain 1.01, not .0101. Task 6. |
| Seeds | Engine uint64; UI signed int through a double accessor. | CONFIRMED / REPAIR: exact unsigned decimal editor, not a floating field. Task 45. |
| Levels | One field edit reconstructs all endpoints from rounded 8-bit displays. | CONFIRMED / REPAIR: keyed updates and common numeric/graph precision. Task 46. |
| Bokeh / Ink dot growth | Binary raster support changes at lattice distances; not simply at every whole radius. | DESIGN: intentional quantisation; no automatic smoothing rewrite. Section 4. |
| Gaussian support, Gabor impulse mean | Ceil(kernel extent) does not remove fractional Gaussian weights; a Poisson mean is not an integer count. | No truncation defect established; preserve continuous semantics. Inventory identifies the consumption sites. |

The precision contract must be stated honestly: an editable decimal quantum must survive into the appropriate parameter representation. It cannot guarantee that every adjacent value changes an 8/16-bit output pixel on every input. A constant image, a saturated mask or final quantisation can legitimately hide small changes. This distinction avoids “fixing” valid floating-point models into arbitrary integer controls.

Tasks 37–44 define descriptors, exact decimal tick arithmetic, shared controls, keyboard-burst undo and three exhaustive migration groups. Task 45 and Tasks 46–49 cover special widgets. The old `sliderRow` signature remains as a sibling-app compatibility adapter; Grain Studio must have no remaining call sites after migration.

### 1.5 Where the abstractions are wrong

**Canonical parameters are missing as a shared boundary.** `loadStackFromJson` normalizes/defaults into engine objects; the GUI validates through it and then reparses the original JSON with different defaults. High Pass missing `blendMode` becomes Overlay in the engine and Add in the GUI; Gradient Map defaults are gray in the engine but warm in the editor. Arrays and curve point objects have different assumptions (`src/core/stack.cpp:40–54, 425–449`; `src/gui/main_window.cpp:1316–1334, 2272–2307, 2697–2698`). Separate pure canonicalisation from expensive model construction, and make GUI and engine consume the same result. REPAIR of the schema/adapter boundary, Tasks 4, 36.

**A render plan is missing.** Current pass grouping combines source identity, context selection, checkpoint quantisation and execution storage in one set of branches. The seam should name immutable original source, running composite, selected model context and compatibility checkpoints. Once those are explicit, previews, exports and grain plates can use the same execution contract. REWRITE, Tasks 9, 10, 12, 26.

**A bounded pixel store is missing.** Resident GUI pixels and multipass `MemStore` prevent memory from being bounded by tile size. A typed scratch store with checked 64-bit offsets, page ownership and resource budgets should underlie source snapshots, stage outputs and iterative state—not be emulated by several unrelated large vectors. REWRITE, Tasks 11, 19, 17.

**Document and job identity are incomplete.** Export reopens a path; preview works from previously decoded pixels. RAW options are global defaults. Preview generations advance at render start rather than every invalidating edit; cache insertion precedes the freshness gate. Bake keys describe the layer prefix but not an immutable source, and a fixed bake pathname is reused (`src/gui/main_window.cpp:1118–1125, 1181, 1223–1253, 2930–2936, 3100–3104, 3310–3324`; `src/io/raw_io.cpp:25–49`). Establish document snapshot identity, edit epoch, view and quality in every job/cache key. Source-proven invalidation/identity gaps are REPAIRs once the document store exists; the storage/edit-state boundary itself is a REWRITE. Tasks 22, 24, 20, 51.

**Undo exists; do not replace it.** Successful serialized layer/base changes go through `recordEdit`, including ordinary add/remove/reorder/enable, scalar edits and accepted colours. `EditCommand` merges nonzero gestures. The missing pieces are keyboard-burst identity and RAW redevelopment, which reopens the document and clears history (`src/gui/main_window.cpp:67–136, 825–834, 2580–2585`; `src/gui/main_window.h:87–102`). Failed stack construction also leaves mutated UI state without a matching new effective stack; fix validation/adoption and failure rollback rather than adding a second undo system. Tasks 40, 50, 51.

**There is debounce, but it is too late for construction.** The preview and histogram timers already exist; the audit does not claim otherwise. `rebuildStack()` materialises every model synchronously before starting them (`src/gui/main_window.cpp:621–625, 749–752, 1268–1285`). Cache immutable models by their actual constructor inputs, keep cheap canonical validation synchronous, and coalesce expensive construction. This is a targeted scheduling REWRITE, Task 50, not “add a timer somewhere.”

### 1.6 Colour, bit depth, ICC and scale

#### The specific preview/export mismatch

Source storage is native decoded data quantised to UNORM16; it is not an 8-bit-only application (`src/gui/image_document.cpp:18–30`). Export uses `ColorManager`, converting the source profile through a linear intermediate into bounded encoded sRGB working values and then back to source encoding (`src/core/pipeline.cpp:195–215`). The two GUI rendering paths call base/region processing on native-profile samples without this conversion (`src/gui/main_window.cpp:2951–2955, 3051–3056`). Consequently, an untagged/sRGB example can conceal a source-proven divergence on a non-sRGB profiled input.

Both crop and export checkpoint arithmetic operate in encoded working space: export deliberately uses identity ColorManager for intermediate stores, with ICC only at the real input/output boundaries (`src/core/pipeline.cpp:341–347, 358–395, 419–441`). There is no source proof of a different intermediate encoding, and the tasks must not introduce one. The shared executor must preserve that quantisation rule while correcting GUI profile boundaries and original/composite routing. The final display image must actually be converted to its declared display space; merely attaching sRGB metadata to native-profile samples is wrong. Tasks 9, 21.

#### Embedded profiles are not enough

`ColorManager` ignores one-channel ICC data and can silently fall back for malformed or incompatible profiles (`src/core/color.cpp:45–75`). `linearToSrgb` clamps outside [0,1] (`src/core/color.h:15–24`), so copying the original ICC bytes back to a file does not ensure preservation of out-of-sRGB colours. An effective identity stack should bypass needless processing conversion; enabled edits still operate in the legacy bounded gamut until a human-approved working-space policy changes. Tasks 7, 8 are narrow REPAIRs. A new wide-gamut/linear-light look is DESIGN, not a stealth compatibility patch.

The channel model also needs explicit policies. Mono Invert is skipped because all adjustment objects are skipped for fewer than three channels (`src/core/pipeline.cpp:61–64`); a local repair can support mono inversion without pretending that every RGB adjustment has meaningful grayscale semantics. Gray export bypasses its converter for mono inputs and drops alpha for RGBA conversion (`src/io/image_io.cpp:28–43`; `src/screen/gray_space.cpp:23–78`). Tasks 27, 32 fix the explicit contract or refuse an ambiguous alpha operation before writing.

TIFF alpha association and image orientation require validation at load, not guesses in a shader. PNG gray-alpha transforms are configured after `png_read_update_info`, followed by another update call (`src/io/png_io.cpp:40–49`); libpng requires transforms to be selected before that one-time update [R1]. Tasks 28, 29, 30 provide bounded repairs, including explicit rejection of unsupported variants rather than a broad untestable decoder rewrite.

#### Memory at 40,000 pixels

For a square 40,000×40,000 image, there are 1.6 billion pixels. Arithmetic from the source’s sample layouts gives:

| Storage | RGB | RGBA |
|---|---:|---:|
| One native 16-bit plane | 9.6 GB | 12.8 GB |
| Two retained multipass 16-bit planes (3+ passes) | 19.2 GB | 25.6 GB |
| One float32 plane | 19.2 GB | 25.6 GB |

These are decimal bytes, excluding source copies, halos, model workspaces, decoder allocations, caches and thread concurrency. Multipass allocates a full-frame store for each non-final pass; a two-pass job needs one, while three or more passes can retain two (`src/core/pipeline.cpp:419–441`). GUI load rejects more than 150 million pixels after opening the reader (`src/gui/image_document.cpp:13–30`); some RAW memory can already be allocated by then (`src/io/raw_io.cpp:44–83`). A 40k-long narrow image is not the same memory demand as a 40k square. Removing the guard alone is not a repair.

BigTIFF selection already exists above the implementation’s size threshold (`src/io/tiff_io.cpp:99–102`); “add BigTIFF” would be a false finding. The missing architecture is bounded source/intermediate/iterative storage, checked arithmetic and whole-job budgeting. Even a disk-backed design needs substantial free scratch space. GUI staged output may temporarily coexist with the previous destination and another copy during commit (`src/gui/file_safety.cpp:31–47`). Resource rejection is preferable to truncating a destination or silently changing quality.

CLI validation has a separate direct safety defect: arbitrary bit depths reach writer sizing, while the non-8-bit branch writes 16-bit samples; large tile options can invert `std::clamp` bounds (`src/cli/main.cpp:74–85`; `src/io/tiff_io.cpp:130–151`; `src/core/pipeline.cpp:459–460`). Tasks 2, 33, 31 belong ahead of any large-image claim.

### 1.7 Test harness and verification status

**A harness exists.** CMake registers `grain_tests` and offscreen `grain_ui_tests` (`CMakeLists.txt:249–252, 271–277`). The repository also includes LRE/tile tests, which are not substitutes for Grain Studio coverage. Existing Grain UI tests exercise edit history and export-related helpers (`tests/grain_ui_tests.cpp:154–173`). None was executed in this audit.

Task 1 preserves those targets and adds a stdlib-only static checker plus a truthful regression ledger; it does not stand up a competing framework. Each later task specifies concrete small-fixture assertions. Helpers should be isolated from Qt/rendering where practical, but **an assertion added to source is not a passing test**. With the stated downstream restriction, C++/Qt execution remains NOT RUN. Static acceptance comprises cited invariants, checked schema/fixtures, source diffs and declared test assertions, never a fabricated compile or launch result.

The final matrix covers all nineteen models and the actual failure dimensions: partition/order, selected input, profile/channel/depth, async identity, invalid options, undo boundaries and allocation failures. Large-scale tests use sparse/fake stores and checked arithmetic, not a giant allocation. Native UI and display observations are consolidated into three owner checks at the end of Section 4.

### 1.8 Architectural versus local: execution map

Every implementation item is classified in the following Section 3 index. **REWRITE** means a bounded architectural seam must change, not that the entire program should be replaced. **REPAIR** means preserve the structure/algorithm while fixing a local invariant, validation path or explicitly selected interaction contract.

The core rewrites are checkpoint semantics, stage planning/execution, bounded storage, global Voronoi state, immutable documents, exact preview convergence, deferred model construction and RAW edit-state ownership. The remaining tasks are repairs or integration of those seams. Do not dispatch this pack as one “fix everything” prompt: give one task at a time to a model with the completed prerequisites in its working tree. Overlap warnings in every task identify shared files; overlapping tasks are not safe to implement concurrently on the same branch.


## Section 2 — Inventory

# Section 2 — Control inventory

This is one table. `I###` is the stable reference used by the task files. Conditional controls have their condition in the name. Common controls are listed once with explicit model applicability rather than duplicating identical widgets nineteen times. The application, colour picker, export dialog and reachable `graingen` CLI are included; LRE’s own halftone controls are not Grain Studio controls.

**How to read precision:** every existing `sliderRow` uses integer slider positions 0…1000. A field with source argument `decimals=1` actually displays **two** decimal places. The table records the visible precision, the numeric-field increment, and the pre-rounding slider interval, not an invented fixed engine resolution (`src/gui/style_kit.cpp:212–238`). For a floating-point model there is generally **no single fixed smallest delta guaranteed to change every rendered image**: thresholding, cancellation, clamping and final 8/16-bit quantisation produce plateaus. “Continuous” means the fractional parameter survives the consuming expression; it is not a promise that every adjacent UI value changes a pixel. Integer loop counts and intentionally quantised morphology are distinguished explicitly.

A source line identifies consumption, not a runtime measurement. Backing numeric values normally travel through JSON and then the model’s float or int parameter structure. UI construction line references are given in the UI column. Repeated blur-radius rows describe the different consumption of the **same mode-dependent widget**.

| model | control | UI type | displayed range | displayed step/precision | backing type | consumed at (file:line) | effective granularity |
|---|---|---|---|---|---|---|---|
| filmGrain | I001 · stockProfile (Stock) | combo (`src/gui/main_window.cpp:1589`) | custom; kodakPortra400; kodakPortra800; kodakGold200; fujiSuperia400; ilfordHp5; kodakTriX | one option | enum/string | `src/grain/film_grain.cpp:60–69` | Discrete choice. |
| filmGrain | I002 · iso | slider + numeric field (`src/gui/main_window.cpp:1605`) | 50 … 6400 | 0 dp; field 1; slider 6.35 before field rounding | JSON number → float | `src/grain/film_grain.cpp:72–89` | Continuous ISO math; UI chooses integers, not an engine count. |
| filmGrain | I003 · grainSize (µm diameter) | slider + numeric field (`src/gui/main_window.cpp:1608`) | 0.5 … 50 | 2 dp; field 0.01; slider 0.0495 before field rounding | JSON number → float | `src/grain/film_grain.cpp:82–89` | Float → pitch; pitch floors at 0.75 px (D02), not integer truncation. |
| filmGrain | I004 · colorSaturation | slider + numeric field (`src/gui/main_window.cpp:1610`) | 0 … 1 | 2 dp; field 0.01; slider 0.001 before field rounding | JSON number → float | `src/grain/film_grain.cpp:91–110` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| filmGrain | I005 · amplitude | slider + numeric field (`src/gui/main_window.cpp:1614`) | 0 … 3 | 2 dp; field 0.01; slider 0.003 before field rounding | JSON number → float | `src/grain/film_grain.cpp:72–78` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| waveletNoise | I006 · featureSize | slider + numeric field (`src/gui/main_window.cpp:1618`) | 0.5 … 64 | 2 dp; field 0.01; slider 0.0635 before field rounding | JSON number → float | `src/grain/wavelet_noise.cpp:136–158` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| waveletNoise | I007 · octaves | slider + numeric field (`src/gui/main_window.cpp:1621`) | 1 … 6 | 0 dp; field 1; slider 0.005 before field rounding | JSON number → int | `src/grain/wavelet_noise.cpp:100–105, 150–158` | Integer octave loop count; step 1. |
| waveletNoise | I008 · lacunarity | slider + numeric field (`src/gui/main_window.cpp:1624`) | 1.2 … 4 | 2 dp; field 0.01; slider 0.0028 before field rounding | JSON number → float | `src/grain/wavelet_noise.cpp:100–105, 150–158` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| waveletNoise | I009 · gain | slider + numeric field (`src/gui/main_window.cpp:1627`) | 0.1 … 0.95 | 2 dp; field 0.01; slider 0.00085 before field rounding | JSON number → float | `src/grain/wavelet_noise.cpp:100–105, 150–158` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| waveletNoise | I010 · amplitude | slider + numeric field (`src/gui/main_window.cpp:1630`) | 0 … 3 | 2 dp; field 0.01; slider 0.003 before field rounding | JSON number → float | `src/grain/wavelet_noise.cpp:143, 159–163` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| gaborNoise | I011 · featureSize | slider + numeric field (`src/gui/main_window.cpp:1634`) | 1 … 64 | 2 dp; field 0.01; slider 0.063 before field rounding | JSON number → float | `src/grain/gabor_noise.cpp:16–29, 32–89` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| gaborNoise | I012 · frequency | slider + numeric field (`src/gui/main_window.cpp:1637`) | 0.02 … 2 | 2 dp; field 0.01; slider 0.00198 before field rounding | JSON number → float | `src/grain/gabor_noise.cpp:32–89` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| gaborNoise | I013 · angle (degrees) | slider + numeric field (`src/gui/main_window.cpp:1640`) | 0 … 180 | 0 dp; field 1; slider 0.18 before field rounding | JSON number → float | `src/grain/gabor_noise.cpp:44, 67–79` | Continuous angle math; UI is integer-stepped. |
| gaborNoise | I014 · spread | slider + numeric field (`src/gui/main_window.cpp:1643`) | 0 … 1 | 2 dp; field 0.01; slider 0.001 before field rounding | JSON number → float | `src/grain/gabor_noise.cpp:32–89` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| gaborNoise | I015 · impulses | slider + numeric field (`src/gui/main_window.cpp:1646`) | 0.5 … 32 | 2 dp; field 0.01; slider 0.0315 before field rounding | JSON number → float | `src/grain/gabor_noise.cpp:16–29, 32–89` | Float Poisson mean, NOT an integer count control. Sampled impulse count is discrete. |
| gaborNoise | I016 · amplitude | slider + numeric field (`src/gui/main_window.cpp:1650`) | 0 … 3 | 2 dp; field 0.01; slider 0.003 before field rounding | JSON number → float | `src/grain/gabor_noise.cpp:46, 83–87` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| cellularNoise | I017 · feature | combo (`src/gui/main_window.cpp:1656`) | F2−F1; F1; F2 | one option | enum/string | `src/grain/cellular_noise.cpp:16–25, 50–88` | Discrete choice. |
| cellularNoise | I018 · metric | combo (`src/gui/main_window.cpp:1667`) | Euclidean; Manhattan; Chebyshev | one option | enum/string | `src/grain/cellular_noise.cpp:16–25, 50–88` | Discrete choice. |
| cellularNoise | I019 · cellSize | slider + numeric field (`src/gui/main_window.cpp:1681`) | 1 … 96 | 2 dp; field 0.01; slider 0.095 before field rounding | JSON number → float | `src/grain/cellular_noise.cpp:90–115` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| cellularNoise | I020 · jitter | slider + numeric field (`src/gui/main_window.cpp:1684`) | 0 … 1 | 2 dp; field 0.01; slider 0.001 before field rounding | JSON number → float | `src/grain/cellular_noise.cpp:50–88` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| cellularNoise | I021 · amplitude | slider + numeric field (`src/gui/main_window.cpp:1687`) | 0 … 3 | 2 dp; field 0.01; slider 0.003 before field rounding | JSON number → float | `src/grain/cellular_noise.cpp:90–115` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| physicalGrain | I022 · grainSize (µm diameter) | slider + numeric field (`src/gui/main_window.cpp:1692`) | 0.2 … 40 | 2 dp; field 0.01; slider 0.0398 before field rounding | JSON number → float | `src/grain/physical_grain.cpp:27–46, 58–70` | Float radius; cell-size discretisation is an acceleration/field design, not integer radius. |
| physicalGrain | I023 · sizeVariation | slider + numeric field (`src/gui/main_window.cpp:1696`) | 0 … 0.95 | 2 dp; field 0.01; slider 0.00095 before field rounding | JSON number → float | `src/grain/physical_grain.cpp:58–70` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| physicalGrain | I024 · samples | slider + numeric field (`src/gui/main_window.cpp:1700`) | 1 … 32 | 0 dp; field 1; slider 0.031 before field rounding | JSON number → int | `src/grain/physical_grain.cpp:126–147` | Integer sample count; engine accepts 1…64, GUI 1…32. |
| physicalGrain | I025 · filterSigma / Softness | slider + numeric field (`src/gui/main_window.cpp:1704`) | 0.2 … 2 | 2 dp; field 0.01; slider 0.0018 before field rounding | JSON number → float | `src/grain/physical_grain.cpp:134–141` | Float sample-offset multiplier; declared halo only accounts for 3σ. |
| physicalGrain | I026 · amplitude | slider + numeric field (`src/gui/main_window.cpp:1708`) | 0 … 3 | 2 dp; field 0.01; slider 0.003 before field rounding | JSON number → float | `src/grain/physical_grain.cpp:143–157` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| stochastic | I027 · density | slider + numeric field (`src/gui/main_window.cpp:1713`) | 0.01 … 0.95 | 2 dp; field 0.01; slider 0.00094 before field rounding | JSON number → float | `src/grain/stochastic.cpp:16–30, 55–87` | Float rate; Poisson realisation is discrete. |
| stochastic | I028 · discSizeMin | slider + numeric field (`src/gui/main_window.cpp:1716`) | 0.5 … 100 | 2 dp; field 0.01; slider 0.0995 before field rounding | JSON number → float | `src/grain/stochastic.cpp:17–26, 57–67, 71–87` | Float radius, despite size wording; maximum silently raised to minimum. |
| stochastic | I029 · discSizeMax | slider + numeric field (`src/gui/main_window.cpp:1719`) | 0.5 … 100 | 2 dp; field 0.01; slider 0.0995 before field rounding | JSON number → float | `src/grain/stochastic.cpp:17–26, 57–67, 71–87` | Float radius; fixed one-pixel coverage transition. |
| stochastic | I030 · colorAmount | slider + numeric field (`src/gui/main_window.cpp:1728`) | 0 … 1 | 2 dp; field 0.01; slider 0.001 before field rounding | JSON number → float | `src/grain/stochastic.cpp:55–87` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| stochastic | I031 · amplitude | slider + numeric field (`src/gui/main_window.cpp:1731`) | 0 … 3 | 2 dp; field 0.01; slider 0.003 before field rounding | JSON number → float | `src/grain/stochastic.cpp:89–106` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| stochastic | I032 · colorNoise | checkbox (`src/gui/main_window.cpp:1722`) | off / on | 1 | bool | `src/grain/stochastic.cpp:55–87` | Boolean branch. |
| spectral | I033 · spectrumType | combo (`src/gui/main_window.cpp:1736`) | blue; white; pink; brown; custom | one option | enum/string | `src/grain/spectral.cpp:37–53` | Discrete choice. |
| spectral | I034 · customExponent (effective for Custom spectrum) | slider + numeric field (`src/gui/main_window.cpp:1745`) | -3 … 3 | 2 dp; field 0.01; slider 0.006 before field rounding | JSON number → float | `src/grain/spectral.cpp:56–91` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| spectral | I035 · freqLow | slider + numeric field (`src/gui/main_window.cpp:1748`) | 0 … 0.5 | 3 dp; field 0.001; slider 0.0005 before field rounding | JSON number → float | `src/grain/spectral.cpp:56–91` | Float frequency; GUI missing-key default .05, engine .02. Frequency-bin support is discrete but envelope weighting is continuous. |
| spectral | I036 · freqHigh | slider + numeric field (`src/gui/main_window.cpp:1751`) | 0 … 0.5 | 3 dp; field 0.001; slider 0.0005 before field rounding | JSON number → float | `src/grain/spectral.cpp:56–91` | Float; engine raises high to at least low+.005, then caps at .71. |
| spectral | I037 · anisotropy | slider + numeric field (`src/gui/main_window.cpp:1754`) | 0 … 1 | 2 dp; field 0.01; slider 0.001 before field rounding | JSON number → float | `src/grain/spectral.cpp:56–91` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| spectral | I038 · angle (degrees) | slider + numeric field (`src/gui/main_window.cpp:1757`) | 0 … 180 | 0 dp; field 1; slider 0.18 before field rounding | JSON number → float | `src/grain/spectral.cpp:56–91` | Continuous trigonometric parameter; integer UI step. |
| spectral | I039 · amplitude | slider + numeric field (`src/gui/main_window.cpp:1765`) | 0 … 3 | 2 dp; field 0.01; slider 0.003 before field rounding | JSON number → float | `src/grain/spectral.cpp:139–177` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| spectral | I040 · amplitudeModulation | checkbox (`src/gui/main_window.cpp:1761`) | off / on | 1 | bool | `src/grain/spectral.cpp:156–177` | Boolean branch. |
| crystal | I041 · crystalSize | slider + numeric field (`src/gui/main_window.cpp:1769`) | 0.5 … 12 | 2 dp; field 0.01; slider 0.0115 before field rounding | JSON number → float | `src/grain/crystal.cpp:26–43, 76–122` | Continuous polygon scale; hard pixel inclusion causes raster plateaus. |
| crystal | I042 · sizeVariation | slider + numeric field (`src/gui/main_window.cpp:1772`) | 0 … 0.8 | 2 dp; field 0.01; slider 0.0008 before field rounding | JSON number → float | `src/grain/crystal.cpp:26–43, 76–122` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| crystal | I043 · layers | slider + numeric field (`src/gui/main_window.cpp:1775`) | 1 … 12 | 0 dp; field 1; slider 0.011 before field rounding | JSON int → int | `src/grain/crystal.cpp:50–85` | Integer independent layer count. |
| crystal | I044 · filling | slider + numeric field (`src/gui/main_window.cpp:1780`) | 0.05 … 0.9 | 2 dp; field 0.01; slider 0.00085 before field rounding | JSON number → float | `src/grain/crystal.cpp:26–43, 76–85` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| crystal | I045 · sensitivity | slider + numeric field (`src/gui/main_window.cpp:1783`) | -3 … 3 | 2 dp; field 0.01; slider 0.006 before field rounding | JSON number → float | `src/grain/crystal.cpp:50–70` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| crystal | I046 · amplitude | slider + numeric field (`src/gui/main_window.cpp:1786`) | 0 … 3 | 2 dp; field 0.01; slider 0.003 before field rounding | JSON number → float | `src/grain/crystal.cpp:124–138` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| pointillist | I047 · markType | combo (`src/gui/main_window.cpp:1833`) | dot; square; polygon; line | one option | enum/string | `src/grain/pointillist.cpp:290–354` | Discrete choice. |
| pointillist | I048 · sizeMin | slider + numeric field (`src/gui/main_window.cpp:1843`) | 0.5 … 32 | 2 dp; field 0.01; slider 0.0315 before field rounding | JSON number → float | `src/grain/pointillist.cpp:106–136, 221–229, 290–354` | Float mark radius / line width; pairing silently normalised by constructor. |
| pointillist | I049 · sizeMax | slider + numeric field (`src/gui/main_window.cpp:1846`) | 0.5 … 32 | 2 dp; field 0.01; slider 0.0315 before field rounding | JSON number → float | `src/grain/pointillist.cpp:106–136, 221–229, 290–354` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| pointillist | I050 · vertices (polygon) | slider + numeric field (`src/gui/main_window.cpp:1850`) | 3 … 12 | 0 dp; field 1; slider 0.009 before field rounding | JSON number → int | `src/grain/pointillist.cpp:106–126, 321–354` | Integer polygon side count. |
| pointillist | I051 · angle (non-dot) | slider + numeric field (`src/gui/main_window.cpp:1854`) | 0 … 360 | 0 dp; field 1; slider 0.36 before field rounding | JSON number → float | `src/grain/pointillist.cpp:221–229, 290–354` | Continuous angle math; integer UI. |
| pointillist | I052 · angleRange (non-dot) | slider + numeric field (`src/gui/main_window.cpp:1857`) | 0 … 180 | 0 dp; field 1; slider 0.18 before field rounding | JSON number → float | `src/grain/pointillist.cpp:221–229, 290–354` | Continuous distribution width; integer UI. |
| pointillist | I053 · warpMin | slider + numeric field (`src/gui/main_window.cpp:1863`) | 0 … 1 | 2 dp; field 0.01; slider 0.001 before field rounding | JSON number → float | `src/grain/pointillist.cpp:221–229, 321–354` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| pointillist | I054 · warpMax | slider + numeric field (`src/gui/main_window.cpp:1866`) | 0 … 1 | 2 dp; field 0.01; slider 0.001 before field rounding | JSON number → float | `src/grain/pointillist.cpp:221–229, 321–354` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| pointillist | I055 · lengthMin (line) | slider + numeric field (`src/gui/main_window.cpp:1870`) | 1 … 128 | 0 dp; field 1; slider 0.127 before field rounding | JSON number → float | `src/grain/pointillist.cpp:112–114, 184–224, 290–318` | Float segment geometry; integer UI, not engine truncation. |
| pointillist | I056 · lengthMax (line) | slider + numeric field (`src/gui/main_window.cpp:1873`) | 1 … 128 | 0 dp; field 1; slider 0.127 before field rounding | JSON number → float | `src/grain/pointillist.cpp:112–114, 184–224, 290–318` | Float segment geometry; integer UI, not engine truncation. |
| pointillist | I057 · segments (line) | slider + numeric field (`src/gui/main_window.cpp:1876`) | 1 … 8 | 0 dp; field 1; slider 0.007 before field rounding | JSON number → int | `src/grain/pointillist.cpp:290–318` | Integer polyline segment count. |
| pointillist | I058 · spacingMin | slider + numeric field (`src/gui/main_window.cpp:1887`) | 1 … 64 | 2 dp; field 0.01; slider 0.063 before field rounding | JSON number → float | `src/grain/pointillist.cpp:106–126, 175–204` | Continuous density/cell geometry; candidate cap 512 is a separate quality limit. |
| pointillist | I059 · spacingMax | slider + numeric field (`src/gui/main_window.cpp:1890`) | 1 … 128 | 2 dp; field 0.01; slider 0.127 before field rounding | JSON number → float | `src/grain/pointillist.cpp:106–126, 175–204` | Continuous cell geometry; candidate cap can defeat high requested density. |
| pointillist | I060 · phases | slider + numeric field (`src/gui/main_window.cpp:1900`) | 1 … 4 | 0 dp; field 1; slider 0.003 before field rounding | JSON number → int | `src/grain/pointillist.cpp:209–229` | Integer overprint-phase count. |
| pointillist | I061 · jitter (jitter colour mode) | slider + numeric field (`src/gui/main_window.cpp:1919`) | 0 … 1 | 2 dp; field 0.01; slider 0.001 before field rounding | JSON number → float | `src/grain/pointillist.cpp:245–287` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| pointillist | I062 · buckets (bucket colour mode) | slider + numeric field (`src/gui/main_window.cpp:1923`) | 3 … 12 | 0 dp; field 1; slider 0.009 before field rounding | JSON number → int | `src/grain/pointillist.cpp:245–287` | Integer hue-bin count. |
| pointillist | I063 · bucketSaturation | slider + numeric field (`src/gui/main_window.cpp:1926`) | 0 … 1 | 2 dp; field 0.01; slider 0.001 before field rounding | JSON number → float | `src/grain/pointillist.cpp:245–287` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| pointillist | I064 · radial (line) | checkbox (`src/gui/main_window.cpp:1878`) | off / on | 1 | bool | `src/grain/pointillist.cpp:290–318` | Boolean branch. |
| pointillist | I065 · invertTone | checkbox (`src/gui/main_window.cpp:1891`) | off / on | 1 | bool | `src/grain/pointillist.cpp:235–243` | Boolean branch. |
| pointillist | I066 · colorMode | combo (`src/gui/main_window.cpp:1902`) | image; fixed; jitter; buckets; primaries | one option | enum/string | `src/grain/pointillist.cpp:245–287` | Discrete choice. |
| pointillist | I067 · markColor (fixed) | colour swatch → shared colour picker (`src/gui/main_window.cpp:1915`) | RGB [0,1]³ | See colour-picker rows; no alpha | JSON array[3] → float[3] | `src/grain/pointillist.cpp:245–287` | Float RGB; RGB/hex entry is 8-bit, HSV canvas can retain finer values. |
| pointillist | I068 · background | colour swatch → shared colour picker (`src/gui/main_window.cpp:1930`) | RGB [0,1]³ | See colour-picker rows; no alpha | JSON array[3] → float[3] | `src/grain/pointillist.cpp:146–174` | Float RGB; RGB/hex entry is 8-bit, HSV canvas can retain finer values. |
| pointillist | I069 · overpaint | checkbox (`src/gui/main_window.cpp:1932`) | off / on | 1 | bool | `src/grain/pointillist.cpp:146–174` | Boolean branch. |
| inkStipple | I070 · preBlur enabled | checkbox (`src/gui/main_window.cpp:1943`) | off / on | 1 | bool | `src/gui/main_window.cpp:1943–1954`; `src/grain/ink_stipple.cpp:128–144` | Boolean branch. |
| inkStipple | I071 · blurRadius (enabled) | slider + numeric field (`src/gui/main_window.cpp:1957`) | 0.5 … 12 | 2 dp; field 0.01; slider 0.0115 before field rounding | JSON number → float | `src/grain/ink_stipple.cpp:128–144` | Float Gaussian sigma; integer kernel extent retains fractional weights. |
| inkStipple | I072 · lift | slider + numeric field (`src/gui/main_window.cpp:1960`) | 0 … 0.8 | 2 dp; field 0.01; slider 0.0008 before field rounding | JSON number → float | `src/grain/ink_stipple.cpp:215–217, 427–430` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| inkStipple | I073 · noiseScale (pink/value) | slider + numeric field (`src/gui/main_window.cpp:1980`) | 1 … 64 | 0 dp; field 1; slider 0.063 before field rounding | JSON number → float | `src/grain/ink_stipple.cpp:131–135, 182–207, 338–342, 358–380` | Float spatial scale; GUI chooses integer steps. |
| inkStipple | I074 · noiseAmount | slider + numeric field (`src/gui/main_window.cpp:1983`) | 0 … 2 | 2 dp; field 0.01; slider 0.002 before field rounding | JSON number → float | `src/grain/ink_stipple.cpp:215–217, 427–430` | Parser divides values >1 by 100 (`src/core/stack.cpp:222`): 1.01 becomes .0101. |
| inkStipple | I075 · minRadius / Dot growth | slider + numeric field (`src/gui/main_window.cpp:1986`) | 0 … 6 | 2 dp; field 0.01; slider 0.006 before field rounding | JSON number → float | `src/grain/ink_stipple.cpp:131–135, 223–246, 338–342, 435–457` | Binary disk morphology: changes at sqrt(dx²+dy²), NOT simply every integer. Deliberate quantisation (D02). |
| inkStipple | I076 · rippleAmount | slider + numeric field (`src/gui/main_window.cpp:1989`) | 0 … 8 | 2 dp; field 0.01; slider 0.008 before field rounding | JSON number → float | `src/grain/ink_stipple.cpp:131–135, 269–300, 338–342, 484–523` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| inkStipple | I077 · rippleScale | slider + numeric field (`src/gui/main_window.cpp:1992`) | 2 … 64 | 0 dp; field 1; slider 0.062 before field rounding | JSON number → float | `src/grain/ink_stipple.cpp:131–135, 269–300, 338–342, 484–523` | Float spatial scale; integer UI. |
| inkStipple | I078 · sharpen | slider + numeric field (`src/gui/main_window.cpp:1995`) | 0 … 2 | 2 dp; field 0.01; slider 0.002 before field rounding | JSON number → float | `src/grain/ink_stipple.cpp:293–300, 512–522` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| inkStipple | I079 · noiseType | combo (`src/gui/main_window.cpp:1965`) | white; blue; pink; value | one option | enum/string | `src/grain/ink_stipple.cpp:177–205` | Discrete choice. |
| inkStipple | I080 · inkMode | combo (`src/gui/main_window.cpp:2000`) | fixed; image; primaries | one option | enum/string | `src/grain/ink_stipple.cpp:108–126, 300–477` | Discrete choice. |
| inkStipple | I081 · ink (fixed) | colour swatch → shared colour picker (`src/gui/main_window.cpp:2047`) | RGB [0,1]³ | See colour-picker rows; no alpha | JSON array[3] → float[3] | `src/grain/ink_stipple.cpp:300–315` | Float RGB; RGB/hex entry is 8-bit, HSV canvas can retain finer values. |
| inkStipple | I082 · paper | colour swatch → shared colour picker (`src/gui/main_window.cpp:2049`) | RGB [0,1]³ | See colour-picker rows; no alpha | JSON array[3] → float[3] | `src/grain/ink_stipple.cpp:300–315` | Float RGB; RGB/hex entry is 8-bit, HSV canvas can retain finer values. |
| inkStipple | I083 · overpaint | checkbox (`src/gui/main_window.cpp:2051`) | off / on | 1 | bool | `src/grain/ink_stipple.cpp:300–315` | Boolean branch. |
| voronoiStipple | I084 · placement | combo (`src/gui/main_window.cpp:2065`) | relax; adaptive | one option | enum/string | `src/grain/voronoi_stipple.cpp:47–69, 384–445` | Discrete choice. |
| voronoiStipple | I085 · spacing | slider + numeric field (`src/gui/main_window.cpp:2081`) | 4 … 64 | 2 dp; field 0.01; slider 0.06 before field rounding | JSON number → float | `src/grain/voronoi_stipple.cpp:47–75, 83–139` | Float lattice geometry; changes cell identities as spacing changes. |
| voronoiStipple | I086 · hysteresis (adaptive) | slider + numeric field (`src/gui/main_window.cpp:2085`) | 0.05 … 1.5 | 2 dp; field 0.01; slider 0.00145 before field rounding | JSON number → float | `src/grain/voronoi_stipple.cpp:384–445` | Float split/remove thresholds; discrete topology changes are expected. |
| voronoiStipple | I087 · maxRadius (0 = Auto) | slider + numeric field (`src/gui/main_window.cpp:2089`) | 0 … 24 | 2 dp; field 0.01; slider 0.024 before field rounding | JSON number → float | `src/grain/voronoi_stipple.cpp:55–60, 375–380, 459–461` | Float cap; 0 is sentinel, positive value below minRadius violates clamp precondition. |
| voronoiStipple | I088 · iterations | slider + numeric field (`src/gui/main_window.cpp:2092`) | 0 … 12 | 0 dp; field 1; slider 0.012 before field rounding | JSON number → int | `src/grain/voronoi_stipple.cpp:61–69, 384–445` | Integer, but silently reduced by halo budget. At spacing64/maxRadiusAuto/relax, requested12 → effective9. |
| voronoiStipple | I089 · samples | slider + numeric field (`src/gui/main_window.cpp:2095`) | 8 … 96 | 0 dp; field 1; slider 0.088 before field rounding | JSON number → int | `src/grain/voronoi_stipple.cpp:260–282` | Integer Monte-Carlo sample count. |
| voronoiStipple | I090 · dotScale | slider + numeric field (`src/gui/main_window.cpp:2098`) | 0.25 … 2 | 2 dp; field 0.01; slider 0.00175 before field rounding | JSON number → float | `src/grain/voronoi_stipple.cpp:375–380, 459–461` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| voronoiStipple | I091 · minRadius | slider + numeric field (`src/gui/main_window.cpp:2101`) | 0 … 4 | 2 dp; field 0.01; slider 0.004 before field rounding | JSON number → float | `src/grain/voronoi_stipple.cpp:90–91, 375–380, 459–461` | Continuous radius cutoff; adaptive min must not exceed resolved max. |
| voronoiStipple | I092 · jitter | slider + numeric field (`src/gui/main_window.cpp:2104`) | 0 … 1 | 2 dp; field 0.01; slider 0.001 before field rounding | JSON number → float | `src/grain/voronoi_stipple.cpp:130–135` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| voronoiStipple | I093 · gamma | slider + numeric field (`src/gui/main_window.cpp:2107`) | 0.25 … 4 | 2 dp; field 0.01; slider 0.00375 before field rounding | JSON number → float | `src/grain/voronoi_stipple.cpp:102–112` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| voronoiStipple | I094 · invertTone | checkbox (`src/gui/main_window.cpp:2109`) | off / on | 1 | bool | `src/grain/voronoi_stipple.cpp:102–112` | Boolean branch. |
| voronoiStipple | I095 · inkMode | combo (`src/gui/main_window.cpp:2118`) | fixed; image | one option | enum/string | `src/grain/voronoi_stipple.cpp:497–567` | Discrete choice. |
| voronoiStipple | I096 · ink (fixed) | colour swatch → shared colour picker (`src/gui/main_window.cpp:2163`) | RGB [0,1]³ | See colour-picker rows; no alpha | JSON array[3] → float[3] | `src/grain/voronoi_stipple.cpp:497–567` | Float RGB; RGB/hex entry is 8-bit, HSV canvas can retain finer values. |
| voronoiStipple | I097 · paper | colour swatch → shared colour picker (`src/gui/main_window.cpp:2165`) | RGB [0,1]³ | See colour-picker rows; no alpha | JSON array[3] → float[3] | `src/grain/voronoi_stipple.cpp:497–567` | Float RGB; RGB/hex entry is 8-bit, HSV canvas can retain finer values. |
| voronoiStipple | I098 · overpaint | checkbox (`src/gui/main_window.cpp:2167`) | off / on | 1 | bool | `src/grain/voronoi_stipple.cpp:497–567` | Boolean branch. |
| saltPepper | I099 · amount | slider + numeric field (`src/gui/main_window.cpp:2176`) | 0 … 0.25 | 3 dp; field 0.001; slider 0.00025 before field rounding | JSON number → float | `src/grain/salt_pepper.cpp:25–38` | Float probability compared to 24-bit hash samples; a finite image has plateaus. |
| saltPepper | I100 · balance | slider + numeric field (`src/gui/main_window.cpp:2179`) | 0 … 1 | 2 dp; field 0.01; slider 0.001 before field rounding | JSON number → float | `src/grain/salt_pepper.cpp:25–38` | Float probability compared to hashed samples. |
| saltPepper | I101 · size (cell width, px) | slider + numeric field (`src/gui/main_window.cpp:2182`) | 1 … 4 | 0 dp; field 1; slider 0.003 before field rounding | JSON number → int | `src/grain/salt_pepper.cpp:9–12, 18–23` | Integer grid-cell width; square cells, no radius/roundness parameter. |
| saltPepper | I102 · colorful | checkbox (`src/gui/main_window.cpp:2184`) | off / on | 1 | bool | `src/grain/salt_pepper.cpp:24–41` | Boolean branch. |
| blur | I103 · mode | combo (`src/gui/main_window.cpp:2195`) | gaussian; bokeh; motion; spin; zoom; surface; kuwahara | one option | enum/string | `src/grain/blur_layer.cpp:12–30, 76–270` | Discrete choice. |
| blur | I104 · radius (Gaussian) | slider + numeric field (`src/gui/main_window.cpp:2223`) | 0.5 … 64 | 2 dp; field 0.01; slider 0.0635 before field rounding | JSON number → float | `src/grain/blur_layer.cpp:76–111` | Float Gaussian sigma with discrete finite support; not integer-only. |
| blur | I105 · radius (Bokeh) | slider + numeric field (`src/gui/main_window.cpp:2223`) | 0.5 … 64 | 2 dp; field 0.01; slider 0.0635 before field rounding | JSON number → float | `src/grain/blur_layer.cpp:115–144` | Binary disk taps: thresholds at lattice distances; tap thinning changes too (D02). |
| blur | I106 · radius (Motion) | slider + numeric field (`src/gui/main_window.cpp:2223`) | 0.5 … 64 | 2 dp; field 0.01; slider 0.0635 before field rounding | JSON number → float | `src/grain/blur_layer.cpp:147–164` | ceil(radius) is sole length consumed; 6.01 and 6.99 use same L=7. Accidental fractional loss. |
| blur | I107 · radius (Spin, degrees) | slider + numeric field (`src/gui/main_window.cpp:2223`) | 0.5 … 64 | 2 dp; field 0.01; slider 0.0635 before field rounding | JSON number → float | `src/grain/blur_layer.cpp:167–200` | Continuous path length sampled at 25 rounded pixel taps, bounded context (D02). |
| blur | I108 · radius (Zoom, percent) | slider + numeric field (`src/gui/main_window.cpp:2223`) | 0.5 … 64 | 2 dp; field 0.01; slider 0.0635 before field rounding | JSON number → float | `src/grain/blur_layer.cpp:167–200` | Continuous path scale sampled at 25 rounded pixel taps, bounded context (D02). |
| blur | I109 · radius (Surface) | slider + numeric field (`src/gui/main_window.cpp:2223`) | 0.5 … 64 | 2 dp; field 0.01; slider 0.0635 before field rounding | JSON number → float | `src/grain/blur_layer.cpp:25–30, 202–234` | Float sigma survives, but constructor caps radius at16. Display16.01…64 is ineffective. |
| blur | I110 · radius (Kuwahara) | slider + numeric field (`src/gui/main_window.cpp:2223`) | 0.5 … 64 | 2 dp; field 0.01; slider 0.0635 before field rounding | JSON number → float | `src/grain/blur_layer.cpp:25–30, 237–270` | ceil(radius) integer window, constructor cap16; make effective window integer1…16. |
| blur | I111 · angle (Motion) | slider + numeric field (`src/gui/main_window.cpp:2227`) | 0 … 180 | 0 dp; field 1; slider 0.18 before field rounding | JSON number → float | `src/grain/blur_layer.cpp:147–164` | Continuous trigonometric path; tap coordinates round, UI integer. |
| blur | I112 · threshold (Surface) | slider + numeric field (`src/gui/main_window.cpp:2231`) | 0.01 … 1 | 2 dp; field 0.01; slider 0.00099 before field rounding | JSON number → float | `src/grain/blur_layer.cpp:202–234` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| blur | I113 · highlightBoost (Bokeh) | slider + numeric field (`src/gui/main_window.cpp:2235`) | 1 … 3 | 2 dp; field 0.01; slider 0.002 before field rounding | JSON number → float | `src/grain/blur_layer.cpp:115–144` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| blackWhite | I114 · reds | slider + numeric field (`src/gui/main_window.cpp:2246`) | -2 … 3 | 2 dp; field 0.01; slider 0.005 before field rounding | JSON number → float | `src/grain/bw_mixer.h:25–53` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| blackWhite | I115 · yellows | slider + numeric field (`src/gui/main_window.cpp:2246`) | -2 … 3 | 2 dp; field 0.01; slider 0.005 before field rounding | JSON number → float | `src/grain/bw_mixer.h:25–53` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| blackWhite | I116 · greens | slider + numeric field (`src/gui/main_window.cpp:2246`) | -2 … 3 | 2 dp; field 0.01; slider 0.005 before field rounding | JSON number → float | `src/grain/bw_mixer.h:25–53` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| blackWhite | I117 · cyans | slider + numeric field (`src/gui/main_window.cpp:2246`) | -2 … 3 | 2 dp; field 0.01; slider 0.005 before field rounding | JSON number → float | `src/grain/bw_mixer.h:25–53` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| blackWhite | I118 · blues | slider + numeric field (`src/gui/main_window.cpp:2246`) | -2 … 3 | 2 dp; field 0.01; slider 0.005 before field rounding | JSON number → float | `src/grain/bw_mixer.h:25–53` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| blackWhite | I119 · magentas | slider + numeric field (`src/gui/main_window.cpp:2246`) | -2 … 3 | 2 dp; field 0.01; slider 0.005 before field rounding | JSON number → float | `src/grain/bw_mixer.h:25–53` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| highPass | I120 · radius | slider + numeric field (`src/gui/main_window.cpp:2250`) | 0.5 … 60 | 2 dp; field 0.01; slider 0.0595 before field rounding | JSON number → float | `src/grain/high_pass.cpp:9–39` | Float sigma, floored at .4 (radius ≤.8 plateau), finite kernel cap256 (D02). |
| highPass | I121 · amount | slider + numeric field (`src/gui/main_window.cpp:2253`) | 0 … 4 | 2 dp; field 0.01; slider 0.004 before field rounding | JSON number → float | `src/grain/high_pass.cpp:62–71` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| invert | I122 · amount | slider + numeric field (`src/gui/main_window.cpp:2257`) | 0 … 1 | 2 dp; field 0.01; slider 0.001 before field rounding | JSON number → float | `src/grain/adjust_layers.h:17–27` | Continuous amount; entire adjustment skipped by pipeline for channels<3. |
| hueSat | I123 · hue | slider + numeric field (`src/gui/main_window.cpp:2261`) | -180 … 180 | 0 dp; field 1; slider 0.36 before field rounding | JSON number → float | `src/grain/adjust_layers.h:33–77` | Float angle; UI integer. |
| hueSat | I124 · saturation | slider + numeric field (`src/gui/main_window.cpp:2264`) | -1 … 1 | 2 dp; field 0.01; slider 0.002 before field rounding | JSON number → float | `src/grain/adjust_layers.h:33–77` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| hueSat | I125 · vibrancy | slider + numeric field (`src/gui/main_window.cpp:2267`) | -1 … 1 | 2 dp; field 0.01; slider 0.002 before field rounding | JSON number → float | `src/grain/adjust_layers.h:33–77` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| hueSat | I126 · lightness | slider + numeric field (`src/gui/main_window.cpp:2270`) | -1 … 1 | 2 dp; field 0.01; slider 0.002 before field rounding | JSON number → float | `src/grain/adjust_layers.h:33–77` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| gradientMap | I127 · shadowColor | colour swatch → shared colour picker (`src/gui/main_window.cpp:2304`) | RGB [0,1]³ | See colour-picker rows; no alpha | JSON array[3] → float[3] | `src/grain/adjust_layers.h:86–116` | Float RGB; RGB/hex entry is 8-bit, HSV canvas can retain finer values. |
| gradientMap | I128 · midColor | colour swatch → shared colour picker (`src/gui/main_window.cpp:2305`) | RGB [0,1]³ | See colour-picker rows; no alpha | JSON array[3] → float[3] | `src/grain/adjust_layers.h:86–116` | Float RGB; RGB/hex entry is 8-bit, HSV canvas can retain finer values. |
| gradientMap | I129 · highColor | colour swatch → shared colour picker (`src/gui/main_window.cpp:2307`) | RGB [0,1]³ | See colour-picker rows; no alpha | JSON array[3] → float[3] | `src/grain/adjust_layers.h:86–116` | Float RGB; RGB/hex entry is 8-bit, HSV canvas can retain finer values. |
| gradientMap | I130 · midPos | slider + numeric field (`src/gui/main_window.cpp:2309`) | 0.05 … 0.95 | 2 dp; field 0.01; slider 0.0009 before field rounding | JSON number → float | `src/grain/adjust_layers.h:86–116` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| halation | I131 · threshold | slider + numeric field (`src/gui/main_window.cpp:2313`) | 0 … 0.99 | 2 dp; field 0.01; slider 0.00099 before field rounding | JSON number → float | `src/grain/halation.cpp:29–77` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| halation | I132 · radius (µm) | slider + numeric field (`src/gui/main_window.cpp:2316`) | 20 … 2000 | 0 dp; field 1; slider 1.98 before field rounding | JSON number → float | `src/grain/halation.cpp:23–36` | Float width-scaled sigma; UI integer µm. Kernel currently depends on supplied shared margin. |
| halation | I133 · strength | slider + numeric field (`src/gui/main_window.cpp:2319`) | 0 … 2 | 2 dp; field 0.01; slider 0.002 before field rounding | JSON number → float | `src/grain/halation.cpp:83–87` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| halation | I134 · tint.R | slider + numeric field (`src/gui/main_window.cpp:2338`) | 0 … 1 | 2 dp; field 0.01; slider 0.001 before field rounding | JSON number → float | `src/grain/halation.cpp:83–87` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| halation | I135 · tint.G | slider + numeric field (`src/gui/main_window.cpp:2340`) | 0 … 1 | 2 dp; field 0.01; slider 0.001 before field rounding | JSON number → float | `src/grain/halation.cpp:83–87` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| halation | I136 · tint.B | slider + numeric field (`src/gui/main_window.cpp:2342`) | 0 … 1 | 2 dp; field 0.01; slider 0.001 before field rounding | JSON number → float | `src/grain/halation.cpp:83–87` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| ALL 19 layers | I137 · input | combo (`src/gui/main_window.cpp:2360`) | original; composite below | one option | enum/string | `src/core/stack.cpp:459–462`; `src/core/pipeline.cpp:90–113, 235–249` | Discrete choice. |
| ALL 19 layers | I138 · opacity | slider + numeric field (`src/gui/main_window.cpp:2385`) | 0 … 1 | 2 dp; field 0.01; slider 0.001 before field rounding | JSON number → float | `src/core/pipeline.cpp:56–58, 126–176` | Float blend weight; zero opacity still creates a checkpoint in splitIntoPasses. |
| All except blackWhite, invert, hueSat, gradientMap | I139 · blendMode | combo (`src/gui/main_window.cpp:2390`) | add; overlay; softLight; hardLight; screen; multiply | one option | enum/string | `src/core/blend.h:12–59`; `src/core/pipeline.cpp:157–176` | Discrete choice. |
| filmGrain, stochastic, physicalGrain, spectral, waveletNoise, gaborNoise, cellularNoise, crystal, saltPepper, highPass | I140 · shadows | slider + numeric field (`src/gui/main_window.cpp:2417`) | 0 … 2 | 2 dp; field 0.01; slider 0.002 before field rounding | JSON number → float | `src/core/pipeline.cpp:126–156` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| filmGrain, stochastic, physicalGrain, spectral, waveletNoise, gaborNoise, cellularNoise, crystal, saltPepper, highPass | I141 · highlights | slider + numeric field (`src/gui/main_window.cpp:2422`) | 0 … 2 | 2 dp; field 0.01; slider 0.002 before field rounding | JSON number → float | `src/core/pipeline.cpp:126–156` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| filmGrain, stochastic, physicalGrain, spectral, waveletNoise, gaborNoise, cellularNoise, crystal, saltPepper, highPass | I142 · channelGains.R | slider + numeric field (`src/gui/main_window.cpp:2431`) | 0 … 2 | 2 dp; field 0.01; slider 0.002 before field rounding | JSON number → float | `src/core/pipeline.cpp:126–156` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| filmGrain, stochastic, physicalGrain, spectral, waveletNoise, gaborNoise, cellularNoise, crystal, saltPepper, highPass | I143 · channelGains.G | slider + numeric field (`src/gui/main_window.cpp:2431`) | 0 … 2 | 2 dp; field 0.01; slider 0.002 before field rounding | JSON number → float | `src/core/pipeline.cpp:126–156` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| filmGrain, stochastic, physicalGrain, spectral, waveletNoise, gaborNoise, cellularNoise, crystal, saltPepper, highPass | I144 · channelGains.B | slider + numeric field (`src/gui/main_window.cpp:2431`) | 0 … 2 | 2 dp; field 0.01; slider 0.002 before field rounding | JSON number → float | `src/core/pipeline.cpp:126–156` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| ALL 19 layers | I145 · blendIf.this[0] | four-handle bar (`src/gui/main_window.cpp:2449`) | 0 … 1 | pointer resolution, no numeric readout | JSON number → float | `src/gui/blendif_bar.cpp:90–104`; `src/core/pipeline.cpp:20–27, 126–176` | Continuous normalised thresholds; ordering repair can leave non-monotonic values. |
| ALL 19 layers | I146 · blendIf.this[1] | four-handle bar (`src/gui/main_window.cpp:2449`) | 0 … 1 | pointer resolution, no numeric readout | JSON number → float | `src/gui/blendif_bar.cpp:90–104`; `src/core/pipeline.cpp:20–27, 126–176` | Continuous normalised thresholds; ordering repair can leave non-monotonic values. |
| ALL 19 layers | I147 · blendIf.this[2] | four-handle bar (`src/gui/main_window.cpp:2449`) | 0 … 1 | pointer resolution, no numeric readout | JSON number → float | `src/gui/blendif_bar.cpp:90–104`; `src/core/pipeline.cpp:20–27, 126–176` | Continuous normalised thresholds; ordering repair can leave non-monotonic values. |
| ALL 19 layers | I148 · blendIf.this[3] | four-handle bar (`src/gui/main_window.cpp:2449`) | 0 … 1 | pointer resolution, no numeric readout | JSON number → float | `src/gui/blendif_bar.cpp:90–104`; `src/core/pipeline.cpp:20–27, 126–176` | Continuous normalised thresholds; ordering repair can leave non-monotonic values. |
| ALL 19 layers | I149 · blendIf.underlying[0] | four-handle bar (`src/gui/main_window.cpp:2454`) | 0 … 1 | pointer resolution, no numeric readout | JSON number → float | `src/gui/blendif_bar.cpp:90–104`; `src/core/pipeline.cpp:20–27, 126–176` | Continuous normalised thresholds; ordering repair can leave non-monotonic values. |
| ALL 19 layers | I150 · blendIf.underlying[1] | four-handle bar (`src/gui/main_window.cpp:2454`) | 0 … 1 | pointer resolution, no numeric readout | JSON number → float | `src/gui/blendif_bar.cpp:90–104`; `src/core/pipeline.cpp:20–27, 126–176` | Continuous normalised thresholds; ordering repair can leave non-monotonic values. |
| ALL 19 layers | I151 · blendIf.underlying[2] | four-handle bar (`src/gui/main_window.cpp:2454`) | 0 … 1 | pointer resolution, no numeric readout | JSON number → float | `src/gui/blendif_bar.cpp:90–104`; `src/core/pipeline.cpp:20–27, 126–176` | Continuous normalised thresholds; ordering repair can leave non-monotonic values. |
| ALL 19 layers | I152 · blendIf.underlying[3] | four-handle bar (`src/gui/main_window.cpp:2454`) | 0 … 1 | pointer resolution, no numeric readout | JSON number → float | `src/gui/blendif_bar.cpp:90–104`; `src/core/pipeline.cpp:20–27, 126–176` | Continuous normalised thresholds; ordering repair can leave non-monotonic values. |
| Stochastic models + erroneously highPass | I153 · seed | QSpinBox (`src/gui/main_window.cpp:2467`) | 0 … 2,147,483,647 | integer 1 | JSON uint64 → UI double/int → engine uint64 | `src/gui/main_window.cpp:2467–2477`; `src/core/stack.cpp:52–54` | Integer identity, but UI cannot represent backend uint64; double path also loses integers above2^53. |
| Seed-bearing UI layers | I154 · Randomise seed | button (`src/gui/main_window.cpp:2471`) | 1 … 2,147,483,646 | one new integer | int / uint64 | `src/gui/main_window.cpp:2471–2477` | Action; highPass ignores it. |
| ALL sliderRow controls | I155 · Reset / double-click reset | button / slider double-click | per-control default | one committed default | same as control | `src/gui/style_kit.cpp:240–247` | Discrete action; range/rounding applies to default too. |
| Base | I156 · brightness | slider + numeric field (`src/gui/main_window.cpp:2595`) | -1 … 1 | 2 dp; field 0.01; slider 0.002 before field rounding | JSON number → float | `src/core/base_adjust.cpp:54–55, 87–90, 192–193, 211–217` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| Base | I157 · contrast | slider + numeric field (`src/gui/main_window.cpp:2597`) | -1 … 1 | 2 dp; field 0.01; slider 0.002 before field rounding | JSON number → float | `src/core/base_adjust.cpp:56, 91–94, 194, 218–221` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| Base | I158 · highlights | slider + numeric field (`src/gui/main_window.cpp:2599`) | -1 … 1 | 2 dp; field 0.01; slider 0.002 before field rounding | JSON number → float | `src/core/base_adjust.cpp:63–64, 95–103, 197–198, 222–230` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| Base | I159 · shadows | slider + numeric field (`src/gui/main_window.cpp:2602`) | -1 … 1 | 2 dp; field 0.01; slider 0.002 before field rounding | JSON number → float | `src/core/base_adjust.cpp:63–64, 95–103, 197–198, 222–230` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| Base | I160 · clarity.amount | slider + numeric field (`src/gui/main_window.cpp:2607`) | -1 … 1 | 2 dp; field 0.01; slider 0.002 before field rounding | JSON number → float | `src/grain/clarity.cpp:17–60` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| Base | I161 · whiteBalance.temp | slider + numeric field (`src/gui/main_window.cpp:2723`) | -1 … 1 | 2 dp; field 0.01; slider 0.002 before field rounding | JSON number → float | `src/core/base_adjust.cpp:40–50, 130–137, 180–190, 264–270` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| Base | I162 · whiteBalance.tint | slider + numeric field (`src/gui/main_window.cpp:2726`) | -1 … 1 | 2 dp; field 0.01; slider 0.002 before field rounding | JSON number → float | `src/core/base_adjust.cpp:40–50, 130–137, 180–190, 264–270` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| Base | I163 · saturation | slider + numeric field (`src/gui/main_window.cpp:2729`) | -1 … 1 | 2 dp; field 0.01; slider 0.002 before field rounding | JSON number → float | `src/core/base_adjust.cpp:57–58, 159–167, 195–196, 302–310` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| Base | I164 · vibrancy | slider + numeric field (`src/gui/main_window.cpp:2731`) | -1 … 1 | 2 dp; field 0.01; slider 0.002 before field rounding | JSON number → float | `src/core/base_adjust.cpp:57–58, 159–167, 195–196, 302–310` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| Base | I165 · gamma | slider + numeric field (`src/gui/main_window.cpp:2616`) | 0.2 … 3 | 2 dp; field 0.01; slider 0.0028 before field rounding | JSON number → float | `src/core/base_adjust.cpp:53, 85, 191, 212` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| Base | I166 · hdr.highlight | slider + numeric field (`src/gui/main_window.cpp:2618`) | 0 … 1 | 2 dp; field 0.01; slider 0.001 before field rounding | JSON number → float | `src/core/base_adjust.cpp:127–220` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| Base | I167 · hdr.shadow | slider + numeric field (`src/gui/main_window.cpp:2621`) | 0 … 1 | 2 dp; field 0.01; slider 0.001 before field rounding | JSON number → float | `src/core/base_adjust.cpp:127–220` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| Base | I168 · hdr.white | slider + numeric field (`src/gui/main_window.cpp:2624`) | -1 … 1 | 2 dp; field 0.01; slider 0.002 before field rounding | JSON number → float | `src/core/base_adjust.cpp:127–220` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| Base | I169 · hdr.black | slider + numeric field (`src/gui/main_window.cpp:2627`) | -1 … 1 | 2 dp; field 0.01; slider 0.002 before field rounding | JSON number → float | `src/core/base_adjust.cpp:127–220` | Continuous float parameter; no whole-step coercion here. Finite raster/quantisation may leave adjacent settings equal. |
| Base / RAW only | I170 · highlight recovery | combo (`src/gui/main_window.cpp:2570`) | Clip(0); Blend(2); Rebuild(3) | one option | QSettings int → global RawDevelopOptions | `src/gui/main_window.cpp:2580–2585`; `src/io/raw_io.cpp:44–60` | Discrete choice. |
| Base levels | I171 · RGB.inBlack | numeric field + graph handle | 0 … 255 | 0 dp / 1 step | widget double → JSON → engine float | `src/gui/levels_widget.cpp:59–80, 138–155, 245–277`; `src/core/base_adjust.cpp:10–16, 275–280` | Text step1/255; graph stores finer normalised values. Editing another field rounds this one to1/255. |
| Base levels | I172 · RGB.inWhite | numeric field + graph handle | 0 … 255 | 0 dp / 1 step | widget double → JSON → engine float | `src/gui/levels_widget.cpp:59–80, 138–155, 245–277`; `src/core/base_adjust.cpp:10–16, 275–280` | Text step1/255; graph stores finer normalised values. Editing another field rounds this one to1/255. |
| Base levels | I173 · RGB.outBlack | numeric field + graph handle | 0 … 255 | 0 dp / 1 step | widget double → JSON → engine float | `src/gui/levels_widget.cpp:59–80, 138–155, 245–277`; `src/core/base_adjust.cpp:10–16, 275–280` | Text step1/255; graph stores finer normalised values. Editing another field rounds this one to1/255. |
| Base levels | I174 · RGB.outWhite | numeric field + graph handle | 0 … 255 | 0 dp / 1 step | widget double → JSON → engine float | `src/gui/levels_widget.cpp:59–80, 138–155, 245–277`; `src/core/base_adjust.cpp:10–16, 275–280` | Text step1/255; graph stores finer normalised values. Editing another field rounds this one to1/255. |
| Base levels | I175 · RGB.gamma | numeric field + graph handle | 0.10 … 5.00 | 2 dp / .05 step | widget double → JSON → engine float | `src/gui/levels_widget.cpp:59–80, 138–155, 245–277`; `src/core/base_adjust.cpp:10–16, 275–280` | Gamma continuous, but editing any field also round-trips the other four fields. |
| Base levels | I176 · Red.inBlack | numeric field + graph handle | 0 … 255 | 0 dp / 1 step | widget double → JSON → engine float | `src/gui/levels_widget.cpp:59–80, 138–155, 245–277`; `src/core/base_adjust.cpp:10–16, 275–280` | Text step1/255; graph stores finer normalised values. Editing another field rounds this one to1/255. |
| Base levels | I177 · Red.inWhite | numeric field + graph handle | 0 … 255 | 0 dp / 1 step | widget double → JSON → engine float | `src/gui/levels_widget.cpp:59–80, 138–155, 245–277`; `src/core/base_adjust.cpp:10–16, 275–280` | Text step1/255; graph stores finer normalised values. Editing another field rounds this one to1/255. |
| Base levels | I178 · Red.outBlack | numeric field + graph handle | 0 … 255 | 0 dp / 1 step | widget double → JSON → engine float | `src/gui/levels_widget.cpp:59–80, 138–155, 245–277`; `src/core/base_adjust.cpp:10–16, 275–280` | Text step1/255; graph stores finer normalised values. Editing another field rounds this one to1/255. |
| Base levels | I179 · Red.outWhite | numeric field + graph handle | 0 … 255 | 0 dp / 1 step | widget double → JSON → engine float | `src/gui/levels_widget.cpp:59–80, 138–155, 245–277`; `src/core/base_adjust.cpp:10–16, 275–280` | Text step1/255; graph stores finer normalised values. Editing another field rounds this one to1/255. |
| Base levels | I180 · Red.gamma | numeric field + graph handle | 0.10 … 5.00 | 2 dp / .05 step | widget double → JSON → engine float | `src/gui/levels_widget.cpp:59–80, 138–155, 245–277`; `src/core/base_adjust.cpp:10–16, 275–280` | Gamma continuous, but editing any field also round-trips the other four fields. |
| Base levels | I181 · Green.inBlack | numeric field + graph handle | 0 … 255 | 0 dp / 1 step | widget double → JSON → engine float | `src/gui/levels_widget.cpp:59–80, 138–155, 245–277`; `src/core/base_adjust.cpp:10–16, 275–280` | Text step1/255; graph stores finer normalised values. Editing another field rounds this one to1/255. |
| Base levels | I182 · Green.inWhite | numeric field + graph handle | 0 … 255 | 0 dp / 1 step | widget double → JSON → engine float | `src/gui/levels_widget.cpp:59–80, 138–155, 245–277`; `src/core/base_adjust.cpp:10–16, 275–280` | Text step1/255; graph stores finer normalised values. Editing another field rounds this one to1/255. |
| Base levels | I183 · Green.outBlack | numeric field + graph handle | 0 … 255 | 0 dp / 1 step | widget double → JSON → engine float | `src/gui/levels_widget.cpp:59–80, 138–155, 245–277`; `src/core/base_adjust.cpp:10–16, 275–280` | Text step1/255; graph stores finer normalised values. Editing another field rounds this one to1/255. |
| Base levels | I184 · Green.outWhite | numeric field + graph handle | 0 … 255 | 0 dp / 1 step | widget double → JSON → engine float | `src/gui/levels_widget.cpp:59–80, 138–155, 245–277`; `src/core/base_adjust.cpp:10–16, 275–280` | Text step1/255; graph stores finer normalised values. Editing another field rounds this one to1/255. |
| Base levels | I185 · Green.gamma | numeric field + graph handle | 0.10 … 5.00 | 2 dp / .05 step | widget double → JSON → engine float | `src/gui/levels_widget.cpp:59–80, 138–155, 245–277`; `src/core/base_adjust.cpp:10–16, 275–280` | Gamma continuous, but editing any field also round-trips the other four fields. |
| Base levels | I186 · Blue.inBlack | numeric field + graph handle | 0 … 255 | 0 dp / 1 step | widget double → JSON → engine float | `src/gui/levels_widget.cpp:59–80, 138–155, 245–277`; `src/core/base_adjust.cpp:10–16, 275–280` | Text step1/255; graph stores finer normalised values. Editing another field rounds this one to1/255. |
| Base levels | I187 · Blue.inWhite | numeric field + graph handle | 0 … 255 | 0 dp / 1 step | widget double → JSON → engine float | `src/gui/levels_widget.cpp:59–80, 138–155, 245–277`; `src/core/base_adjust.cpp:10–16, 275–280` | Text step1/255; graph stores finer normalised values. Editing another field rounds this one to1/255. |
| Base levels | I188 · Blue.outBlack | numeric field + graph handle | 0 … 255 | 0 dp / 1 step | widget double → JSON → engine float | `src/gui/levels_widget.cpp:59–80, 138–155, 245–277`; `src/core/base_adjust.cpp:10–16, 275–280` | Text step1/255; graph stores finer normalised values. Editing another field rounds this one to1/255. |
| Base levels | I189 · Blue.outWhite | numeric field + graph handle | 0 … 255 | 0 dp / 1 step | widget double → JSON → engine float | `src/gui/levels_widget.cpp:59–80, 138–155, 245–277`; `src/core/base_adjust.cpp:10–16, 275–280` | Text step1/255; graph stores finer normalised values. Editing another field rounds this one to1/255. |
| Base levels | I190 · Blue.gamma | numeric field + graph handle | 0.10 … 5.00 | 2 dp / .05 step | widget double → JSON → engine float | `src/gui/levels_widget.cpp:59–80, 138–155, 245–277`; `src/core/base_adjust.cpp:10–16, 275–280` | Gamma continuous, but editing any field also round-trips the other four fields. |
| Base levels | I191 · channel tab | combo (`src/gui/main_window.cpp:2635`) | RGB; Red; Green; Blue | one option | int UI only | `src/gui/levels_widget.cpp:47–56` | Discrete choice. |
| Base curves | I192 · RGB control points (x,y) | 2D curve editor | [0,1] × [0,1] | pointer resolution; no numeric decimal display | QPointF doubles → JSON → Curve float | `src/gui/curve_widget.cpp:63–68, 192–224`; `src/core/curve.cpp:8–50` | Continuous knot geometry; engine deduplicates x, widget permits unsafe close/duplicate neighbours. |
| Base curves | I193 · Luma control points (x,y) | 2D curve editor | [0,1] × [0,1] | pointer resolution; no numeric decimal display | QPointF doubles → JSON → Curve float | `src/gui/curve_widget.cpp:63–68, 192–224`; `src/core/curve.cpp:8–50` | Continuous knot geometry; engine deduplicates x, widget permits unsafe close/duplicate neighbours. |
| Base curves | I194 · Red control points (x,y) | 2D curve editor | [0,1] × [0,1] | pointer resolution; no numeric decimal display | QPointF doubles → JSON → Curve float | `src/gui/curve_widget.cpp:63–68, 192–224`; `src/core/curve.cpp:8–50` | Continuous knot geometry; engine deduplicates x, widget permits unsafe close/duplicate neighbours. |
| Base curves | I195 · Green control points (x,y) | 2D curve editor | [0,1] × [0,1] | pointer resolution; no numeric decimal display | QPointF doubles → JSON → Curve float | `src/gui/curve_widget.cpp:63–68, 192–224`; `src/core/curve.cpp:8–50` | Continuous knot geometry; engine deduplicates x, widget permits unsafe close/duplicate neighbours. |
| Base curves | I196 · Blue control points (x,y) | 2D curve editor | [0,1] × [0,1] | pointer resolution; no numeric decimal display | QPointF doubles → JSON → Curve float | `src/gui/curve_widget.cpp:63–68, 192–224`; `src/core/curve.cpp:8–50` | Continuous knot geometry; engine deduplicates x, widget permits unsafe close/duplicate neighbours. |
| Base curves | I197 · channel tab | combo (`src/gui/main_window.cpp:2690`) | RGB; Luma; Red; Green; Blue | one option | int UI only | `src/gui/curve_widget.cpp:43–60` | Discrete choice. |
| Base curves | I198 · Insert / delete point | click / context or gesture | variable knot count | integer count | vector of points | `src/gui/curve_widget.cpp:180–241` | Discrete edit; near-duplicate x can make drag clamp bounds invalid. |
| Shared colour picker | I199 · R | QSpinBox | 0 … 255 | integer1 | int → QColor → float RGB | `src/gui/color_picker.cpp:131–134, 175–185` | 1/255 RGB; changing one RGB spin reconstitutes RGB from all three integers. |
| Shared colour picker | I200 · G | QSpinBox | 0 … 255 | integer1 | int → QColor → float RGB | `src/gui/color_picker.cpp:131–134, 175–185` | 1/255 RGB; changing one RGB spin reconstitutes RGB from all three integers. |
| Shared colour picker | I201 · B | QSpinBox | 0 … 255 | integer1 | int → QColor → float RGB | `src/gui/color_picker.cpp:131–134, 175–185` | 1/255 RGB; changing one RGB spin reconstitutes RGB from all three integers. |
| Shared colour picker | I202 · Hex RGB | text field | 6 hex digits, optional # | 8-bit/channel | QString → QColor | `src/gui/color_picker.cpp:135–136, 186–195` | Exact 24-bit RGB; invalid text currently leaves previous colour active. |
| Shared colour picker | I203 · Hue | pointer bar | 0 … 1 turn | pointer coordinate resolution | float | `src/gui/color_picker.cpp:81–117, 172–174` | Continuous normalised hue; RGB text display is rounded. |
| Shared colour picker | I204 · Saturation/value | 2D pointer field | [0,1]² | pointer coordinate resolution | float[2] | `src/gui/color_picker.cpp:16–79, 169–171` | Continuous HSV; backing precision can exceed RGB/hex display. |
| Shared colour picker | I205 · Accept / Cancel | dialog buttons | accept current colour / no change | action | dialog result | `src/gui/color_picker.cpp:214–225` | Colour commits once only on Accept; Cancel is not an undo gap. |
| Application | I206 · Open Image / drop / Open Recent | file choice | supported image path | action / UI state | varies | `src/gui/main_window.cpp:800–917` | Not a scalar generator parameter; layout/zoom choices do not belong in document undo. |
| Application | I207 · Load Preset | file choice | JSON preset path | action / UI state | varies | `src/gui/main_window.cpp:1316–1378` | Not a scalar generator parameter; layout/zoom choices do not belong in document undo. |
| Application | I208 · Save Preset | file choice | JSON destination | action / UI state | varies | `src/gui/main_window.cpp:1295–1306` | Not a scalar generator parameter; layout/zoom choices do not belong in document undo. |
| Application | I209 · Open Test Target | menu | 1600×1200;6000×4200;8500×5950;12000×8400 | action / UI state | varies | `src/gui/main_window.cpp:660–672, 920–977` | Not a scalar generator parameter; layout/zoom choices do not belong in document undo. |
| Application | I210 · Add layer | menu | 19 model types | action / UI state | varies | `src/gui/main_window.cpp:359–415, 1380–1496` | Not a scalar generator parameter; layout/zoom choices do not belong in document undo. |
| Application | I211 · Select layer | flow click | one layer index | action / UI state | varies | `src/gui/main_window.cpp:450–454` | Not a scalar generator parameter; layout/zoom choices do not belong in document undo. |
| Application | I212 · Enable layer | flow toggle | off/on | action / UI state | varies | `src/gui/main_window.cpp:466–473` | Not a scalar generator parameter; layout/zoom choices do not belong in document undo. |
| Application | I213 · Reorder layer | flow drag | stack positions | action / UI state | varies | `src/gui/main_window.cpp:455–464` | Not a scalar generator parameter; layout/zoom choices do not belong in document undo. |
| Application | I214 · Duplicate / duplicate with new seed | context actions | selected layer | action / UI state | varies | `src/gui/main_window.cpp:479–498` | Not a scalar generator parameter; layout/zoom choices do not belong in document undo. |
| Application | I215 · Remove layer | context / Delete | selected layer | action / UI state | varies | `src/gui/flow_diagram.cpp:564–571` | Not a scalar generator parameter; layout/zoom choices do not belong in document undo. |
| Application | I216 · Lock render / unlock | flow/context | prefix bake cache | action / UI state | varies | `src/gui/main_window.cpp:1118–1264` | Not a scalar generator parameter; layout/zoom choices do not belong in document undo. |
| Application | I217 · Reset Base | button | empty base; lookVersion2 | action / UI state | varies | `src/gui/main_window.cpp:583–588` | Not a scalar generator parameter; layout/zoom choices do not belong in document undo. |
| Application | I218 · Undo / Redo | menu / shortcuts | history entries, limit200 | action / UI state | varies | `src/gui/main_window.cpp:67–136, 768–781` | Not a scalar generator parameter; layout/zoom choices do not belong in document undo. |
| Application | I219 · Preview enabled | toolbar / Space | off/on | action / UI state | varies | `src/gui/main_window.cpp:643–652` | Not a scalar generator parameter; layout/zoom choices do not belong in document undo. |
| Application | I220 · Zoom / Fit / 100% | menu / wheel / zoom pill | fit; fixed percent; pointer zoom | action / UI state | varies | `src/gui/viewport.cpp:24–95, 102–146, 245–325` | Not a scalar generator parameter; layout/zoom choices do not belong in document undo. |
| Application | I221 · Pan | pointer drag | image view coordinates | action / UI state | varies | `src/gui/viewport.cpp:270–301` | Not a scalar generator parameter; layout/zoom choices do not belong in document undo. |
| Application | I222 · Panel collapse / reorder / move column | header/context | layout state | action / UI state | varies | `src/gui/panel_stack.cpp:53–70, 118–173, 329–345, 389–505` | Not a scalar generator parameter; layout/zoom choices do not belong in document undo. |
| Application | I223 · Calm / saved default / factory layout | menu | layout presets | action / UI state | varies | `src/gui/main_window.cpp:529–540, 2744–2827` | Not a scalar generator parameter; layout/zoom choices do not belong in document undo. |
| Application | I224 · Column widths | splitter handles | minimum300 px per control column | action / UI state | varies | `src/gui/main_window.cpp:550–565` | Not a scalar generator parameter; layout/zoom choices do not belong in document undo. |
| Application | I225 · Histogram channel | tabs | RGB/R/G/B | action / UI state | varies | `src/gui/histogram_panel.cpp:40–55` | Not a scalar generator parameter; layout/zoom choices do not belong in document undo. |
| Application | I226 · Export / Send to LRE | toolbar/menu | render current snapshot | action / UI state | varies | `src/gui/main_window.cpp:3121–3390, 3436–3524` | Not a scalar generator parameter; layout/zoom choices do not belong in document undo. |
| Export | I227 · Filename pattern | text | tokens and literal text | text | QString | `src/gui/main_window.cpp:3170–3199, 3397–3432` | Template expansion, not a grain seed. |
| Export | I228 · Destination / browse | path text + file dialog | PNG/TIFF; not source canonical path | text | QString | `src/gui/main_window.cpp:3175–3203, 3249–3272` | Path validation exists in GUI; CLI lacks equivalent protection. |
| Export | I229 · Bit depth | combo | 16 / 8 | integer choice | int | `src/gui/main_window.cpp:3206–3207; src/io/tiff_io.cpp:137–158` | Final UNORM16 or UNORM8 quantisation. |
| Export | I230 · DPI | QSpinBox | 0 … 1200 | integer1 | int → float | `src/gui/main_window.cpp:3208–3211; src/io/tiff_io.cpp:117–120` | Metadata, not pixel geometry. |
| Export | I231 · TIFF compression | combo | ZIP / LZW / none | enum | string | `src/gui/main_window.cpp:3212–3213; src/io/tiff_io.cpp:122–128` | Lossless container coding; not raster precision. |
| Export | I232 · Export grain plate | checkbox | off/on | boolean | bool | `src/gui/main_window.cpp:3214, 3335–3346` | Extra output; separate renderer currently ignores chained inputs. |
| Export | I233 · Open after export | checkbox | off/on | boolean | QSettings bool | `src/gui/main_window.cpp:3216–3219, 3370–3387` | Preference, not document undo. |
| Export | I234 · Output colour | combo | RGB / grayscale | enum | bool | `src/gui/main_window.cpp:3220–3223; src/io/image_io.cpp:28–43` | Grayscale wrapper skipped for already-mono input. |
| Export | I235 · Gray gamma | combo | 2.2 / 1.8 / linear | enum of float | float | `src/gui/main_window.cpp:3224–3229; src/screen/gray_space.cpp:23–78` | ICC transfer choice; alpha handling requires explicit policy. |
| graingen CLI | I236 · command | command-line input | apply / plate / demo | text parse | int / int64 / float / string | `src/cli/main.cpp:194–199` | Dispatch; help advertises only three legacy model families. |
| graingen CLI | I237 · --input/--output/--preset/--grain-plate | command-line input | paths | text parse | int / int64 / float / string | `src/cli/main.cpp:71–76` | CLI currently permits input/output aliases and output/plate collisions. |
| graingen CLI | I238 · --bit-depth | command-line input | advertised8 or16; parser accepts any stoi integer | text parse | int / int64 / float / string | `src/cli/main.cpp:74–79` | Invalid values reach writer buffer sizing. |
| graingen CLI | I239 · --dpi | command-line input | any stof float | text parse | int / int64 / float / string | `src/cli/main.cpp:75–80` | Metadata; no finite/range check. |
| graingen CLI | I240 · --compression | command-line input | none/lzw/zip advertised; arbitrary string accepted | text parse | int / int64 / float / string | `src/cli/main.cpp:76–81` | Fallback/enum validation missing. |
| graingen CLI | I241 · --opacity-scale | command-line input | any stof float | text parse | int / int64 / float / string | `src/cli/main.cpp:77–82` | Float multiplier, no finite/range validation. |
| graingen CLI | I242 · --tile | command-line input | any stoi integer, default512 | text parse | int / int64 / float / string | `src/cli/main.cpp:79–84` | Integer work partition; >1024 can invert std::clamp bounds. |
| graingen CLI | I243 · --threads | command-line input | any stoi integer, default0 auto | text parse | int / int64 / float / string | `src/cli/main.cpp:80–85` | Integer worker count. |
| graingen CLI | I244 · --raw-highlight | command-line input | clip/blend/rebuild; typo falls through to blend | text parse | int / int64 / float / string | `src/cli/main.cpp:81–86` | Discrete decoder option, global mutable storage. |
| graingen CLI | I245 · --gray | command-line input | boolean switch | text parse | int / int64 / float / string | `src/cli/main.cpp:82–87` | Grayscale output policy. |
| graingen CLI | I246 · --gray-gamma | command-line input | any stof float, default2.2 | text parse | int / int64 / float / string | `src/cli/main.cpp:83–88` | No finite/positive validation. |
| graingen CLI | I247 · --width/--height | command-line input | any stoll integer, nonpositive uses defaults | text parse | int / int64 / float / string | `src/cli/main.cpp:84–89` | Int64 dimensions; multiplication not checked. |


## Section 3 — Ordered standalone tasks

The index distinguishes architectural rewrites from repairs. CONFIRMED describes the source evidence or an explicitly requested missing contract; it is not a claim that a proposed patch has been tested. No SUSPECTED task is assigned. Overlapping file lists are repeated in each individual task.

| Task | Classification | Title | Dependencies |
|---|---|---|---|
| 1 | CONFIRMED · REPAIR | Retain the existing harness and add a source-only regression ledger | none |
| 2 | CONFIRMED · REPAIR | Validate numeric options and allocation arithmetic before opening outputs | 1 |
| 3 | CONFIRMED · REPAIR | Propagate worker exceptions and join partially created pools | 1 |
| 4 | CONFIRMED · REWRITE | Create canonical preset validation without constructing render models | 1 |
| 5 | CONFIRMED · REPAIR | Enforce paired bounds and active-mode parameter domains | 4, 2 |
| 6 | CONFIRMED · REPAIR | Keep Ink Stipple noiseAmount in its documented zero-to-two scale | 4 |
| 7 | CONFIRMED · REPAIR | Make ICC interpretation explicit for RGB and grayscale | 2, 1 |
| 8 | CONFIRMED · REPAIR | Bypass colour conversion for a genuinely unchanged source export | 7, 2 |
| 9 | CONFIRMED · REWRITE | Extract the existing working-space checkpoint rule without changing it | 7 |
| 10 | CONFIRMED · REWRITE | Represent original and composite inputs as separate stage-plan dependencies | 4, 9 |
| 11 | CONFIRMED · REWRITE | Add a bounded disk-backed raster store with checked region reads | 2, 1 |
| 12 | CONFIRMED · REWRITE | Execute stage plans with separate context and bounded scratch storage | 10, 11, 3, 9 |
| 13 | CONFIRMED · REPAIR | Remove silent halo clipping and preflight every model window | 12, 2 |
| 14 | CONFIRMED · REPAIR | Keep each convolution kernel independent of other layers margins | 13 |
| 15 | CONFIRMED · REPAIR | Bound Physical Grain sampling and round coordinates globally | 13 |
| 16 | CONFIRMED · REWRITE | Extract Voronoi cell-state iteration without changing its arithmetic | 1, 5 |
| 17 | CONFIRMED · REWRITE | Store Voronoi generations in bounded global cell pages | 11, 16, 2 |
| 18 | CONFIRMED · REWRITE | Solve Voronoi globally once and rasterise independent output tiles | 16, 17, 12, 13 |
| 19 | CONFIRMED · REWRITE | Replace resident source pixels with an immutable bounded document snapshot | 11, 2, 7 |
| 20 | CONFIRMED · REPAIR | Pass immutable RAW options to each reader instead of mutable globals | 19 |
| 21 | CONFIRMED · REWRITE | Route exact preview and histograms through the export colour and stage path | 19, 12, 9, 7, 18 |
| 22 | CONFIRMED · REPAIR | Invalidate and gate every preview result by immutable document and edit identity | 19 |
| 23 | CONFIRMED · REPAIR | Make GUI render-job completion exception-safe | 3, 22 |
| 24 | CONFIRMED · REPAIR | Make locked bakes immutable and bind them to their source snapshot | 19, 22, 12, 23 |
| 25 | CONFIRMED · REPAIR | Use one ceiling-division geometry contract for draft edge pixels | 2 |
| 26 | CONFIRMED · REPAIR | Render grain plates through the same input-routing stage planner | 12, 18 |
| 27 | CONFIRMED · REPAIR | Apply Invert to supported single-channel images | 12 |
| 28 | CONFIRMED · REPAIR | Configure PNG transforms once and reject unsupported interlace explicitly | 2, 7 |
| 29 | CONFIRMED · REPAIR | Respect TIFF alpha association and channel metadata | 2 |
| 30 | CONFIRMED · REPAIR | Reject unhandled orientation rather than silently reinterpret image coordinates | 2 |
| 31 | CONFIRMED · REPAIR | Check final writer errors before committing staged exports | 2, 3 |
| 32 | CONFIRMED · REPAIR | Apply requested grayscale gamma to mono input and prohibit silent alpha loss | 7, 2 |
| 33 | CONFIRMED · REPAIR | Stage CLI exports and reject source or companion-output aliases | 2, 31 |
| 34 | CONFIRMED · REPAIR | Give each LRE handoff its own completed immutable artifact | 19, 31, 22 |
| 35 | CONFIRMED · REPAIR | Guard spectral plan and scratch allocation failures | 3, 2 |
| 36 | CONFIRMED · REPAIR | Adopt canonical presets transactionally in the GUI | 4, 5, 6 |
| 37 | CONFIRMED · REPAIR | Declare typed parameter descriptors instead of inferring precision from widget decimals | 4, 36 |
| 38 | CONFIRMED · REPAIR | Implement drift-free numeric parsing, snapping and modifier arithmetic | 37 |
| 39 | CONFIRMED · REPAIR | Implement the shared slider and numeric field interaction contract | 38 |
| 40 | CONFIRMED · REPAIR | Coalesce keyboard nudges and slider gestures into one undo edit | 39, 36 |
| 41 | CONFIRMED · REPAIR | Migrate all field-noise and crystal controls to the shared component | 40, 37 |
| 42 | CONFIRMED · REPAIR | Migrate all discrete-mark and stipple controls without adding new geometry | 41 |
| 43 | CONFIRMED · REPAIR | Remove accidental motion-radius truncation and expose effective window bounds | 37, 14 |
| 44 | CONFIRMED · REPAIR | Migrate effect, base and common layer controls and close the call-site checklist | 42, 43 |
| 45 | CONFIRMED · REPAIR | Represent the complete unsigned seed without double or int narrowing | 4, 40 |
| 46 | CONFIRMED · REPAIR | Preserve unedited Levels values and keep endpoint bounds valid | 38, 40, 36 |
| 47 | CONFIRMED · REPAIR | Prevent duplicate curve knots and invalid drag intervals | 4, 40 |
| 48 | CONFIRMED · REPAIR | Repair Blend If ordering in both drag directions | 40, 4 |
| 49 | CONFIRMED · REPAIR | Reject invalid colour text and preserve unedited RGB components | 38, 40 |
| 50 | CONFIRMED · REWRITE | Move expensive model construction behind validated edit coalescing | 36, 22, 23, 44 |
| 51 | CONFIRMED · REWRITE | Make RAW development options an undoable document edit | 20, 19, 22, 36 |
| 52 | CONFIRMED · REPAIR | Close the source-only regression matrix without asserting unrun success | 1–51 (all preceding work) |


# TASK 1: Retain the existing harness and add a source-only regression ledger

Depends on: none

Confidence: **CONFIRMED**

Scope: **REPAIR — verification infrastructure**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `CMakeLists.txt` — snapshot lines 249–252, 271–277
- `tests/grain_tests.cpp`
- `tests/grain_ui_tests.cpp` — snapshot lines 154–173
- `tools/audit_static.py (new)`
- `docs/audit/verification.md (new)`

**Shared-file coordination:** `CMakeLists.txt` also appears in Tasks 4, 5, 6, 9, 10, 11, 16, 17, 18, 33, 37, 38, 39, 45, 50; `tests/grain_tests.cpp` also appears in Tasks 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 25, 26, 27, 28, 29, 30, 31, 32, 33, 35, 37, 38, 43, 52; `tests/grain_ui_tests.cpp` also appears in Tasks 22, 23, 24, 34, 36, 39, 40, 41, 42, 44, 45, 46, 47, 48, 49, 50, 51, 52; `tools/audit_static.py` also appears in Tasks 44, 52; `docs/audit/verification.md` also appears in Tasks 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

## Context

The project already defines grain_tests and offscreen grain_ui_tests. Do not create a competing test framework or claim the existing tests passed. The supplied worktree is dirty; build and dist contain different binaries. This task only establishes repeatable source checks and a ledger for later isolated assertions.

## Evidence

`CMakeLists.txt:249–252`
```cpp
249: enable_testing()
250: add_executable(grain_tests tests/grain_tests.cpp)
251: target_link_libraries(grain_tests PRIVATE graincore)
252: add_test(NAME grain_tests COMMAND grain_tests)
```

`CMakeLists.txt:271–277`
```cpp
271: if(TARGET GrainStudio)
272:   get_target_property(GRAIN_UI_SOURCES GrainStudio SOURCES)
273:   list(REMOVE_ITEM GRAIN_UI_SOURCES src/gui/app_main.cpp ${GRAINSTUDIO_ICON})
274:   add_executable(grain_ui_tests tests/grain_ui_tests.cpp ${GRAIN_UI_SOURCES})
275:   target_link_libraries(grain_ui_tests PRIVATE graincore Qt6::Widgets)
276:   add_test(NAME grain_ui_tests COMMAND grain_ui_tests)
277:   set_tests_properties(grain_ui_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
```

`tests/grain_ui_tests.cpp:154–173`
```cpp
154:         // Drive the actual slider callback through many values in one mouse
155:         // gesture: one Undo must return all the way to the original value.
156:         const auto beforeDrag = Access::state(window);
157:         const int count = history->count();
158:         QMouseEvent press(QEvent::MouseButtonPress, QPointF(1, 1), QPointF(1, 1),
159:                           Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
160:         QApplication::sendEvent(&window, &press);
161:         auto* slider = Access::slider(window);
162:         check(slider, "layer has a slider");
163:         const int value = slider->value();
164:         for (int i = 1; i <= 6; ++i) slider->setValue(value + i);
165:         QMouseEvent release(QEvent::MouseButtonRelease, QPointF(1, 1), QPointF(1, 1),
166:                             Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
167:         QApplication::sendEvent(&window, &release);
168:         check(history->count() == count + 1, "one drag is one undo command");
169:         const auto afterDrag = Access::state(window);
170:         history->undo();
171:         check(Access::state(window) == beforeDrag, "undo whole slider gesture");
172:         history->redo();
173:         check(Access::state(window) == afterDrag, "redo whole slider gesture");
```

## Expected vs actual

**Expected:** Every change has an auditable source check and an explicit NOT RUN entry for unavailable compiled tests.

**Actual, per source:** A harness exists, but the supplied task environment cannot build or launch it; its presence is not execution evidence.

## Change

Add a stdlib-only Python script with --repo and --check options. Record source hashes separately from a source-shape check report. Add a verification ledger with columns task, source check, unit assertion added, execution status, owner-only check. Preserve all existing CMake targets. Register future pure helper tests inside the existing grain_tests target, or a narrowly dependency-free target only when needed; do not remove Qt tests. Label all added C++ assertions NOT RUN unless a real test execution becomes available. Keep all product source unchanged.

## Acceptance

python3 tools/audit_static.py --repo . --check must inspect text/JSON only, never execute a binary or invoke a build. It must exit nonzero on missing source files or malformed checked-in fixtures. verification.md must distinguish source review from execution. git diff --check must be clean. No test result may be inferred from strings printed by existing test source.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: later core tests extend the existing suite. The Python check is deliberately a static check, not a substitute for C++ behavior tests.

## Risk

A superficial grep can create false confidence. Each ledger item must state precisely what its source check does NOT prove.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 2: Validate numeric options and allocation arithmetic before opening outputs

Depends on: 1

Confidence: **CONFIRMED**

Scope: **REPAIR — safety boundary**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/core/pipeline.cpp` — snapshot lines 457–461
- `src/core/pipeline.h`
- `src/io/image_io.cpp`
- `src/io/image_io.h`
- `src/cli/main.cpp` — snapshot lines 74–85
- `src/core/resource_limits.h (new)`
- `tests/grain_tests.cpp`

**Shared-file coordination:** `src/core/pipeline.cpp` also appears in Tasks 3, 8, 9, 10, 12, 13, 18, 21, 26, 27; `src/core/pipeline.h` also appears in Tasks 10, 12, 13, 21; `src/io/image_io.cpp` also appears in Tasks 20, 32; `src/io/image_io.h` also appears in Tasks 11, 19, 20, 29, 30; `src/cli/main.cpp` also appears in Tasks 20, 26, 33; `src/core/resource_limits.h` also appears in Tasks 13; `tests/grain_tests.cpp` also appears in Tasks 1, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 25, 26, 27, 28, 29, 30, 31, 32, 33, 35, 37, 38, 43, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I227, I228, I229, I230, I231, I232, I233, I234, I235, I236, I237, I238, I239, I240, I241, I242, I243, I244, I245, I246, I247. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

CLI integer/float parsers accept values without semantic validation. TIFF row allocation uses bitDepth/8, but the non-8-bit write branch writes uint16. Pipeline clamp bounds are inverted when requested tileSize exceeds1024. A forty-thousand-pixel edge is valid; a full square must be budgeted, not multiplied in int.

## Evidence

`src/cli/main.cpp:74–85`
```cpp
74:         else if (k == "--bit-depth") a.bitDepth = std::stoi(need(k.c_str()));
75:         else if (k == "--dpi") a.dpi = std::stof(need(k.c_str()));
76:         else if (k == "--compression") a.compression = need(k.c_str());
77:         else if (k == "--opacity-scale") a.opacityScale = std::stof(need(k.c_str()));
78:         else if (k == "--grain-plate") a.grainPlate = need(k.c_str());
79:         else if (k == "--tile") a.tile = std::stoi(need(k.c_str()));
80:         else if (k == "--threads") a.threads = std::stoi(need(k.c_str()));
81:         else if (k == "--raw-highlight") a.rawHighlight = need(k.c_str());
82:         else if (k == "--gray" || k == "--grayscale") a.gray = true;
83:         else if (k == "--gray-gamma") a.grayGamma = std::stof(need(k.c_str()));
84:         else if (k == "--width") a.width = std::stoll(need(k.c_str()));
85:         else if (k == "--height") a.height = std::stoll(need(k.c_str()));
```

`src/io/tiff_io.cpp:130–151`
```cpp
130:         if (!opt.icc.empty())
131:             TIFFSetField(tif_, TIFFTAG_ICCPROFILE,
132:                          static_cast<uint32_t>(opt.icc.size()), opt.icc.data());
133:         TIFFSetField(tif_, TIFFTAG_SOFTWARE, "GrainTextureGenerator 0.1");
134:         scanline_.resize(static_cast<size_t>(width_) * channels * (bitDepth_ / 8));
135:     }
136: 
137:     ~TiffWriter() override { if (tif_) TIFFClose(tif_); }
138: 
139:     void writeRows(int count, const float* src) override {
140:         const int64_t rowVals = width_ * channels_;
141:         for (int i = 0; i < count; ++i) {
142:             const float* in = src + static_cast<int64_t>(i) * rowVals;
143:             if (bitDepth_ == 8) {
144:                 uint8_t* s = scanline_.data();
145:                 for (int64_t k = 0; k < rowVals; ++k)
146:                     s[k] = static_cast<uint8_t>(
147:                         std::clamp(in[k], 0.0f, 1.0f) * 255.0f + 0.5f);
148:             } else {
149:                 uint16_t* s = reinterpret_cast<uint16_t*>(scanline_.data());
150:                 for (int64_t k = 0; k < rowVals; ++k)
151:                     s[k] = static_cast<uint16_t>(
```

`src/core/pipeline.cpp:457–461`
```cpp
457:     // the output is bit-identical for any tile size.
458:     const int growAll = stackTotalGrow(stack, reader.info().width);
459:     const int tileSize =
460:         std::clamp(2 * growAll, std::max(64, opt.tileSize), 1024);
461:     const int m = stackLumaMargin(stack, width);
```

## Expected vs actual

**Expected:** Invalid options fail before creating/truncating any destination or allocating a size derived from them.

**Actual, per source:** For example bitDepth=1 is accepted by CLI and is incompatible with the writer buffer formula; tileSize=2048 makes the clamp lower bound exceed its upper bound.

## Change

Add checkedAdd/checkedMul for uint64/size_t, validateImageShape(int64_t w, int64_t h, int channels), validateWriterOptions(const WriterOptions&) and validatePipelineOptions(const PipelineOptions&). Require dimensions>0, channels in{1, 3, 4}, depth in{8, 16}, finite nonnegative DPI, positive finite grayGamma, compression in{zip, lzw, none}, threads>=0 with a documented safe cap, tileSize64…1024 for the current pipeline. Reject rather than silently substitute explicit negative dimensions. Make CLI numeric parsing consume the entire token, reject NaN/Inf and suffix junk, and validate before openWriter. Preserve omitted width/height defaults. Budget values must be configurable data, not a claim of universal available memory. Do not remove ImageDocument’s150 MP guard here.

## Acceptance

Source predicates must reject depths0(as explicit writer value), 1, 12, 32; accept8, 16. CLI default0 may resolve to source depth before validation. checkedMul(40000, 40000)*4*2 must equal12, 800, 000, 000 using64-bit arithmetic; overflow cases must throw before allocation. tileSize2048 must produce an argument error, never reach std::clamp. Add assertions for "16junk", "nan", "inf", empty input and negative explicit sizes.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: pure checked-arithmetic and parse/validation fixtures, without loading images. Add them; mark execution NOT RUN.

## Risk

Previously tolerated malformed CLI inputs will now fail. Preserve documented defaults and test both implicit default and explicit invalid values.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 3: Propagate worker exceptions and join partially created pools

Depends on: 1

Confidence: **CONFIRMED**

Scope: **REPAIR — crash containment**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/core/parallel.h` — snapshot lines 24–32
- `src/core/pipeline.cpp` — snapshot lines 49–52, 182–192
- `tests/grain_tests.cpp`

**Shared-file coordination:** `src/core/pipeline.cpp` also appears in Tasks 2, 8, 9, 10, 12, 13, 18, 21, 26, 27; `tests/grain_tests.cpp` also appears in Tasks 1, 2, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 25, 26, 27, 28, 29, 30, 31, 32, 33, 35, 37, 38, 43, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

## Context

processBand launches std::thread workers whose allocations and model calls can throw. parallelFor launches callbacks the same way. A caller-side export try/catch cannot catch an exception escaping a different thread.

## Evidence

`src/core/pipeline.cpp:49–52`
```cpp
49:     auto worker = [&] {
50:         std::vector<float> grainBuf(static_cast<size_t>(tileSize) * tileSize * 3);
51:         std::vector<float> lumaBuf(static_cast<size_t>(tileSize) * tileSize);
52:         for (int t = nextTile.fetch_add(1); t < tilesX; t = nextTile.fetch_add(1)) {
```

`src/core/pipeline.cpp:182–192`
```cpp
182:     int n = threads > 0 ? threads
183:                         : std::max(1u, std::thread::hardware_concurrency());
184:     n = std::min<int>(n, tilesX);
185:     if (n <= 1) {
186:         worker();
187:         return;
188:     }
189:     std::vector<std::thread> pool;
190:     pool.reserve(static_cast<size_t>(n));
191:     for (int i = 0; i < n; ++i) pool.emplace_back(worker);
192:     for (auto& th : pool) th.join();
```

`src/core/parallel.h:24–32`
```cpp
24:     const int64_t chunk = (n + t - 1) / t;
25:     std::vector<std::thread> pool;
26:     pool.reserve(static_cast<size_t>(t));
27:     for (int64_t i = 0; i < t; ++i) {
28:         const int64_t b = i * chunk, e = std::min(n, b + chunk);
29:         if (b >= e) break;
30:         pool.emplace_back(fn, b, e);
31:     }
32:     for (std::thread& th : pool) th.join();
```

## Expected vs actual

**Expected:** A worker failure becomes one exception on the initiating thread after every started worker is joined.

**Actual, per source:** There is no worker-boundary catch; exceptional thread construction also leaves joinable threads in a vector without a joining guard.

## Change

Introduce one reusable exception-safe blocked-worker helper: runWorkers(int requested, function<void(stop_token)> worker), or equivalent C++20 jthread-based implementation. Capture the first exception_ptr under a mutex, request stop, join all created threads using RAII, then rethrow on the caller. Catch launch failures as well as callback failures. Use it in processBand and parallelFor without changing iteration order within a pixel/model. Preserve the serial path and public parallelFor signature for LRE callers. Do not swallow errors or return partial images as success.

## Acceptance

The diff must leave no unguarded pool.emplace_back(fn,...) in these two paths. Add a throwing mock callback asserting caller receives the original error and every started worker completes its scope guard. Add a launch-failure injection seam rather than requiring real resource exhaustion. Identical work assignments must not change summation order inside a pixel.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: isolated worker-helper assertions; no window or image renderer required. Execution remains NOT RUN.

## Risk

Shared parallelFor is used by LRE. Keep its signature and normal interval coverage unchanged; assert every index appears exactly once when no exception occurs.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 4: Create canonical preset validation without constructing render models

Depends on: 1

Confidence: **CONFIRMED**

Scope: **REWRITE — parameter boundary, first bounded extraction**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/core/stack.cpp` — snapshot lines 40–54, 202–205, 425–429
- `src/core/stack.h`
- `src/core/preset_validation.h (new)`
- `src/core/preset_validation.cpp (new)`
- `tests/grain_tests.cpp`
- `CMakeLists.txt`

**Shared-file coordination:** `src/core/stack.cpp` also appears in Tasks 5, 6, 36, 43, 50; `src/core/stack.h` also appears in Tasks 8, 27, 50; `src/core/preset_validation.cpp` also appears in Tasks 5, 6; `tests/grain_tests.cpp` also appears in Tasks 1, 2, 3, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 25, 26, 27, 28, 29, 30, 31, 32, 33, 35, 37, 38, 43, 52; `CMakeLists.txt` also appears in Tasks 1, 5, 6, 9, 10, 11, 16, 17, 18, 33, 37, 38, 39, 45, 50. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I001, I002, I003, I004, I005, I120, I121, I127, I128, I129, I130, I206, I207, I208, I209, I210, I211, I212, I213, I214, I215, I216, I217, I218, I219, I220, I221, I222, I223, I224, I225, I226. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

loadStackFromJson currently mixes migration, permissive fallback and model construction. RGB arrays of the wrong length are ignored by the engine but later indexed by the GUI. Curve points may be objects or pairs. This task creates a typed/finite validation boundary, not new model aesthetics.

## Evidence

`src/core/stack.cpp:40–54`
```cpp
40: Curve curveFromJson(const json& j) {
41:     std::vector<CurvePoint> pts;
42:     for (const auto& p : j) {
43:         if (p.is_array() && p.size() == 2)
44:             pts.push_back({p[0].get<float>(), p[1].get<float>()});
45:         else if (p.is_object())
46:             pts.push_back({p.at("x").get<float>(), p.at("y").get<float>()});
47:     }
48:     if (pts.size() < 2) throw std::runtime_error("toneCurve needs >= 2 points");
49:     return Curve(std::move(pts));
50: }
51: 
52: uint64_t seedFromJson(const json& params) {
53:     return params.value("seed", 1ull);
54: }
```

`src/core/stack.cpp:202–205`
```cpp
202:     auto readRgb = [&](const char* key, float* dst) {
203:         if (params.contains(key) && params[key].is_array() &&
204:             params[key].size() == 3)
205:             for (int c = 0; c < 3; ++c) dst[c] = params[key][c].get<float>();
```

`src/core/stack.cpp:425–429`
```cpp
425:             auto readCol = [&](const char* key, float* dst) {
426:                 if (params.contains(key) && params[key].is_array() &&
427:                     params[key].size() == 3)
428:                     for (int i = 0; i < 3; ++i)
429:                         dst[i] = params[key][i].get<float>();
```

## Expected vs actual

**Expected:** A preset has one canonical representation that every consumer can use; invalid types cannot pass engine validation and then break editor construction.

**Actual, per source:** Malformed RGB arrays can be ignored by make-model helpers, and model creation is currently required just to validate a preset.

## Change

Add CanonicalPreset canonicalizePreset(const json& root) returning canonical JSON plus migration warnings, with no GrainModel construction. Validate object/array shapes; finite numeric values; integer-only counts/seeds; known model, enum, blend and input strings; exactly3 numeric RGB entries and 4 ramp entries. Canonicalise both [x, y] and {x, y} curve points to pairs. Preserve documented legacy stock/percentage formats using explicit, per-key migration rules; do not apply a new global >1 heuristic. Populate missing defaults from the existing engine parameter structs, including highPass blend=overlay and gradientMap black/.5gray/white. Preserve unknown top-level metadata unless it conflicts with required schema; reject unknown model types. Retain loadStackFromJson(string) as an adapter through this validator. Do not round continuous parameters to the current UI decimals. Ordered-pair policy is a separate follow-on task. Register new .cpp units in the existing appropriate CMake target and retain all current target names. Review target membership statically; do not launch a build.

## Acceptance

Add fixtures: gradientMap.shadowColor=[] rejected with its JSON path; curve {x:.25, y:.6} becomes [.25,.6]; seed-1 and 1.5 rejected; UINT64_MAX retained exactly; unknown blend/input rejected; missing highPass blend yields overlay. Source of canonicalizePreset must contain no make_shared<GrainModel>, FFTW or model render calls. Existing explicit valid parameter values must be unchanged after canonicalisation.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: JSON-to-JSON validation fixtures, independent of images. Add tests to the existing core harness, NOT RUN.

## Risk

Legacy implicit percentages are ambiguous for some keys. Preserve only established per-key meanings and emit warnings; do not silently reinterpret inkStipple.noiseAmount1.5 as1.5%.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 5: Enforce paired bounds and active-mode parameter domains

Depends on: 4, 2

Confidence: **CONFIRMED**

Scope: **REPAIR — invalid parameter combinations**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/core/preset_validation.cpp (new)`
- `src/grain/voronoi_stipple.cpp` — snapshot lines 55–60, 374–380
- `src/core/stack.cpp`
- `tests/grain_tests.cpp`
- `CMakeLists.txt`

**Shared-file coordination:** `src/core/preset_validation.cpp` also appears in Tasks 4, 6; `src/grain/voronoi_stipple.cpp` also appears in Tasks 16, 18; `src/core/stack.cpp` also appears in Tasks 4, 6, 36, 43, 50; `tests/grain_tests.cpp` also appears in Tasks 1, 2, 3, 4, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 25, 26, 27, 28, 29, 30, 31, 32, 33, 35, 37, 38, 43, 52; `CMakeLists.txt` also appears in Tasks 1, 4, 6, 9, 10, 11, 16, 17, 18, 33, 37, 38, 39, 45, 50. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I027, I028, I029, I030, I031, I032, I033, I034, I035, I036, I037, I038, I039, I040, I047, I048, I049, I050, I051, I052, I053, I054, I055, I056, I057, I058, I059, I060, I061, I062, I063, I064, I065, I066, I067, I068, I069, I084, I085, I086, I087, I088, I089, I090, I091, I092, I093, I094, I095, I096, I097, I098. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

Several constructors silently raise a max to its min. Adaptive Voronoi instead passes minRadius and resolved maxRadius directly to std::clamp. UI ranges permit minRadius4 with maxRadius.01; maxRadius0 is an Auto sentinel, not zero radius.

## Evidence

`src/grain/voronoi_stipple.cpp:55–60`
```cpp
55:     // Adaptive mode needs a real size cap: splitting only fires when a
56:     // dot pinned at max radius still can't carry its cell's mass.
57:     const float autoMax = p_.placement == VoronoiPlacement::Adaptive
58:                               ? p_.spacing * 0.25f
59:                               : p_.spacing;
60:     maxR_ = p_.maxRadius > 0 ? p_.maxRadius : autoMax;
```

`src/grain/voronoi_stipple.cpp:374–380`
```cpp
374:     // the LBG thresholds hang off this (mass ~ capacity is self-
375:     // consistent for unclamped dots, so split/remove trip at the caps).
376:     auto dotCapacity = [&](double mass) -> double {
377:         double rad = p_.dotScale * std::sqrt(std::max(mass, 0.0) / kPi);
378:         rad = std::clamp(rad, double(minR), double(maxR));
379:         return kPi * rad * rad;
380:     };
```

`src/grain/stochastic.cpp:16–24`
```cpp
16: Stochastic::Stochastic(StochasticParams p) : p_(std::move(p)) {
17:     p_.discMin = std::max(0.5f, p_.discMin);
18:     p_.discMax = std::max(p_.discMin, p_.discMax);
19:     float density = std::clamp(p_.density, 0.01f, 0.95f);
20: 
21:     // Boolean model: packing fraction rho = lambda_area * E[pi r^2].
22:     float a = p_.discMin, b = p_.discMax;
23:     float er2 = (a * a + a * b + b * b) / 3.0f; // E[r^2], r ~ U[a,b]
24:     float lambdaArea = density / (kPi * er2);   // discs per px^2
```

## Expected vs actual

**Expected:** No validated model can call std::clamp with lower>upper, and the editor and engine agree on every paired effective value.

**Actual, per source:** A valid-in-isolation pair of UI values can violate the Voronoi clamp precondition; other paired values can display numbers the constructor silently replaces.

## Change

Extend canonicalizePreset with per-model domains and pair validation. Cover stochastic disc sizes; pointillist size, spacing, line length and warp pairs; spectral frequency bounds and its minimum band width; Voronoi minRadius versus resolved Auto/explicit max. For imported contradictory pairs return a descriptive error, not a silent swap. For an interactive min edit the UI may clamp that edited value against its existing counterpart; never mutate an unrelated field silently. Keep Auto=0 distinct and resolve using placement/spacing before checking. Add a defensive constructor guard to Voronoi so direct C++ callers cannot bypass validation. Reject unsupported explicit values instead of pretending they are effective. Do not change any noise-generation formula. Register new .cpp units in the existing appropriate CMake target and retain all current target names. Review target membership statically; do not launch a build.

## Acceptance

Fixtures must reject adaptive {spacing:16, minRadius:4, maxRadius:.01}, accept {spacing:16, minRadius:.5, maxRadius:0}, and verify min<=resolvedMax for both placements. Every std::clamp in the affected constructor must have established ordered bounds. Validation errors must name both conflicting keys. A high frequency cannot be silently shifted beyond its displayed .5 maximum.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: constructor/validation predicates with no raster. Explicit legal boundary and Auto tests are required, NOT RUN.

## Risk

Some old presets contain coerced pairs. Report the rejected values and the engine-effective values as a migration suggestion; do not edit their file automatically.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 6: Keep Ink Stipple noiseAmount in its documented zero-to-two scale

Depends on: 4

Confidence: **CONFIRMED**

Scope: **REPAIR — confirmed discontinuous control**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/core/stack.cpp` — snapshot lines 35–38, 214–225
- `src/core/preset_validation.cpp (new)`
- `tests/grain_tests.cpp`
- `CMakeLists.txt`

**Shared-file coordination:** `src/core/stack.cpp` also appears in Tasks 4, 5, 36, 43, 50; `src/core/preset_validation.cpp` also appears in Tasks 4, 5; `tests/grain_tests.cpp` also appears in Tasks 1, 2, 3, 4, 5, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 25, 26, 27, 28, 29, 30, 31, 32, 33, 35, 37, 38, 43, 52; `CMakeLists.txt` also appears in Tasks 1, 4, 5, 9, 10, 11, 16, 17, 18, 33, 37, 38, 39, 45, 50. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I070, I071, I072, I073, I074, I075, I076, I077, I078, I079, I080, I081, I082, I083. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

The Ink Stipple UI permits noiseAmount0…2. Its parser uses pct(), which divides any numeric value above 1 by 100. This is not harmless quantisation: increasing1.00 to 1.01 changes the parsed gain to.0101.

## Evidence

`src/core/stack.cpp:35–38`
```cpp
35: float pct(const json& v) {
36:     float f = v.get<float>();
37:     return f > 1.0f ? f / 100.0f : f;
38: }
```

`src/core/stack.cpp:214–225`
```cpp
214: std::shared_ptr<const GrainModel> makeInkStipple(const json& params) {
215:     InkStippleParams p;
216:     p.blurRadius = params.value("blurRadius", p.blurRadius);
217:     if (params.contains("lift")) p.lift = pct(params["lift"]);
218:     if (params.contains("noiseType"))
219:         p.noiseType =
220:             stippleNoiseFromString(params["noiseType"].get<std::string>());
221:     p.noiseScale = params.value("noiseScale", p.noiseScale);
222:     if (params.contains("noiseAmount")) p.noiseAmount = pct(params["noiseAmount"]);
223:     p.minRadius = params.value("minRadius", p.minRadius);
224:     p.rippleAmount = params.value("rippleAmount", p.rippleAmount);
225:     p.rippleScale = params.value("rippleScale", p.rippleScale);
```

`src/gui/main_window.cpp:1982–1987`
```cpp
1982:         form->addRow(QStringLiteral("Noise amount"),
1983:                      sliderRow(0, 2, 2, pval(l.params, "noiseAmount", 1), 1,
1984:                                set("noiseAmount")));
1985:         form->addRow(QStringLiteral("Dot growth (px)"),
1986:                      sliderRow(0, 6, 1, pval(l.params, "minRadius", 1.5), 1.5,
1987:                                set("minRadius")));
```

## Expected vs actual

**Expected:** noiseAmount1.01 is consumed as1.01 and 2.00 as2.00.

**Actual, per source:** The source parser maps those values to.0101 and.02 respectively.

## Change

Replace pct consumption for inkStipple.noiseAmount only with validated finite float gain in[0, 2]. Apply the same rule in canonicalizePreset. Leave lift, colour percentages and other legacy pct users unchanged. Expose or inspect the canonical parameter value for a pure parser test; do not infer the fix from a rendered image. Do not add roundness, softness or change Ink Stipple morphology. Register new .cpp units in the existing appropriate CMake target and retain all current target names. Review target membership statically; do not launch a build.

## Acceptance

Assertions: 0→0, .99→.99, 1→1, 1.01→1.01, 1.5→1.5, 2→2; >2 rejected with parameter path. Search the Ink Stipple parser and canonicaliser to ensure noiseAmount never calls pct. Diff must not change the shared pct function.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: exact parsed values, with float comparison appropriate to conversion, NOT RUN.

## Risk

A legacy hand-authored preset may have relied on undocumented >1 percentage interpretation. Warn about this correction in migration notes, never auto-divide legal gains.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 7: Make ICC interpretation explicit for RGB and grayscale

Depends on: 2, 1

Confidence: **CONFIRMED**

Scope: **REPAIR — profile handling boundary**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/core/color.cpp` — snapshot lines 45–57, 60–75
- `src/core/color.h`
- `src/screen/gray_space.cpp` — snapshot lines 23–55
- `tests/grain_tests.cpp`

**Shared-file coordination:** `src/screen/gray_space.cpp` also appears in Tasks 32; `tests/grain_tests.cpp` also appears in Tasks 1, 2, 3, 4, 5, 6, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 25, 26, 27, 28, 29, 30, 31, 32, 33, 35, 37, 38, 43, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

## Context

ColorManager returns immediately for channels<3, ignores grayscale profiles, and silently treats invalid or non-RGB profile bytes as fallback sRGB. Those same bytes can be copied to export. The grayscale exporter has a separate profile path, so fixes must use a consistent policy.

## Evidence

`src/core/color.cpp:45–57`
```cpp
45: ColorManager::ColorManager(const std::vector<uint8_t>& iccProfile, int channels)
46:     : channels_(channels) {
47:     // ICC transforms only for color images; gray sources use the sRGB curve,
48:     // which matches typical gamma-2.2 gray profiles closely enough for grain.
49:     if (iccProfile.empty() || channels < 3) return;
50: 
51:     cmsHPROFILE src = cmsOpenProfileFromMem(
52:         iccProfile.data(), static_cast<cmsUInt32Number>(iccProfile.size()));
53:     if (!src) return;
54:     if (cmsGetColorSpace(src) != cmsSigRgbData) {
55:         cmsCloseProfile(src);
56:         return;
57:     }
```

`src/core/color.cpp:60–75`
```cpp
60:     // RGBA rows use the *_FLT alpha-preserving layouts.
61:     cmsUInt32Number fmt = channels == 4 ? TYPE_RGBA_FLT : TYPE_RGB_FLT;
62:     cmsUInt32Number flags = cmsFLAGS_NOCACHE | cmsFLAGS_HIGHRESPRECALC;
63:     if (channels == 4) flags |= cmsFLAGS_COPY_ALPHA;
64: 
65:     fwd_ = cmsCreateTransform(src, fmt, work, fmt,
66:                               INTENT_RELATIVE_COLORIMETRIC, flags);
67:     inv_ = cmsCreateTransform(work, fmt, src, fmt,
68:                               INTENT_RELATIVE_COLORIMETRIC, flags);
69:     cmsCloseProfile(src);
70:     cmsCloseProfile(work);
71:     if (!fwd_ || !inv_) {
72:         if (fwd_) cmsDeleteTransform(static_cast<cmsHTRANSFORM>(fwd_));
73:         if (inv_) cmsDeleteTransform(static_cast<cmsHTRANSFORM>(inv_));
74:         fwd_ = inv_ = nullptr;
75:     }
```

`src/screen/gray_space.cpp:23–55`
```cpp
23: GrayConverter::GrayConverter(const std::vector<uint8_t>& srcIcc, int channels,
24:                              const GraySpace& gs)
25:     : ch_(channels) {
26:     cmsHPROFILE src = nullptr;
27:     if (!srcIcc.empty()) {
28:         src = cmsOpenProfileFromMem(
29:             srcIcc.data(), static_cast<cmsUInt32Number>(srcIcc.size()));
30:         if (src) {
31:             const cmsColorSpaceSignature sig = cmsGetColorSpace(src);
32:             const bool ok = (channels >= 3 && sig == cmsSigRgbData) ||
33:                             (channels == 1 && sig == cmsSigGrayData);
34:             if (!ok) {
35:                 cmsCloseProfile(src);
36:                 src = nullptr;
37:             }
38:         }
39:     }
40:     if (!src) {
41:         if (channels == 1) return; // untagged gray IS working gray
42:         src = cmsCreate_sRGBProfile(); // untagged color: assume sRGB
43:     }
44: 
45:     cmsHPROFILE work = makeGrayProfile(gs.gamma);
46:     cmsUInt32Number flags = cmsFLAGS_NOCACHE | cmsFLAGS_HIGHRESPRECALC;
47:     if (gs.blackPointComp) flags |= cmsFLAGS_BLACKPOINTCOMPENSATION;
48:     const cmsUInt32Number inFmt =
49:         channels == 1 ? TYPE_GRAY_FLT : TYPE_RGB_FLT;
50:     xform_ = cmsCreateTransform(src, inFmt, work, TYPE_GRAY_FLT,
51:                                 std::clamp(gs.intent, 0, 3), flags);
52:     cmsCloseProfile(src);
53:     cmsCloseProfile(work);
54:     if (!xform_)
55:         throw std::runtime_error("gray working-space transform failed");
```

## Expected vs actual

**Expected:** A valid embedded profile is interpreted in its actual channel space, or processing fails explicitly; missing and malformed profiles are not conflated.

**Actual, per source:** Grayscale ICC is bypassed, malformed/channel-mismatched ICC may fall back silently, and transform allocation failure also falls back.

## Change

Introduce explicit ProfileDisposition{Untagged, RGB, Gray} and RAII LCMS profile/transform ownership. Require RGB profile for 3/4-channel source and gray profile for 1-channel source; reject malformed/mismatched embedded profiles with an error naming the source. Untagged RGB retains the current sRGB assumption. Implement a 1-channel gray→defined working-gray transform and inverse, using correct LCMS gray formats, not RGB formats with gray data. Use a documented sRGB gray transfer convention for untagged mono in both ColorManager and GrayConverter. Preserve straight alpha separately; never transform it as colour. Throw on transform creation failure. Do not change the application’s encoded-sRGB blend mathematics or claim a wide-gamut working-space redesign is complete.

## Acceptance

Tests must distinguish empty profile from nonempty invalid bytes, exercise a generated gray-gamma profile and round-trip monotone gray values, and assert alpha bytes are copied unchanged. Static review must find no unconditional channels<3 early return that ignores nonempty ICC. No invalid embedded profile may remain attached after silent fallback. Add fixtures, NOT RUN.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: LCMS core unit assertions need no GUI; profile/display appearance still requires the consolidated owner check, not a task-specific UI check.

## Risk

Previously accepted broken-profile files now produce errors. Keep the error actionable and retain original source bytes so the owner can choose a separate conversion, rather than relabeling them.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 8: Bypass colour conversion for a genuinely unchanged source export

Depends on: 7, 2

Confidence: **CONFIRMED**

Scope: **REPAIR — identity preservation**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/core/pipeline.cpp` — snapshot lines 195–215, 475–490
- `src/core/stack.h`
- `tests/grain_tests.cpp`

**Shared-file coordination:** `src/core/pipeline.cpp` also appears in Tasks 2, 3, 9, 10, 12, 13, 18, 21, 26, 27; `src/core/stack.h` also appears in Tasks 4, 27, 50; `tests/grain_tests.cpp` also appears in Tasks 1, 2, 3, 4, 5, 6, 7, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 25, 26, 27, 28, 29, 30, 31, 32, 33, 35, 37, 38, 43, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I137, I138, I145, I146, I147, I148, I149, I150, I151, I152, I227, I228, I229, I230, I231, I232, I233, I234, I235. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

Even an identity stack enters ColorManager and linearToSrgb, whose implementation clamps outside[0, 1]. Wide-gamut pixels can therefore be clipped before being converted back to their embedded source profile. Merely copying ICC bytes does not preserve the raster.

## Evidence

`src/core/color.h:15–24`
```cpp
15: inline float srgbToLinear(float v) {
16:     return v <= 0.04045f ? v / 12.92f
17:                          : std::pow((v + 0.055f) / 1.055f, 2.4f);
18: }
19: inline float linearToSrgb(float v) {
20:     if (v <= 0.0f) return 0.0f;
21:     if (v >= 1.0f) return 1.0f;
22:     return v <= 0.0031308f ? v * 12.92f
23:                            : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
24: }
```

`src/core/pipeline.cpp:195–215`
```cpp
195: // Converts a freshly-read chunk of rows to the encoded working domain
196: // (only needed for ICC sources; profile-free input is already sRGB-encoded).
197: void toWorking(const ColorManager& cm, float* rows, int pixels, int channels) {
198:     if (!cm.usingIcc()) return;
199:     cm.toLinear(rows, pixels);
200:     size_t n = static_cast<size_t>(pixels) * channels;
201:     for (size_t i = 0; i < n; ++i) {
202:         if (channels == 4 && (i & 3) == 3) continue;
203:         rows[i] = linearToSrgb(rows[i]);
204:     }
205: }
206: 
207: void fromWorking(const ColorManager& cm, float* rows, int pixels, int channels) {
208:     if (!cm.usingIcc()) return;
209:     size_t n = static_cast<size_t>(pixels) * channels;
210:     for (size_t i = 0; i < n; ++i) {
211:         if (channels == 4 && (i & 3) == 3) continue;
212:         rows[i] = srgbToLinear(rows[i]);
213:     }
214:     cm.fromLinear(rows, pixels);
215: }
```

`src/core/pipeline.cpp:475–490`
```cpp
475:             if (opt.progress) opt.progress(std::min(y0 + tileSize, height), height);
476:         }
477:         return;
478:     }
479: 
480:     // Neighborhood path: keep a rolling window of input rows so each band
481:     // can hand models edge-clamped luma reaching `m` rows beyond the band.
482:     // Memory stays O(width * (tileSize + 2m)) — still out-of-core.
483:     const int paddedStride = static_cast<int>(width) + 2 * m;
484:     std::vector<float> window; // encoded pixel rows [winStart, winEnd)
485:     int64_t winStart = 0, winEnd = 0;
486:     const size_t rowVals = static_cast<size_t>(width) * ch;
487: 
488:     auto extendTo = [&](int64_t target) {
489:         target = std::min(target, height);
490:         if (target <= winEnd) return;
```

## Expected vs actual

**Expected:** An unchanged export at the same bit depth/profile/colour mode preserves decoded source sample values, including saturated profiled colours and alpha.

**Actual, per source:** The identity path can take an unnecessary clipped working-space round trip.

## Change

Add isEffectiveIdentity(const GrainStack&) that respects pointOps.isIdentity and enabled, positive-opacity layers. In applyGrain, use a direct source-sample stream when the processing stack is genuinely identity; output colour/depth conversion still belongs to the writer and must not be skipped. Keep ICC bytes and alpha unchanged. Disabled/zero-opacity layers are no-ops. Do not try to detect mathematical identity for every nonzero complex effect, and do not turn this narrow repair into extended-gamut processing. Add a documented limitation that enabled edits still use the legacy bounded working gamut pending a separate design decision.

## Acceptance

A counting mock ColorManager seam must show no processing transform for an empty stack or only disabled/opacity0 layers. Compare input and same-depth output UNORM samples exactly for 1/3/4 channels. A gamma!=1 or enabled positive-opacity layer must not take the shortcut. Writer grayscale/depth settings must still run. Unit fixtures are NOT RUN.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: source-row mock reader/writer, including values whose ICC conversion would leave sRGB gamut.

## Risk

An overbroad identity predicate could skip real work. Prefer conservative false negatives over skipping a non-identity stack.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 9: Extract the existing working-space checkpoint rule without changing it

Depends on: 7

Confidence: **CONFIRMED**

Scope: **REWRITE — shared execution seam, behavior-preserving extraction**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/core/pipeline.cpp` — snapshot lines 341–347, 358–395, 419–441
- `src/core/working_pixels.h (new)`
- `src/core/working_pixels.cpp (new)`
- `tests/grain_tests.cpp`
- `CMakeLists.txt`

**Shared-file coordination:** `src/core/pipeline.cpp` also appears in Tasks 2, 3, 8, 10, 12, 13, 18, 21, 26, 27; `tests/grain_tests.cpp` also appears in Tasks 1, 2, 3, 4, 5, 6, 7, 8, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 25, 26, 27, 28, 29, 30, 31, 32, 33, 35, 37, 38, 43, 52; `CMakeLists.txt` also appears in Tasks 1, 4, 5, 6, 10, 11, 16, 17, 18, 33, 37, 38, 39, 45, 50. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

## Context

Crop rendering and export duplicate the same UNORM16 checkpoint rule. Export uses ColorManager identity for intermediate passes and the real profile only at the first input/last output. The confirmed defect is the missing outer ICC processing in GUI preview, not a different intermediate encoding. This extraction is a prerequisite for a shared bounded executor, not a new colour-math fix.

## Evidence

`src/core/pipeline.cpp:341–347`
```cpp
341:         // Non-final passes: quantize to 16-bit with the exact same
342:         // arithmetic as the streaming pipeline's intermediate stores.
343:         if (i + 1 < passes.size())
344:             for (float& vpx : tmp)
345:                 vpx = std::floor(std::clamp(vpx, 0.0f, 1.0f) * 65535.0f +
346:                                  0.5f) *
347:                       (1.0f / 65535.0f);
```

`src/core/pipeline.cpp:358–395`
```cpp
358: // In-memory intermediate store for multi-pass rendering (encoded working
359: // domain, uint16). Bounded by one frame; RAW/scan sources are sensor-sized.
360: struct MemStore {
361:     int64_t width = 0, height = 0;
362:     int channels = 0;
363:     std::vector<uint16_t> px;
364: };
365: 
366: class MemStoreWriter final : public ImageWriter {
367: public:
368:     explicit MemStoreWriter(MemStore& s) : s_(s) {}
369:     void writeRows(int count, const float* src) override {
370:         size_t n = static_cast<size_t>(count) * s_.width * s_.channels;
371:         for (size_t i = 0; i < n; ++i)
372:             s_.px[pos_ + i] = static_cast<uint16_t>(
373:                 std::clamp(src[i], 0.0f, 1.0f) * 65535.0f + 0.5f);
374:         pos_ += n;
375:     }
376:     void finish() override {}
377: 
378: private:
379:     MemStore& s_;
380:     size_t pos_ = 0;
381: };
382: 
383: class MemStoreReader final : public ImageReader {
384: public:
385:     explicit MemStoreReader(const MemStore& s) : s_(s) {
386:         info_.width = s.width;
387:         info_.height = s.height;
388:         info_.channels = s.channels;
389:         info_.bitDepth = 16;
390:     }
391:     const ImageInfo& info() const override { return info_; }
392:     void readRows(int count, float* dst) override {
393:         size_t n = static_cast<size_t>(count) * s_.width * s_.channels;
394:         for (size_t i = 0; i < n; ++i)
395:             dst[i] = s_.px[pos_ + i] * (1.0f / 65535.0f);
```

`src/core/pipeline.cpp:419–441`
```cpp
419:     // Chain passes through in-memory stores; ICC transforms only touch the
420:     // real input (first read) and the real output (last write).
421:     const ImageInfo& info = reader.info();
422:     ColorManager identity({}, info.channels);
423:     MemStore a, b;
424:     for (size_t i = 0; i < passes.size(); ++i) {
425:         bool first = i == 0, last = i + 1 == passes.size();
426:         MemStore& dst = (i % 2 == 0) ? a : b;
427:         MemStore& src = (i % 2 == 0) ? b : a;
428:         std::unique_ptr<MemStoreReader> midReader;
429:         if (!first) midReader = std::make_unique<MemStoreReader>(src);
430:         std::unique_ptr<MemStoreWriter> midWriter;
431:         if (!last) {
432:             dst.width = info.width;
433:             dst.height = info.height;
434:             dst.channels = info.channels;
435:             dst.px.resize(static_cast<size_t>(info.width) * info.height *
436:                           info.channels);
437:             midWriter = std::make_unique<MemStoreWriter>(dst);
438:         }
439:         applyGrainPass(first ? reader : *midReader,
440:                        last ? writer : *midWriter, passes[i],
441:                        first ? cm : identity, last ? cm : identity, opt);
```

## Expected vs actual

**Expected:** Existing lookVersion1/2 checkpoints remain encoded-working-space UNORM16 round trips, identical in every entry point; ICC conversion remains at the source/output boundaries.

**Actual, per source:** Checkpoint arithmetic and profile boundaries are split across crop and streaming implementations. The intermediate working-space arithmetic is already intended to agree and must not be replaced by a source-profile round trip.

## Change

Extract toWorkingEncoded and fromWorkingEncoded from existing boundary helpers, plus legacyWorkingCheckpoint(span<float>) with the current rule: clamp0…1, multiply65535.0f, add0.5f, convert to uint16, then multiply by the float reciprocal1.0f/65535.0f. Use the same rule for alpha samples at the checkpoint, never ICC-transform alpha. The checkpoint helper takes no source ColorManager. Preserve existing lookVersion1/2 pass boundaries; stage planning may separately remove boundaries caused only by disabled/zero-opacity layers. Share this helper in crop execution and the new executor. The old MemStore byte path must remain equivalent. Do not add an ICC round trip at each pass, remove quantisation, or introduce linear-light blending. Register new implementation files in the existing appropriate target. Register new .cpp units in the existing appropriate CMake target and retain all current target names. Review target membership statically; do not launch a build.

## Acceptance

Tests compare the helper to the current MemStoreWriter→MemStoreReader formula for 0, 1, values around half-UNORM16 thresholds and alpha. A counting profile-transform mock shows zero transforms at an intermediate checkpoint, one input boundary conversion and one output boundary conversion when ICC is active. Source must retain first?cm:identity and last?cm:identity semantics until the shared executor replaces them. No source-profile conversion is permitted inside the checkpoint helper. Assertions NOT RUN.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: pure quantisation and transform-call-order assertions. Existing intermediate semantics are the reference, not invented new golden bytes.

## Risk

Changing checkpoint encoding, floating expression order or boundary placement can change every chained preset. This is a behavior-preserving extraction; correct original-input routing separately.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 10: Represent original and composite inputs as separate stage-plan dependencies

Depends on: 4, 9

Confidence: **CONFIRMED**

Scope: **REWRITE — execution graph**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/core/pipeline.cpp` — snapshot lines 90–113, 235–249
- `src/core/pipeline.h`
- `src/core/render_plan.h (new)`
- `src/core/render_plan.cpp (new)`
- `tests/grain_tests.cpp`
- `CMakeLists.txt`

**Shared-file coordination:** `src/core/pipeline.cpp` also appears in Tasks 2, 3, 8, 9, 12, 13, 18, 21, 26, 27; `src/core/pipeline.h` also appears in Tasks 2, 12, 13, 21; `src/core/render_plan.h` also appears in Tasks 12; `tests/grain_tests.cpp` also appears in Tasks 1, 2, 3, 4, 5, 6, 7, 8, 9, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 25, 26, 27, 28, 29, 30, 31, 32, 33, 35, 37, 38, 43, 52; `CMakeLists.txt` also appears in Tasks 1, 4, 5, 6, 9, 11, 16, 17, 18, 33, 37, 38, 39, 45, 50. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I137, I138, I145, I146, I147, I148, I149, I150, I151, I152. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

The documented original input is the immutable post-base image. splitIntoPasses replaces its reader at each composite checkpoint, losing that original. processBand additionally supplies running-composite luma to every zero-margin model, independent of its input flag. Keep RNG/model formulas; rewrite input plumbing.

## Evidence

`src/core/stack.h:47–51`
```cpp
47:     // Signal routing: false = the layer's image context is the ORIGINAL
48:     // (post-base) image — parallel tap, deltas sum into the chain. true =
49:     // everything below is materialized first and becomes this layer's
50:     // input — serial chaining (stipple the stipple).
51:     bool fromComposite = false;
```

`src/core/pipeline.cpp:90–113`
```cpp
90:                 if (margin > 0 && paddedLuma &&
91:                     layer.model->lumaMarginFor(imgW) > 0) {
92:                     // Neighborhood layer: padded input-image luma. Column 0
93:                     // of the plane is global column bandX0 - margin, so the
94:                     // tile's padded origin (x0 - margin) is plane column x0.
95:                     region.lumaMargin = margin;
96:                     region.lumaStride = paddedStride;
97:                     lumaPtr = paddedLuma + x0;
98:                     if (paddedColor && layer.model->wantsColorContext())
99:                         region.colorCtx = paddedColor + x0 * 3;
100:                 } else {
101:                     // Tone modulation sees the running composite, so stacked
102:                     // layers respond to the grain beneath them.
103:                     region.lumaMargin = 0;
104:                     region.lumaStride = tw;
105:                     for (int yy = 0; yy < bandH; ++yy) {
106:                         const float* row =
107:                             band + (static_cast<int64_t>(yy) * width + x0) * channels;
108:                         for (int xx = 0; xx < tw; ++xx)
109:                             lumaBuf[static_cast<size_t>(yy) * tw + xx] =
110:                                 encodedLuma(row + static_cast<int64_t>(xx) * channels,
111:                                             channels);
112:                     }
113:                     lumaPtr = lumaBuf.data();
```

`src/core/pipeline.cpp:235–249`
```cpp
235: std::vector<GrainStack> splitIntoPasses(const GrainStack& stack) {
236:     std::vector<GrainStack> passes;
237:     GrainStack current;
238:     current.name = stack.name;
239:     current.pointOps = stack.pointOps;
240:     for (const GrainLayer& layer : stack.layers) {
241:         if (layer.fromComposite && layer.enabled && !current.layers.empty()) {
242:             passes.push_back(std::move(current));
243:             current = GrainStack{};       // later passes: no point ops
244:             current.name = stack.name;
245:         }
246:         current.layers.push_back(layer);
247:     }
248:     passes.push_back(std::move(current));
249:     return passes;
```

## Expected vs actual

**Expected:** Every generator receives the selected original or current-composite context, while blending always targets the current composite.

**Actual, per source:** Original context can mean the most recent pass input or current composite, depending on model margin and stack history.

## Change

Add makeRenderPlan(const GrainStack&) returning stages with immutable sourceId, runningCompositeId, modelContextId, outputId, and explicit legacyCheckpointBefore flag. Define original as source after BasePointOps; hidden clarity/halation remain ordered layers and do not redefine that source. Adjustments continue to operate on the running composite as documented; retain but ignore their non-operative input field for compatibility. Skip disabled/opacity<=0 layers before deciding checkpoints. Preserve current pass grouping/rounding points for active legacy layers, but correct original-context selection. Pure coordinate models may ignore supplied context; they must not receive a different seed. Do not add image buffers or execute stages in this task. Register new .cpp units in the existing appropriate CMake target and retain all current target names. Review target membership statically; do not launch a build.

## Acceptance

Planner fixtures A(original), B(composite), C(original) must assign C.contextId=postBaseSource, not B.output. All blend destinations must be their immediate predecessor. Inserting disabled or opacity0 composite B must not add a checkpoint. A zero-margin luma-aware mock model must still name the selected context. Assert plan contains no per-tile RNG state.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: inspect plan objects only, no raster or GUI, NOT RUN.

## Risk

Fixing routing deliberately changes previously wrong chained presets. Record that compatibility change; do not hide it by changing input defaults.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 11: Add a bounded disk-backed raster store with checked region reads

Depends on: 2, 1

Confidence: **CONFIRMED**

Scope: **REWRITE — storage seam**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/core/raster_store.h (new)`
- `src/core/raster_store.cpp (new)`
- `src/io/image_io.h`
- `tests/grain_tests.cpp`
- `CMakeLists.txt`

**Shared-file coordination:** `src/core/raster_store.h` also appears in Tasks 12; `src/io/image_io.h` also appears in Tasks 2, 19, 20, 29, 30; `tests/grain_tests.cpp` also appears in Tasks 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 25, 26, 27, 28, 29, 30, 31, 32, 33, 35, 37, 38, 43, 52; `CMakeLists.txt` also appears in Tasks 1, 4, 5, 6, 9, 10, 16, 17, 18, 33, 37, 38, 39, 45, 50. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

## Context

The existing multipass MemStore owns a full uint16 vector; three or more passes can retain two such vectors, and ImageDocument also retains an entire decoded image. A40, 000² RGBA16 plane alone is12.8 GB decimal. The new store is an internal scratch format, not an exported TIFF or a font/resource bundle.

## Evidence

`src/core/pipeline.cpp:358–373`
```cpp
358: // In-memory intermediate store for multi-pass rendering (encoded working
359: // domain, uint16). Bounded by one frame; RAW/scan sources are sensor-sized.
360: struct MemStore {
361:     int64_t width = 0, height = 0;
362:     int channels = 0;
363:     std::vector<uint16_t> px;
364: };
365: 
366: class MemStoreWriter final : public ImageWriter {
367: public:
368:     explicit MemStoreWriter(MemStore& s) : s_(s) {}
369:     void writeRows(int count, const float* src) override {
370:         size_t n = static_cast<size_t>(count) * s_.width * s_.channels;
371:         for (size_t i = 0; i < n; ++i)
372:             s_.px[pos_ + i] = static_cast<uint16_t>(
373:                 std::clamp(src[i], 0.0f, 1.0f) * 65535.0f + 0.5f);
```

`src/core/pipeline.cpp:419–436`
```cpp
419:     // Chain passes through in-memory stores; ICC transforms only touch the
420:     // real input (first read) and the real output (last write).
421:     const ImageInfo& info = reader.info();
422:     ColorManager identity({}, info.channels);
423:     MemStore a, b;
424:     for (size_t i = 0; i < passes.size(); ++i) {
425:         bool first = i == 0, last = i + 1 == passes.size();
426:         MemStore& dst = (i % 2 == 0) ? a : b;
427:         MemStore& src = (i % 2 == 0) ? b : a;
428:         std::unique_ptr<MemStoreReader> midReader;
429:         if (!first) midReader = std::make_unique<MemStoreReader>(src);
430:         std::unique_ptr<MemStoreWriter> midWriter;
431:         if (!last) {
432:             dst.width = info.width;
433:             dst.height = info.height;
434:             dst.channels = info.channels;
435:             dst.px.resize(static_cast<size_t>(info.width) * info.height *
436:                           info.channels);
```

`src/gui/image_document.cpp:13–30`
```cpp
13:         if (info.width * info.height > 150LL * 1000 * 1000)
14:             throw std::runtime_error(
15:                 "image exceeds 150MP; interactive preview is capped — "
16:                 "use the graingen CLI for export-only workflows");
17: 
18:         std::vector<uint16_t> px(static_cast<size_t>(info.width) *
19:                                  info.height * info.channels);
20:         const int band = 512;
21:         std::vector<float> rows(static_cast<size_t>(info.width) * band *
22:                                 info.channels);
23:         size_t pos = 0;
24:         for (int64_t y = 0; y < info.height; y += band) {
25:             int n = static_cast<int>(std::min<int64_t>(band, info.height - y));
26:             reader->readRows(n, rows.data());
27:             size_t vals = static_cast<size_t>(n) * info.width * info.channels;
28:             for (size_t i = 0; i < vals; ++i)
29:                 px[pos + i] = static_cast<uint16_t>(
30:                     std::clamp(rows[i], 0.0f, 1.0f) * 65535.0f + 0.5f);
```

## Expected vs actual

**Expected:** Memory is bounded by an explicit cache budget rather than total image area; large offsets and scratch disk requirements are checked.

**Actual, per source:** Each non-final intermediate store is resized to a full frame; three or more passes can retain two full-frame stores.

## Change

Introduce RasterStore with immutable shape/sample-layout metadata, sequential writeRows, readRect(Rect64, EdgePolicy), and bounded LRU page cache. Support native UNORM16 source snapshots and float32 working planes without interpreting ICC inside storage. Use64-bit checked file offsets, unique RAII-owned temporary files, explicit short-read/write errors and true-image edge clamping. Do not mmap or allocate the whole file as a substitute for a memory budget. Interface must expose predicted scratch bytes and cache bytes before allocation. Preserve writer/reader public adapters. Do not integrate all callers in this task. Register new .cpp units in the existing appropriate CMake target and retain all current target names. Review target membership statically; do not launch a build.

## Acceptance

Source must contain no allocation proportional to width*height for this store, only bounded pages and metadata. A fake-file backend must test readRect across page boundaries, negative padding coordinates, bottom/right edges and offsets above 4 GiB without allocating giant images. Cache resident bytes must never exceed its configured budget plus one documented in-flight page. Temp cleanup must be ownership-based, not a shared fixed filename.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: fake random-access file plus tiny real-temp-file unit fixtures, NOT RUN.

## Risk

Disk-full and short reads must not yield black rows accepted as success. Fault-injection tests must preserve the original error and cleanup ownership.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 12: Execute stage plans with separate context and bounded scratch storage

Depends on: 10, 11, 3, 9

Confidence: **CONFIRMED**

Scope: **REWRITE — pipeline integration**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/core/pipeline.cpp` — snapshot lines 38–42, 90–113, 419–442
- `src/core/pipeline.h`
- `src/core/render_plan.h (new)`
- `src/core/raster_store.h (new)`
- `tests/grain_tests.cpp`

**Shared-file coordination:** `src/core/pipeline.cpp` also appears in Tasks 2, 3, 8, 9, 10, 13, 18, 21, 26, 27; `src/core/pipeline.h` also appears in Tasks 2, 10, 13, 21; `src/core/render_plan.h` also appears in Tasks 10; `src/core/raster_store.h` also appears in Tasks 11; `tests/grain_tests.cpp` also appears in Tasks 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 14, 15, 16, 17, 18, 19, 20, 21, 25, 26, 27, 28, 29, 30, 31, 32, 33, 35, 37, 38, 43, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I137, I138, I145, I146, I147, I148, I149, I150, I151, I152. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

Dependencies supply makeRenderPlan with separate original/context/composite IDs, RasterStore with bounded readRect/writeRows, and legacyWorkingCheckpoint. Replace whole-frame ping-pong execution, not procedural noise formulas. The caller still supplies global image dimensions and deterministic seed values.

## Evidence

`src/core/pipeline.cpp:38–42`
```cpp
38: void processBand(float* band, int64_t width, int bandH, int channels,
39:                  int64_t bandX0, int64_t y0, int64_t imgW, int64_t imgH,
40:                  const GrainStack& stack, int tileSize, int threads,
41:                  const float* paddedLuma = nullptr, int margin = 0,
42:                  const float* paddedColor = nullptr, bool draft = false,
```

`src/core/pipeline.cpp:90–113`
```cpp
90:                 if (margin > 0 && paddedLuma &&
91:                     layer.model->lumaMarginFor(imgW) > 0) {
92:                     // Neighborhood layer: padded input-image luma. Column 0
93:                     // of the plane is global column bandX0 - margin, so the
94:                     // tile's padded origin (x0 - margin) is plane column x0.
95:                     region.lumaMargin = margin;
96:                     region.lumaStride = paddedStride;
97:                     lumaPtr = paddedLuma + x0;
98:                     if (paddedColor && layer.model->wantsColorContext())
99:                         region.colorCtx = paddedColor + x0 * 3;
100:                 } else {
101:                     // Tone modulation sees the running composite, so stacked
102:                     // layers respond to the grain beneath them.
103:                     region.lumaMargin = 0;
104:                     region.lumaStride = tw;
105:                     for (int yy = 0; yy < bandH; ++yy) {
106:                         const float* row =
107:                             band + (static_cast<int64_t>(yy) * width + x0) * channels;
108:                         for (int xx = 0; xx < tw; ++xx)
109:                             lumaBuf[static_cast<size_t>(yy) * tw + xx] =
110:                                 encodedLuma(row + static_cast<int64_t>(xx) * channels,
111:                                             channels);
112:                     }
113:                     lumaPtr = lumaBuf.data();
```

`src/core/pipeline.cpp:419–442`
```cpp
419:     // Chain passes through in-memory stores; ICC transforms only touch the
420:     // real input (first read) and the real output (last write).
421:     const ImageInfo& info = reader.info();
422:     ColorManager identity({}, info.channels);
423:     MemStore a, b;
424:     for (size_t i = 0; i < passes.size(); ++i) {
425:         bool first = i == 0, last = i + 1 == passes.size();
426:         MemStore& dst = (i % 2 == 0) ? a : b;
427:         MemStore& src = (i % 2 == 0) ? b : a;
428:         std::unique_ptr<MemStoreReader> midReader;
429:         if (!first) midReader = std::make_unique<MemStoreReader>(src);
430:         std::unique_ptr<MemStoreWriter> midWriter;
431:         if (!last) {
432:             dst.width = info.width;
433:             dst.height = info.height;
434:             dst.channels = info.channels;
435:             dst.px.resize(static_cast<size_t>(info.width) * info.height *
436:                           info.channels);
437:             midWriter = std::make_unique<MemStoreWriter>(dst);
438:         }
439:         applyGrainPass(first ? reader : *midReader,
440:                        last ? writer : *midWriter, passes[i],
441:                        first ? cm : identity, last ? cm : identity, opt);
442:     }
```

## Expected vs actual

**Expected:** Every stage reads immutable selected context plus its running-composite destination, with bounded memory and identical logical checkpoints regardless of tiles.

**Actual, per source:** Whole-frame MemStore ping-pong and processBand conflate context with composite.

## Change

Implement executeRenderPlan(plan, sourceStore, destination, colorManager, options). Process bounded rectangular tiles; construct luma/color context from modelContextId, including the full required halo; obtain destination pixels from runningCompositeId. Use float scratch stores between stages, applying legacyWorkingCheckpoint only on flagged boundaries, not every stored stage. Preserve per-pixel layer and accumulation order. Materialise post-base source once; do not alias it to a mutable output. Retain applyGrain as an adapter. Keep the old crop path until its later adapter task. Voronoi may temporarily use the existing model with an explicit resource error rather than silently clipped context; its global-state adapter comes later. Do not claim40k performance merely because memory is bounded.

## Acceptance

No pair of full-frame uint16 pingpong.resize(width*height*channels) may remain in applyGrain. A context-probe model must receive post-base original for C in A(original), B(composite), C(original), including zero-margin models. Tiny mixed stacks rendered with tile64/127/512 must have identical final UNORM samples in added fixtures. Checkpoints must be invariant to storage tile size. Report unexecuted tests as NOT RUN.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: mock models/stores and existing core image fixtures; no GUI launch.

## Risk

Replacing pass storage can change old arithmetic order. Tests must pin stage order, rounding locations and original-context identity separately, not only visual similarity.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 13: Remove silent halo clipping and preflight every model window

Depends on: 12, 2

Confidence: **CONFIRMED**

Scope: **REPAIR — support contract and resource limits**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/core/pipeline.cpp` — snapshot lines 219–224
- `src/core/pipeline.h`
- `src/grain/grain_model.h` — snapshot lines 43–61
- `src/core/resource_limits.h (new)`
- `tests/grain_tests.cpp`

**Shared-file coordination:** `src/core/pipeline.cpp` also appears in Tasks 2, 3, 8, 9, 10, 12, 18, 21, 26, 27; `src/core/pipeline.h` also appears in Tasks 2, 10, 12, 21; `src/core/resource_limits.h` also appears in Tasks 2; `tests/grain_tests.cpp` also appears in Tasks 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 14, 15, 16, 17, 18, 19, 20, 21, 25, 26, 27, 28, 29, 30, 31, 32, 33, 35, 37, 38, 43, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I022, I023, I024, I025, I026, I084, I085, I086, I087, I088, I089, I090, I091, I092, I093, I094, I095, I096, I097, I098, I103, I104, I105, I106, I107, I108, I109, I110, I111, I112, I113, I120, I121, I131, I132, I133, I134, I135, I136. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

stackMargin caps every model request at 512. Voronoi with default adaptive spacing16, iterations8, Auto max4 requests612. The cap is not an optimisation: it violates the model input contract. Removing it without a budget would trade seams for huge allocations.

## Evidence

`src/core/pipeline.cpp:219–224`
```cpp
219: int stackLumaMargin(const GrainStack& stack, int64_t imageWidth) {
220:     int m = 0;
221:     for (const GrainLayer& layer : stack.layers)
222:         if (layer.enabled && layer.model && layer.opacity > 0.0f)
223:             m = std::max(m, layer.model->lumaMarginFor(imageWidth));
224:     return std::min(m, 512);
```

`src/grain/voronoi_stipple.cpp:72–75`
```cpp
72: int VoronoiStipple::lumaMarginFor(int64_t /*imageWidth*/) const {
73:     const double m = effIterations_ * kConePerIter * p_.spacing +
74:                      2.0 * p_.spacing + maxR_;
75:     return static_cast<int>(std::ceil(std::min(m, double(kMarginCap))));
```

`src/grain/grain_model.h:43–61`
```cpp
43:     // Neighborhood models (e.g. halation's highlight blur) return the
44:     // padding they need around the region, in region pixels. The pipeline
45:     // then supplies edge-clamped luma of the *input image* with that
46:     // margin; margin-0 models receive the running composite's luma instead.
47:     virtual int lumaMarginFor(int64_t /*imageWidth*/) const { return 0; }
48: 
49:     // Models that sample the input image's *color* (e.g. pointillist marks
50:     // picking up paint from the photo) return true; the pipeline then fills
51:     // RenderRegion::colorCtx. Only honored for models with a luma margin.
52:     virtual bool wantsColorContext() const { return false; }
53: 
54:     // lumaEnc: encoded (display-gamma) luma. Margin 0: width*height values,
55:     // stride = width. Margin m: lumaEnc points at the padded plane's top
56:     // left, i.e. pixel (x0-m, y0-m); the sample for region pixel (x, y) is
57:     // lumaEnc[(y+m)*lumaStride + (x+m)].
58:     // out: width*height*3 signed grain values (RGB order). Models writing
59:     // monochrome grain replicate across the three channels.
60:     virtual void render(const RenderRegion& r, const float* lumaEnc,
61:                         float* out) const = 0;
```

## Expected vs actual

**Expected:** A model receives all declared context, or rendering fails before allocating/writing with required-resource details.

**Actual, per source:** Requested context above 512 is silently discarded.

## Change

Make support arithmetic64-bit checked and remove the hardcoded512 clamp from generic planning. Add a preflight estimating padded colour/luma planes, model workspace, number of concurrent workers, row bands, source/cache storage and scratch disk. Choose tile/workers within configured limits; refuse when one minimum legal tile plus support cannot fit. Validate nonnegative model margins and report the offending layer/type/parameters. Require model render adapters to assert supplied margin>=declared support. Keep true-image-edge clamping; never clamp at an internal tile boundary. This task does not certify Voronoi’s current claimed light cone, which is separately replaced.

## Acceptance

A mock margin612 model must receive612, not512. A mock margin4000 under a deliberately tiny budget must fail before destination creation, with requested bytes in the error. No generic min(m, 512) may remain. Non-square40k-edge shapes must not be rejected merely for their long edge. Add arithmetic-only 40k² budget tests.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: support-contract probes and resource arithmetic; no large allocation or app launch, NOT RUN.

## Risk

Some formerly accepted settings will correctly fail under a low resource budget until the global iterative solver is integrated. Never silently reduce iterations, radius or output dimensions to pass preflight.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 14: Keep each convolution kernel independent of other layers margins

Depends on: 13

Confidence: **CONFIRMED**

Scope: **REPAIR — neighbourhood coupling**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/grain/halation.cpp` — snapshot lines 23–36
- `src/grain/clarity.cpp` — snapshot lines 19–32
- `src/grain/high_pass.cpp` — snapshot lines 9–39
- `tests/grain_tests.cpp`

**Shared-file coordination:** `tests/grain_tests.cpp` also appears in Tasks 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 15, 16, 17, 18, 19, 20, 21, 25, 26, 27, 28, 29, 30, 31, 32, 33, 35, 37, 38, 43, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

## Context

Halation, Clarity and High Pass bound their kernel by the supplied shared margin, not consistently by their own capped support. A different layer requesting a larger shared margin can therefore change the first layer’s actual convolution extent. Blur already limits itself to its own support.

## Evidence

`src/grain/halation.cpp:23–36`
```cpp
23: int Halation::lumaMarginFor(int64_t imageWidth) const {
24:     // 3 sigma of the Gaussian, sigma = radius/2.
25:     float sigma = radiusPxFor(imageWidth) * 0.5f;
26:     return std::clamp(static_cast<int>(std::ceil(3.0f * sigma)), 4, 384);
27: }
28: 
29: void Halation::render(const RenderRegion& r, const float* lumaEnc,
30:                       float* out) const {
31:     const int w = r.width, h = r.height;
32:     const int m = r.lumaMargin;
33:     const int stride = r.lumaStride > 0 ? r.lumaStride : w;
34: 
35:     float sigma = radiusPxFor(r.imageWidth) * 0.5f;
36:     int K = std::clamp(static_cast<int>(std::ceil(3.0f * sigma)), 1, std::max(m, 1));
```

`src/grain/clarity.cpp:19–32`
```cpp
19: int Clarity::lumaMarginFor(int64_t imageWidth) const {
20:     float sigma = radiusPxFor(imageWidth) * 0.5f;
21:     return std::clamp(static_cast<int>(std::ceil(3.0f * sigma)), 4, 384);
22: }
23: 
24: void Clarity::render(const RenderRegion& r, const float* lumaEnc,
25:                      float* out) const {
26:     const int w = r.width, h = r.height;
27:     const int m = r.lumaMargin;
28:     const int stride = r.lumaStride > 0 ? r.lumaStride : w;
29: 
30:     float sigma = radiusPxFor(r.imageWidth) * 0.5f;
31:     int K = std::clamp(static_cast<int>(std::ceil(3.0f * sigma)), 1,
32:                        std::max(m, 1));
```

`src/grain/high_pass.cpp:9–39`
```cpp
9: HighPassLayer::HighPassLayer(HighPassParams p) : p_(p) {
10:     p_.radius = std::clamp(p_.radius, 0.1f, 250.0f);
11: }
12: 
13: int HighPassLayer::lumaMarginFor(int64_t /*imageWidth*/) const {
14:     // 3 sigma of gaussian support, sigma = radius/2.
15:     return std::min(256, static_cast<int>(std::ceil(p_.radius * 1.5f)) + 1);
16: }
17: 
18: void HighPassLayer::render(const RenderRegion& r, const float* /*lumaEnc*/,
19:                            float* out) const {
20:     const int w = r.width, h = r.height;
21:     const int m = r.lumaMargin;
22:     const int stride = r.lumaStride;
23:     const float* ctx = r.colorCtx;
24:     if (!ctx || m <= 0) { // no context: emit silence (identity under blend)
25:         std::fill(out, out + static_cast<size_t>(w) * h * 3, 0.0f);
26:         return;
27:     }
28: 
29:     const float sigma = std::max(0.4f, p_.radius * 0.5f);
30:     const int k = std::min(m, static_cast<int>(std::ceil(sigma * 3.0f)));
31:     std::vector<float> kern(static_cast<size_t>(k) + 1);
32:     float norm = 0.0f;
33:     for (int i = 0; i <= k; ++i) {
34:         kern[static_cast<size_t>(i)] =
35:             std::exp(-0.5f * (static_cast<float>(i) / sigma) *
36:                      (static_cast<float>(i) / sigma));
37:         norm += kern[static_cast<size_t>(i)] * (i == 0 ? 1.0f : 2.0f);
38:     }
39:     for (float& v : kern) v /= norm;
```

## Expected vs actual

**Expected:** Holding one model and its pixels fixed, providing extra valid halo must not change its result.

**Actual, per source:** At large radius/width, a model can consume additional taps simply because a neighbouring layer raises the common margin.

## Change

Extract each model’s ownKernelRadius(imageWidth, renderScale) and use the same radius in lumaMarginFor and render. Validate supplied support>=required; never enlarge the kernel to use surplus context. Preserve the existing per-model caps and sigma formula; whether those caps should be removed is a design question, not part of this repair. Apply the same local rule to hidden base Clarity. Do not modify blur kernels, response, tint or blending.

## Acceptance

For each affected model add a fixture rendering identical core pixels with exact required halo and with 100 extra pixels of identical surrounding source; outputs must match bit-for-bit under the same backend. Static review must find kernel extent derived from own support, with supplied margin used only for indexing/validation. Preserve default-radius expected formulae.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: small neighbourhood fixtures; choose a width/radius that previously hit the own cap. NOT RUN.

## Risk

Previously margin-coupled presets can change when corrected. Normal uncapped/default settings should retain the same arithmetic.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 15: Bound Physical Grain sampling and round coordinates globally

Depends on: 13

Confidence: **CONFIRMED**

Scope: **REPAIR — deterministic physical sampling**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/grain/physical_grain.cpp` — snapshot lines 44–46, 75–87, 134–141
- `src/core/rng.h` — snapshot lines 55–59
- `tests/grain_tests.cpp`

**Shared-file coordination:** `tests/grain_tests.cpp` also appears in Tasks 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 18, 19, 20, 21, 25, 26, 27, 28, 29, 30, 31, 32, 33, 35, 37, 38, 43, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I022, I023, I024, I025, I026. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

Physical Grain declares3σ Gaussian filter support but samples Pcg32::gaussian without truncating at 3σ. That RNG has a finite24-bit uniform minimum, giving a maximum Gaussian magnitude below 6σ. It also rounds a coordinate after subtracting the tile origin: lround(-.5)=-1 but lround(.5)=1, which is not invariant under integer translation.

## Evidence

`src/grain/physical_grain.cpp:44–46`
```cpp
44:     // The Gaussian the field is viewed through reaches ~3 sigma (output px),
45:     // and a grain up to rm away (input px) can still cover the sample point.
46:     return static_cast<int>(std::ceil(3.0f * p_.filterSigma + rm)) + 2;
```

`src/grain/physical_grain.cpp:75–87`
```cpp
75:     // Encoded luma at a point given in region-raster coordinates, clamped
76:     // into the padded plane.
77:     auto lumaRegion = [&](float rx, float ry) {
78:         int xi = static_cast<int>(std::lround(rx));
79:         int yi = static_cast<int>(std::lround(ry));
80:         xi = std::clamp(xi, -m, w - 1 + m);
81:         yi = std::clamp(yi, -m, h - 1 + m);
82:         return lumaEnc[static_cast<size_t>(yi + m) * stride + (xi + m)];
83:     };
84:     // ...and at a point given in full-resolution input coordinates.
85:     auto lumaInput = [&](float ix, float iy) {
86:         return lumaRegion(ix * s - static_cast<float>(r.x0),
87:                           iy * s - static_cast<float>(r.y0));
```

`src/grain/physical_grain.cpp:134–141`
```cpp
134:             Pcg32 pr(hashCoords(p_.seed, gx, gy, 91));
135:             int hits = 0;
136:             for (int k = 0; k < n; ++k) {
137:                 const float ox = p_.filterSigma * pr.gauss();
138:                 const float oy = p_.filterSigma * pr.gauss();
139:                 const float px = (static_cast<float>(gx) + 0.5f + ox) / s;
140:                 const float py = (static_cast<float>(gy) + 0.5f + oy) / s;
141:                 if (covered(px, py)) ++hits;
```

`src/core/rng.h:55–59`
```cpp
55:     float gauss() {
56:         float u1 = (static_cast<float>(next() >> 8) + 1.0f) * (1.0f / 16777217.0f);
57:         float u2 = static_cast<float>(next() >> 8) * (1.0f / 16777216.0f);
58:         return std::sqrt(-2.0f * std::log(u1)) *
59:                std::cos(6.28318530717958647692f * u2);
```

## Expected vs actual

**Expected:** Declared halo includes every possible sampled source coordinate, and one global sample selects the same pixel across different tile origins.

**Actual, per source:** The support formula omits possible offsets beyond3σ; tile-local ties can select different source pixels.

## Change

Keep the RNG stream unchanged. Define a conservative six-sigma filter support from the actual Pcg32 uniform domain; include the capped maximum grain radius, lattice-cell sampling offset, rounding guard and renderScale conversion in a shared support helper. Express global sample→nearest-pixel rounding before subtracting region origin. Use double for this coordinate conversion, then checked int64 indices, and clamp only to the true image domain through supplied context. Do not clamp Gaussian draws to 3σ or replace hashes, as that changes the noise field. Document the finite-RNG bound mathematically.

## Acceptance

Pure coordinate assertions: a global0.5 sample must choose the same global integer under region origins0 and 1; include negative padded coordinates and exact halves. Support helper must cover6σ+maximum grain reach at sigma4 and wide image dimensions. Test exact tile partitions for physical grain with varying luma, not only constant input. The rng.h sampling implementation must remain unchanged.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: pure rounding/support tests plus existing physical-grain invariance fixtures; NOT RUN.

## Risk

Correcting half-tie sampling changes only affected density lookups but can alter stochastic outcomes. Pin global-coordinate semantics explicitly rather than preserving tile-local errors.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 16: Extract Voronoi cell-state iteration without changing its arithmetic

Depends on: 1, 5

Confidence: **CONFIRMED**

Scope: **REWRITE — iterative solver seam, extraction only**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/grain/voronoi_stipple.cpp` — snapshot lines 115–139, 265–282, 384–398, 443–461
- `src/grain/voronoi_solver.h (new)`
- `src/grain/voronoi_solver.cpp (new)`
- `tests/grain_tests.cpp`
- `CMakeLists.txt`

**Shared-file coordination:** `src/grain/voronoi_stipple.cpp` also appears in Tasks 5, 18; `src/grain/voronoi_solver.h` also appears in Tasks 17; `src/grain/voronoi_solver.cpp` also appears in Tasks 18; `tests/grain_tests.cpp` also appears in Tasks 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 17, 18, 19, 20, 21, 25, 26, 27, 28, 29, 30, 31, 32, 33, 35, 37, 38, 43, 52; `CMakeLists.txt` also appears in Tasks 1, 4, 5, 6, 9, 10, 11, 17, 18, 33, 37, 38, 39, 45, 50. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I084, I085, I086, I087, I088, I089, I090, I091, I092, I093, I094, I095, I096, I097, I098. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

Voronoi is the only bounded iterative Grain Studio model. Its CPU solver uses per-home-cell slots, synchronous state swaps, hashed sample streams and a final mass pass. It currently recreates that entire solver inside every padded output region. No reaction–diffusion model is registered in Grain Studio.

## Evidence

`src/grain/voronoi_stipple.cpp:115–139`
```cpp
115:     // Site cells covering the padded window (global cell indices).
116:     const int64_t cx0 = static_cast<int64_t>(std::floor(px0 / s)) - 1;
117:     const int64_t cy0 = static_cast<int64_t>(std::floor(py0 / s)) - 1;
118:     const int64_t cx1 = static_cast<int64_t>(std::floor((px0 + pw) / s)) + 1;
119:     const int64_t cy1 = static_cast<int64_t>(std::floor((py0 + ph) / s)) + 1;
120:     const int cw = static_cast<int>(cx1 - cx0 + 1);
121:     const int ch = static_cast<int>(cy1 - cy0 + 1);
122:     const size_t nCells = static_cast<size_t>(cw) * ch;
123:     const size_t nSites = nCells * slots;
124: 
125:     // Initial state: slot 0 of every cell holds a hashed-jitter site.
126:     std::vector<double> posX(nSites, 0.0), posY(nSites, 0.0);
127:     std::vector<uint8_t> act(nSites, 0);
128:     for (int cy = 0; cy < ch; ++cy)
129:         for (int cx = 0; cx < cw; ++cx) {
130:             const int64_t gcx = cx0 + cx, gcy = cy0 + cy;
131:             const size_t i =
132:                 (static_cast<size_t>(cy) * cw + cx) * slots;
133:             const double jx =
134:                 (u01(hashCoords(p_.seed, gcx, gcy, 900)) - 0.5) * p_.jitter;
135:             const double jy =
136:                 (u01(hashCoords(p_.seed, gcx, gcy, 901)) - 0.5) * p_.jitter;
137:             posX[i] = (static_cast<double>(gcx) + 0.5 + jx) * s;
138:             posY[i] = (static_cast<double>(gcy) + 0.5 + jy) * s;
139:             act[i] = 1;
```

`src/grain/voronoi_stipple.cpp:265–282`
```cpp
265:     auto sitePass = [&](size_t i, int64_t gcx, int64_t gcy, int slot,
266:                         uint64_t stream, const std::vector<double>& X,
267:                         const std::vector<double>& Y,
268:                         const std::vector<uint8_t>& A) -> SiteStats {
269:         SiteStats st;
270:         st.cx = X[i];
271:         st.cy = Y[i];
272:         if (blankAround(X[i], Y[i])) return st; // pure paper: nothing here
273:         double wsum = 0.0, xsum = 0.0, ysum = 0.0;
274:         double xx = 0.0, xy = 0.0, yy = 0.0;
275:         int hits = 0;
276:         for (int k = 0; k < N; ++k) {
277:             const uint64_t hsh = hashCoords(
278:                 p_.seed, gcx, gcy,
279:                 (stream * kMaxSlots + static_cast<uint64_t>(slot)) * 1024 +
280:                     static_cast<uint64_t>(k));
281:             const double rad = sampleR * std::sqrt(u01(hsh));
282:             const double ang = 2.0 * kPi * u01(splitmix64(hsh));
```

`src/grain/voronoi_stipple.cpp:384–398`
```cpp
384:     for (int it = 1; it <= effIterations_; ++it) {
385:         rebuildBB(posX, posY, act);
386:         std::fill(nextAct.begin(), nextAct.end(), 0);
387:         const double band =
388:             p_.hysteresis / 2.0 + p_.hysteresisDelta * (it - 1);
389:         for (int cy = 0; cy < ch; ++cy)
390:             for (int cx = 0; cx < cw; ++cx) {
391:                 const size_t base =
392:                     (static_cast<size_t>(cy) * cw + cx) * slots;
393:                 for (int sl = 0; sl < slots; ++sl) {
394:                     const size_t i = base + sl;
395:                     if (!act[i]) continue;
396:                     const SiteStats st =
397:                         sitePass(i, cx0 + cx, cy0 + cy, sl,
398:                                  static_cast<uint64_t>(it), posX, posY, act);
```

`src/grain/voronoi_stipple.cpp:443–461`
```cpp
443:         posY.swap(nextY);
444:         act.swap(nextAct);
445:     }
446: 
447:     // Final mass pass at the settled positions -> dot radii.
448:     rebuildBB(posX, posY, act);
449:     for (int cy = 0; cy < ch; ++cy)
450:         for (int cx = 0; cx < cw; ++cx) {
451:             const size_t base = (static_cast<size_t>(cy) * cw + cx) * slots;
452:             for (int sl = 0; sl < slots; ++sl) {
453:                 const size_t i = base + sl;
454:                 if (!act[i]) continue;
455:                 const SiteStats st = sitePass(
456:                     i, cx0 + cx, cy0 + cy, sl,
457:                     static_cast<uint64_t>(effIterations_) + 1, posX, posY,
458:                     act);
459:                 double rad = p_.dotScale * std::sqrt(st.mass / kPi);
460:                 if (rad < minR) rad = 0.0; // highlights stay open
461:                 radius[i] = static_cast<float>(std::min(rad, double(maxR)));
```

## Expected vs actual

**Expected:** One cell iteration and final mass evaluation can read immutable global state through interfaces, independent of the output tile.

**Actual, per source:** Sampling, live-position lookup, iteration storage and rasterisation are closed over local arrays in render().

## Change

Extract SiteState{x, y, active}, CellId{int64 x, y}, up to 4 slots, a read-only SiteAccessor, a global DensityAccessor and solveCell(iteration, CellId, oldState, params). Extract finalMassForCell separately. Preserve CPU double arithmetic, kOff order, hash stream expression, sample order, split slot allocation and synchronous semantics exactly. Replace flattened-index tie breaking with equivalent lexicographic(homeY, homeX, slot) order. blankAround must query complete global source-cell extrema, not assume missing crop cells are blank. Supply an in-memory adapter that reproduces current region-local operation for extraction tests. Do not change GPU code or switch the public renderer yet. Register new .cpp units in the existing appropriate CMake target and retain all current target names. Review target membership statically; do not launch a build.

## Acceptance

Diff review must show the original CPU expressions moved, not algebraically reassociated. Golden analytic/mocked cases pin hashed sample IDs, split free-slot order and tie order. Final mass must use stream iterations+1 even when iterations=0. Solver helper must contain no output-tile origin, no Qt calls and no mutable shared RNG.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: fixed tiny SiteAccessor/DensityAccessor fixtures and extraction parity assertions, NOT RUN.

## Risk

Reordering floating-point accumulation or split allocation changes topology. Keep source expression and loop order; an approximate pixel tolerance is not extraction acceptance.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 17: Store Voronoi generations in bounded global cell pages

Depends on: 11, 16, 2

Confidence: **CONFIRMED**

Scope: **REWRITE — iterative state storage**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/grain/voronoi_state_store.h (new)`
- `src/grain/voronoi_state_store.cpp (new)`
- `src/grain/voronoi_solver.h (new)`
- `tests/grain_tests.cpp`
- `CMakeLists.txt`

**Shared-file coordination:** `src/grain/voronoi_state_store.h` also appears in Tasks 18; `src/grain/voronoi_solver.h` also appears in Tasks 16; `tests/grain_tests.cpp` also appears in Tasks 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 18, 19, 20, 21, 25, 26, 27, 28, 29, 30, 31, 32, 33, 35, 37, 38, 43, 52; `CMakeLists.txt` also appears in Tasks 1, 4, 5, 6, 9, 10, 11, 16, 18, 33, 37, 38, 39, 45, 50. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

## Context

Dependencies provide a global cell solver with SiteState and lexicographic CellId, and a bounded scratch-file pattern. Adaptive mode has four site slots per spacing cell; at spacing4 a 40k² image has about100 million home cells before padding. Two full site-state generations cannot be assumed to fit RAM.

## Evidence

`src/grain/voronoi_stipple.cpp:123–128`
```cpp
123:     const size_t nSites = nCells * slots;
124: 
125:     // Initial state: slot 0 of every cell holds a hashed-jitter site.
126:     std::vector<double> posX(nSites, 0.0), posY(nSites, 0.0);
127:     std::vector<uint8_t> act(nSites, 0);
128:     for (int cy = 0; cy < ch; ++cy)
```

`src/grain/voronoi_stipple.cpp:382–385`
```cpp
382:     std::vector<double> nextX(nSites), nextY(nSites);
383:     std::vector<uint8_t> nextAct(nSites);
384:     for (int it = 1; it <= effIterations_; ++it) {
385:         rebuildBB(posX, posY, act);
```

## Expected vs actual

**Expected:** Previous and next generations have bounded page caches and independent immutable/mutable ownership during an iteration.

**Actual, per source:** Current position/active/bounds/next arrays scale with every cell in each padded render region.

## Change

Implement VoronoiStateStore with checked64-bit home-cell addressing, up to 4 fixed-order slots, bounded cached pages and unique RAII scratch files. An old generation is read-only; next writes are disjoint by home cell and become visible only after an explicit generation swap. Store final radius with state or in a separate bounded plane. Define on-disk numeric layout explicitly rather than writing padded C++ structs. Support deterministic procedural initial state without filling a giant RAM vector. Do not implement solver scheduling or rasterisation in this task. Register new .cpp units in the existing appropriate CMake target and retain all current target names. Review target membership statically; do not launch a build.

## Acceptance

Fake-file tests must round-trip cells with negative home indices, page-edge cells and offsets>4 GiB; no next-generation write may be readable through old-generation accessor before swap. Resource estimates must account for both generations and caches. Source must use bounded pages, not nCells-sized state vectors.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: store and generation-isolation tests without image processing; NOT RUN.

## Risk

Serialization padding/endian assumptions can corrupt state. Use explicit scalar serialization and same-machine exact float/double round trips; do not promise cross-platform solver bit identity.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 18: Solve Voronoi globally once and rasterise independent output tiles

Depends on: 16, 17, 12, 13

Confidence: **CONFIRMED**

Scope: **REWRITE — iterative execution integration**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/grain/voronoi_stipple.cpp` — snapshot lines 18–28, 60–75, 360–371, 447–461
- `src/grain/voronoi_solver.cpp (new)`
- `src/grain/voronoi_state_store.h (new)`
- `src/core/pipeline.cpp`
- `tests/grain_tests.cpp`
- `CMakeLists.txt`

**Shared-file coordination:** `src/grain/voronoi_stipple.cpp` also appears in Tasks 5, 16; `src/grain/voronoi_solver.cpp` also appears in Tasks 16; `src/grain/voronoi_state_store.h` also appears in Tasks 17; `src/core/pipeline.cpp` also appears in Tasks 2, 3, 8, 9, 10, 12, 13, 21, 26, 27; `tests/grain_tests.cpp` also appears in Tasks 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 19, 20, 21, 25, 26, 27, 28, 29, 30, 31, 32, 33, 35, 37, 38, 43, 52; `CMakeLists.txt` also appears in Tasks 1, 4, 5, 6, 9, 10, 11, 16, 17, 33, 37, 38, 39, 45, 50. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I084, I085, I086, I087, I088, I089, I090, I091, I092, I093, I094, I095, I096, I097, I098. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

The current model requests min(2800, nEffective*4.5*spacing+2*spacing+resolvedMaxRadius), silently reduces requested iterations to fit that cap, and is further clipped to 512 by the old pipeline. The linear4.5-per-step claim is not a proven dependency bound for cumulatively drifting home-cell sites plus a final mass pass. Use the global synchronous solver and bounded state store provided by dependencies.

## Evidence

`src/grain/voronoi_stipple.cpp:18–28`
```cpp
18: constexpr double kPi = 3.14159265358979323846;
19: // Sampling disc radius in spacings: must reach anywhere the site's cell
20: // can extend.
21: constexpr double kSampleReach = 1.6;
22: // Per-iteration site movement clamp, in spacings — bounds the light cone.
23: // Split children are placed within the same clamp of their parent.
24: constexpr double kMoveClamp = 0.7;
25: // Data distance one iteration adds to the cone, in spacings: movement +
26: // sampling reach + candidate ring. Used by lumaMarginFor.
27: constexpr double kConePerIter = 4.5;
28: constexpr int kMarginCap = 2800;
```

`src/grain/voronoi_stipple.cpp:60–75`
```cpp
60:     maxR_ = p_.maxRadius > 0 ? p_.maxRadius : autoMax;
61:     // Effective iterations must fit the margin cap so the cone is always
62:     // fully inside the padded window (a global constant — every tile
63:     // resolves the same value, keeping the field pure).
64:     const double perIter = kConePerIter * p_.spacing;
65:     const double fixed = 2.0 * p_.spacing + maxR_;
66:     effIterations_ = std::min(
67:         p_.iterations,
68:         static_cast<int>(std::floor((kMarginCap - fixed) / perIter)));
69:     effIterations_ = std::max(effIterations_, 0);
70: }
71: 
72: int VoronoiStipple::lumaMarginFor(int64_t /*imageWidth*/) const {
73:     const double m = effIterations_ * kConePerIter * p_.spacing +
74:                      2.0 * p_.spacing + maxR_;
75:     return static_cast<int>(std::ceil(std::min(m, double(kMarginCap))));
```

`src/grain/voronoi_stipple.cpp:360–371`
```cpp
360:     };
361:     auto clampMove = [&](double fromX, double fromY, double toX, double toY,
362:                          double* oX, double* oY) {
363:         double dx = toX - fromX, dy = toY - fromY;
364:         const double len = std::sqrt(dx * dx + dy * dy);
365:         const double lim = kMoveClamp * s;
366:         if (len > lim) {
367:             dx *= lim / len;
368:             dy *= lim / len;
369:         }
370:         *oX = fromX + dx;
371:         *oY = fromY + dy;
```

`src/grain/voronoi_stipple.cpp:447–461`
```cpp
447:     // Final mass pass at the settled positions -> dot radii.
448:     rebuildBB(posX, posY, act);
449:     for (int cy = 0; cy < ch; ++cy)
450:         for (int cx = 0; cx < cw; ++cx) {
451:             const size_t base = (static_cast<size_t>(cy) * cw + cx) * slots;
452:             for (int sl = 0; sl < slots; ++sl) {
453:                 const size_t i = base + sl;
454:                 if (!act[i]) continue;
455:                 const SiteStats st = sitePass(
456:                     i, cx0 + cx, cy0 + cy, sl,
457:                     static_cast<uint64_t>(effIterations_) + 1, posX, posY,
458:                     act);
459:                 double rad = p_.dotScale * std::sqrt(st.mass / kPi);
460:                 if (rad < minR) rad = 0.0; // highlights stay open
461:                 radius[i] = static_cast<float>(std::min(rad, double(maxR)));
```

## Expected vs actual

**Expected:** Exact output uses the requested0…12 iterations, one fixed global state domain and final mass pass, then tile-independent rasterisation.

**Actual, per source:** Effective iterations can be9 when UI requests12; each output region reconstructs an independently bounded solve with insufficiently guaranteed context.

## Change

Add an exact Voronoi stage adapter to executeRenderPlan. For full-resolution exact CPU use a fixed global home-cell domain covering the image plus conservative padding H=ceil(R+4+s*(n+2)*(6+0.7*n)), with s=spacing, R=resolvedMaxRadius, n=requested iterations. This is a deliberately loose sufficient bound, not the current minimum: a site drifts at most(.5+.7n)s from its home center; a sample adds1.6s; candidate home-center reach adds2.5s; there are at most n+1 state-dependency edges including final mass, and source-cell extrema add at most3.5+.7n spacings. The stated H exceeds that sum. Preserve current finite-neighbour algorithm; do not claim it finds the globally nearest of all sites. Clamp density at true image edges, never state-page edges. Run all n synchronous generations using the global store, then final mass. Build a bounded, deterministic final-site spatial index and render tiles in fixed candidate order. Remove silent effIterations reduction from exact execution. Keep GPU/decimated preview explicitly approximate and separate. Do not allocate an image-sized padded float window of width2H for this global solve. Register new .cpp units in the existing appropriate CMake target and retain all current target names. Review target membership statically; do not launch a build.

## Acceptance

Arithmetic tests: n8, s16, R4 → H1864; n12, s64, R64 → H12971. Source proof must account for the final mass pass and complete blankAround cells. Exact job key includes source snapshot, parameters, seed and dimensions, not output tile size. Tiny tests compare tile64/127, tile visitation order and 1/2 workers exactly after final quantisation for both placements. Requested12 must execute12, or preflight fail explicitly before output; it may not execute9. NOT RUN.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: pure bound arithmetic, mocked generation counts, and small global-state raster fixtures. Full40k feasibility is a budget proof, not a giant test allocation.

## Risk

This changes formerly crop-dependent Voronoi arrangements. It is a solver-plumbing rewrite, not a promise of matching faulty old tiles. The padding bound is conservative; tighter bounds require a separate proof, not an arbitrary smaller constant.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 19: Replace resident source pixels with an immutable bounded document snapshot

Depends on: 11, 2, 7

Confidence: **CONFIRMED**

Scope: **REWRITE — image-document storage**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/gui/image_document.cpp` — snapshot lines 13–30, 43–60
- `src/gui/image_document.h`
- `src/gui/main_window.cpp` — snapshot lines 3310–3324
- `src/io/image_io.h`
- `tests/grain_tests.cpp`

**Shared-file coordination:** `src/gui/image_document.cpp` also appears in Tasks 20, 21, 25; `src/gui/image_document.h` also appears in Tasks 20, 51; `src/gui/main_window.cpp` also appears in Tasks 21, 22, 23, 24, 25, 32, 34, 36, 37, 40, 41, 42, 44, 45, 46, 50, 51; `src/io/image_io.h` also appears in Tasks 2, 11, 20, 29, 30; `tests/grain_tests.cpp` also appears in Tasks 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 20, 21, 25, 26, 27, 28, 29, 30, 31, 32, 33, 35, 37, 38, 43, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I206, I207, I208, I209, I210, I211, I212, I213, I214, I215, I216, I217, I218, I219, I220, I221, I222, I223, I224, I225, I226, I227, I228, I229, I230, I231, I232, I233, I234, I235. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

ImageDocument stores the entire decoded image as uint16 and rejects more than 150 MP. Preview samples that snapshot, but export later reopens its pathname. Once source pixels are disk-backed, 40k-edge and 40k-square inputs need budget checks rather than a blanket full-RAM assumption.

## Evidence

`src/gui/image_document.cpp:13–30`
```cpp
13:         if (info.width * info.height > 150LL * 1000 * 1000)
14:             throw std::runtime_error(
15:                 "image exceeds 150MP; interactive preview is capped — "
16:                 "use the graingen CLI for export-only workflows");
17: 
18:         std::vector<uint16_t> px(static_cast<size_t>(info.width) *
19:                                  info.height * info.channels);
20:         const int band = 512;
21:         std::vector<float> rows(static_cast<size_t>(info.width) * band *
22:                                 info.channels);
23:         size_t pos = 0;
24:         for (int64_t y = 0; y < info.height; y += band) {
25:             int n = static_cast<int>(std::min<int64_t>(band, info.height - y));
26:             reader->readRows(n, rows.data());
27:             size_t vals = static_cast<size_t>(n) * info.width * info.channels;
28:             for (size_t i = 0; i < vals; ++i)
29:                 px[pos + i] = static_cast<uint16_t>(
30:                     std::clamp(rows[i], 0.0f, 1.0f) * 65535.0f + 0.5f);
```

`src/gui/image_document.cpp:43–60`
```cpp
43: void ImageDocument::crop(int64_t x0, int64_t y0, int w, int h, int step,
44:                          float* dst) const {
45:     const int ch = info_.channels;
46:     for (int y = 0; y < h; ++y) {
47:         int64_t sy = std::clamp<int64_t>(y0 + static_cast<int64_t>(y) * step,
48:                                          0, info_.height - 1);
49:         const uint16_t* srow =
50:             pixels_.data() + static_cast<size_t>(sy) * info_.width * ch;
51:         float* drow = dst + static_cast<size_t>(y) * w * ch;
52:         for (int x = 0; x < w; ++x) {
53:             int64_t sx = std::clamp<int64_t>(
54:                 x0 + static_cast<int64_t>(x) * step, 0, info_.width - 1);
55:             const uint16_t* sp = srow + static_cast<size_t>(sx) * ch;
56:             float* dp = drow + static_cast<size_t>(x) * ch;
57:             for (int c = 0; c < ch; ++c)
58:                 dp[c] = sp[c] * (1.0f / 65535.0f);
59:         }
60:     }
```

`src/gui/main_window.cpp:3310–3324`
```cpp
3310:     auto stack = renderStack();
3311:     auto doc = renderDoc(); // a locked bake exports without re-rendering it
3312:     auto plateStack = stack_; // grain plates always represent the whole look
3313:     busyThreads_.fetch_add(1);
3314:     std::thread([this, doc, stack, plateStack, path, platePath, wopt, wantPlate, openWhenDone] {
3315:         QString err;
3316:         try {
3317:             // Re-stream from disk through the out-of-core pipeline: exports
3318:             // of any size run in bounded memory regardless of the preview.
3319:             auto reader = openReader(doc->path().toStdString());
3320:             const ImageInfo& info = reader->info();
3321:             StagedImageExport stagedImage(path);
3322:             auto writer = openWriter(stagedImage.path().toStdString(), info.width,
3323:                                      info.height, info.channels, wopt);
3324:             ColorManager cm(info.icc, info.channels);
```

## Expected vs actual

**Expected:** Preview, exact rendering and export address one immutable decoded source snapshot with the same ICC, dimensions and decoder options.

**Actual, per source:** Preview uses resident uint16 samples; export may read a later version of the file or a different RAW development.

## Change

Refactor ImageDocument to own a shared immutable RasterStore snapshot in native UNORM16 plus ImageInfo, a monotonic DocumentId and captured decoder metadata. Add openSnapshotReader() and readRect/crop adapters; retain external UI method signatures where possible. Decode sequentially into bounded store pages, quantising8-bit input exactly as value*257. Build the histogram proxy from bounded reads. Remove the 150 MP hard rejection only after preflight covers decoder workspace, snapshot disk, render scratch and cache budgets; keep explicit safe refusal for RAW/full-decode formats that exceed their decoder budget. Never reopen the original path for an export of this snapshot. Do not force all input into8-bit or discard ICC to reduce memory.

## Acceptance

Source must have no pixels_.resize(width*height*channels) in ImageDocument. openSnapshotReader must use the captured store, not path_. A fake source modified after load must not affect an exported snapshot. Arithmetic fixtures must cover40000×1000 and 40000×40000 without real large allocations. Existing8-bit source values must round-trip through native16-bit storage exactly. Label all compiled fixtures NOT RUN.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: mock reader/store lifecycle and image-value fixtures, no GUI launch.

## Risk

Disk and decoder memory become separate limits. A failed load must leave the previous document usable and delete only the new snapshot’s temporary files.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 20: Pass immutable RAW options to each reader instead of mutable globals

Depends on: 19

Confidence: **CONFIRMED**

Scope: **REPAIR — document identity and decode consistency**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/io/image_io.h`
- `src/io/image_io.cpp`
- `src/io/raw_io.cpp` — snapshot lines 25–49
- `src/gui/image_document.cpp`
- `src/gui/image_document.h`
- `src/cli/main.cpp` — snapshot lines 116–123
- `tests/grain_tests.cpp`

**Shared-file coordination:** `src/io/image_io.h` also appears in Tasks 2, 11, 19, 29, 30; `src/io/image_io.cpp` also appears in Tasks 2, 32; `src/gui/image_document.cpp` also appears in Tasks 19, 21, 25; `src/gui/image_document.h` also appears in Tasks 19, 51; `src/cli/main.cpp` also appears in Tasks 2, 26, 33; `tests/grain_tests.cpp` also appears in Tasks 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 21, 25, 26, 27, 28, 29, 30, 31, 32, 33, 35, 37, 38, 43, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I170, I236, I237, I238, I239, I240, I241, I242, I243, I244, I245, I246, I247. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

RawDevelopOptions is protected by a mutex, so this is not an allegation of an unsynchronised data race. The semantic issue is that a later global setting can affect a reopened source while the preview still contains the earlier decode.

## Evidence

`src/io/raw_io.cpp:25–49`
```cpp
25: [[noreturn]] void fail(const std::string& path, const std::string& msg) {
26:     throw std::runtime_error("RAW " + path + ": " + msg);
27: }
28: 
29: RawDevelopOptions g_dev;
30: std::mutex g_devMutex;
31: 
32: class RawReader final : public ImageReader {
33: public:
34:     explicit RawReader(const std::string& path) {
35:         // Heap-allocated: the LibRaw object embeds its full decoder state
36:         // (~0.5MB) by value, which overflows the 512KB default stack of
37:         // macOS worker threads (the GUI export path runs on one).
38:         auto rawPtr = std::make_unique<LibRaw>();
39:         LibRaw& raw = *rawPtr;
40:         // Neutral development into our working space.
41:         raw.imgdata.params.use_camera_wb = 1;  // as-shot white balance
42:         raw.imgdata.params.output_color = 1;   // sRGB primaries
43:         raw.imgdata.params.output_bps = 16;    // 16-bit output
44:         raw.imgdata.params.gamm[0] = 1.0 / 2.4; // sRGB transfer curve
45:         raw.imgdata.params.gamm[1] = 12.92;
46:         raw.imgdata.params.user_qual = 3;      // AHD demosaic
47:         // Highlight recovery: 0 clip, 2 blend (recover), 3 rebuild.
48:         raw.imgdata.params.highlight = rawDevelopOptions().highlightMode;
49: 
```

`src/gui/main_window.cpp:2580–2585`
```cpp
2580:         connect(hl, &QComboBox::currentIndexChanged, this, [this](int i) {
2581:             int m = i == 0 ? 0 : i == 1 ? 2 : 3;
2582:             QSettings().setValue(QStringLiteral("rawHighlight"), m);
2583:             QString rp = doc_ ? doc_->path() : QString();
2584:             if (!rp.isEmpty())
2585:                 QTimer::singleShot(0, this, [this, rp] { openImagePath(rp); });
```

`src/cli/main.cpp:116–123`
```cpp
116:     if (!a.rawHighlight.empty()) {
117:         RawDevelopOptions ro;
118:         ro.highlightMode = a.rawHighlight == "clip"      ? 0
119:                            : a.rawHighlight == "rebuild" ? 3
120:                                                          : 2;
121:         setRawDevelopOptions(ro);
122:     }
123:     auto reader = openReader(a.input);
```

## Expected vs actual

**Expected:** Each source snapshot records the options that produced its pixels; one job cannot change another job’s RAW interpretation.

**Actual, per source:** openReader implicitly samples process-global RAW settings.

## Change

Add ReaderOptions with an explicit RawDevelopOptions member and openReader(path, const ReaderOptions&) overload; pass the options into the RAW reader constructor without rereading global state. Keep the old openReader(path) adapter for CLI/LRE compatibility, resolving defaults once at call entry. ImageDocument captures ReaderOptions and includes them in DocumentId/snapshot identity. GUI QSettings supplies defaults for new documents only; changing a current RAW document is a separate undoable redevelop operation. Keep LibRaw colour/depth defaults otherwise unchanged.

## Acceptance

Tests construct two fake RAW readers with different explicit highlight modes and assert the second does not alter the first. The new explicit path must contain no getRawDevelopOptions lookup after options are captured. Export must consume openSnapshotReader instead of a RAW re-decode. Reject unknown CLI highlight strings instead of defaulting to blend. NOT RUN.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: reader-factory injection and immutable-option tests, no real RAW file or GUI required.

## Risk

LRE and CLI also call openReader. Preserve the one-argument overload and default behavior; do not remove global-default compatibility until their callers are migrated.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 21: Route exact preview and histograms through the export colour and stage path

Depends on: 19, 12, 9, 7, 18

Confidence: **CONFIRMED**

Scope: **REWRITE — preview/export convergence**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/gui/main_window.cpp` — snapshot lines 2951–2955, 3051–3056, 3324–3334, 979–1000
- `src/gui/image_document.cpp`
- `src/core/pipeline.cpp`
- `src/core/pipeline.h`
- `tests/grain_tests.cpp`

**Shared-file coordination:** `src/gui/main_window.cpp` also appears in Tasks 19, 22, 23, 24, 25, 32, 34, 36, 37, 40, 41, 42, 44, 45, 46, 50, 51; `src/gui/image_document.cpp` also appears in Tasks 19, 20, 25; `src/core/pipeline.cpp` also appears in Tasks 2, 3, 8, 9, 10, 12, 13, 18, 26, 27; `src/core/pipeline.h` also appears in Tasks 2, 10, 12, 13; `tests/grain_tests.cpp` also appears in Tasks 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 25, 26, 27, 28, 29, 30, 31, 32, 33, 35, 37, 38, 43, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I156, I157, I158, I159, I160, I161, I162, I163, I164, I165, I166, I167, I168, I169, I206, I207, I208, I209, I210, I211, I212, I213, I214, I215, I216, I217, I218, I219, I220, I221, I222, I223, I224, I225, I226, I227, I228, I229, I230, I231, I232, I233, I234, I235. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

Both GUI rendering paths crop native-profile samples and call BasePointOps/region rendering without ColorManager. Export converts at its real source/output boundaries and keeps intermediate checkpoints in encoded working space. Preview must gain the missing boundary handling while preserving that existing checkpoint rule.

## Evidence

`src/gui/main_window.cpp:2951–2955`
```cpp
2951:                   big.data());
2952:         if (enabled) {
2953:             stack->pointOps.apply(big.data(), bw * bh, ch);
2954:             renderStackOnCrop(big.data(), core, ch, *stack,
2955:                               std::clamp(2 * grow, 256, 1024), 0);
```

`src/gui/main_window.cpp:3051–3056`
```cpp
3051:             doc->crop(v.x0 - grow, ys - grow, bw2, bh2, 1, big.data());
3052:             stack->pointOps.apply(big.data(), bw2 * bh2, ch);
3053:             RenderRegion core{v.x0, ys, static_cast<int>(fw), sh, info.width,
3054:                               info.height};
3055:             renderStackOnCrop(big.data(), core, ch, *stack,
3056:                               std::clamp(2 * grow, 256, 1024), 0);
```

`src/gui/main_window.cpp:3324–3334`
```cpp
3324:             ColorManager cm(info.icc, info.channels);
3325:             PipelineOptions opt;
3326:             opt.progress = [this](int64_t done, int64_t total) {
3327:                 int p = static_cast<int>(100 * done / std::max<int64_t>(1, total));
3328:                 QMetaObject::invokeMethod(
3329:                     this, [this, p] { progress_->setValue(p); },
3330:                     Qt::QueuedConnection);
3331:             };
3332:             applyGrain(*reader, *writer, *stack, cm, opt);
3333:             writer->finish();
3334:             writer.reset();
```

`src/gui/main_window.cpp:979–1000`
```cpp
979: void MainWindow::buildHistProxy() {
980:     histProxy_.clear();
981:     histProxyN_ = 0;
982:     histProxyCh_ = 0;
983:     if (!doc_ || !doc_->isLoaded()) return;
984:     const ImageInfo& info = doc_->info();
985:     const auto& px = doc_->pixels();
986:     const int ch = info.channels;
987:     const int64_t total = info.width * info.height;
988:     const int64_t step = std::max<int64_t>(1, total / 500000);
989:     const int64_t count = (total + step - 1) / step;
990:     histProxy_.resize(static_cast<size_t>(count) * ch);
991:     int64_t k = 0;
992:     for (int64_t i = 0; i < total; i += step) {
993:         const uint16_t* s = px.data() + i * ch;
994:         float* d = histProxy_.data() + k * ch;
995:         for (int c = 0; c < ch; ++c) d[c] = s[c] / 65535.0f;
996:         ++k;
997:     }
998:     histProxyN_ = k;
999:     histProxyCh_ = ch;
1000: }
```

## Expected vs actual

**Expected:** At1:1, exact preview derives its pixels from the same processed source samples, profile handling and checkpoint plan as export; only the final display transform/8-bit display quantisation differs.

**Actual, per source:** Native-profile values are treated as working sRGB in preview/histograms. Crop execution is separately implemented; its working-space checkpoint formula is not itself a demonstrated encoding mismatch.

## Change

Add renderSnapshotRegion(snapshot, plan, Rect64, ExactOptions) using executeRenderPlan/shared cached stage outputs; do not build a second colour pipeline in MainWindow. Keep intermediate checkpoints in encoded working space, with ICC conversion only at the outer source/output boundaries. Exact preview must process in native image coordinates before downsampling, including globally solved Voronoi. Convert result from source output encoding to a defined display-sRGB image and set QImage QColorSpace accordingly; do not merely label native-profile bytes sRGB. Build stage histograms in the same working space/stage order, while retaining the explicit approximate proxy status. Keep draft renderScale/GPU path labelled Draft, never exact. Retire or adapt old applyGrainToRegion through the same checkpoint/colour semantics. Preserve legacy blend math.

## Acceptance

Add core fixtures comparing decoded16-bit TIFF export samples to exact-region samples before the display transform for untagged RGB, valid non-sRGB RGB ICC and gray ICC, at 8/16-bit and 1/3/4 channels where supported. Assert identical stage IDs/checkpoint flags. A counting mock profile transform must show preview does not bypass ICC. Source must attach sRGB colour space only after conversion. Actual display appearance is left to one consolidated owner check in the report; do not run the app.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: shared-render sample comparisons and transform-order tests, NOT RUN. Display-system appearance itself is not statically testable.

## Risk

A cached exact image must be tied to document/profile/stack identity. The following job-identity task adds that gate; do not reuse an old unqualified preview cache.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 22: Invalidate and gate every preview result by immutable document and edit identity

Depends on: 19

Confidence: **CONFIRMED**

Scope: **REPAIR — stale-job races**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/gui/main_window.cpp` — snapshot lines 2926–2936, 2963–2974, 3096–3111
- `src/gui/main_window.h` — snapshot lines 132–144
- `tests/grain_ui_tests.cpp`
- `src/gui/render_job_key.h (new)`

**Shared-file coordination:** `src/gui/main_window.cpp` also appears in Tasks 19, 21, 23, 24, 25, 32, 34, 36, 37, 40, 41, 42, 44, 45, 46, 50, 51; `src/gui/main_window.h` also appears in Tasks 23, 24, 40, 50, 51; `tests/grain_ui_tests.cpp` also appears in Tasks 1, 23, 24, 34, 36, 39, 40, 41, 42, 44, 45, 46, 47, 48, 49, 50, 51, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I206, I207, I208, I209, I210, I211, I212, I213, I214, I215, I216, I217, I218, I219, I220, I221, I222, I223, I224, I225, I226. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

renderGen advances when a new render starts, not when the source or settings first change. An older callback can run during the debounce interval. The refined callback stores its result in cache before all freshness checks, and the cache key lacks document identity.

## Evidence

`src/gui/main_window.cpp:2926–2936`
```cpp
2926:     auto doc = renderDoc();
2927:     auto stack = renderStack();
2928:     const int ch = doc->info().channels;
2929:     const bool enabled = previewEnabled_;
2930:     const uint64_t rev = stackRev_;
2931:     const uint64_t gen = renderGen_.fetch_add(1) + 1;
2932:     busyThreads_.fetch_add(1);
2933: 
2934:     renderLog("draft", v);
2935:     const bool draftMode = v.step > 1 || navRoughDraft;
2936:     std::thread([this, doc, stack, v, ch, gen, rev, enabled, draftMode] {
```

`src/gui/main_window.cpp:2963–2974`
```cpp
2963:         QImage img = toQImage(buf, v.outW, v.outH, ch);
2964:         QMetaObject::invokeMethod(
2965:             this,
2966:             [this, img, v, gen, rev, enabled, draftMode] {
2967:                 rendering_ = false;
2968:                 if (gen == renderGen_.load()) {
2969:                     viewport_->setPreview(img, v);
2970:                     if (enabled) shownRev_ = rev;
2971:                     if (enabled)
2972:                         cacheStore(v, rev, img, v.step == 1 && !draftMode);
2973:                     if (!enabled) {
2974:                         setPreviewLight(
```

`src/gui/main_window.cpp:3096–3111`
```cpp
3096:             QImage img = toQImage(out, outW, outH, ch);
3097:             QMetaObject::invokeMethod(
3098:                 this,
3099:                 [this, img, v, gen, rev] {
3100:                     cacheStore(v, rev, img, true);
3101:                     // Display only if this is still the view on screen —
3102:                     // a newer cache hit may have replaced it without
3103:                     // cancelling this render.
3104:                     if (gen == renderGen_.load() && v == lastReqView_ &&
3105:                         rev == lastReqStackRev_) {
3106:                         viewport_->setPreview(img, v);
3107:                         shownRev_ = rev;
3108:                         viewport_->setOverlay({});
3109:                         setPreviewLight(
3110:                             PreviewLight::Green,
3111:                             QStringLiteral("pixel-perfect (full-res)"));
```

`src/gui/main_window.h:132–144`
```cpp
132:     // Navigation cache: delivered previews keyed by exact view + settings
133:     // revision, so toggling between views (fit <-> 100%) re-renders
134:     // nothing. Invalidated whenever settings change.
135:     struct CachedPreview {
136:         Viewport::View view;
137:         uint64_t rev = 0;
138:         QImage img;
139:         bool exact = false;
140:     };
141:     std::vector<CachedPreview> previewCache_;
142:     CachedPreview* cacheFind(const Viewport::View& v, uint64_t rev);
143:     void cacheStore(const Viewport::View& v, uint64_t rev, const QImage& img,
144:                     bool exact);
```

## Expected vs actual

**Expected:** A result may enter either the viewport or cache only when its document, parameters, view and quality match the current request.

**Actual, per source:** There are source-visible callback interleavings that can publish or cache a result from a superseded request.

## Change

Add immutable RenderJobKey{DocumentId, editRevision, view, quality, decoderRevision} and a monotonic requestEpoch. Increment epoch immediately on source adoption, accepted image-affecting edit, preview toggle and view change, before any timer delay. Capture the key at job submission; compare it before BOTH cacheStore and viewport publication. Include key fields in cache identity. A stale result may be discarded but must still release its worker token. Do not rely solely on a pathname or stack JSON hash. Make the key comparison a pure helper for deterministic tests; do not change image algorithms.

## Acceptance

Pure state-transition fixtures: submit A, accept editB without startingB, finishA → reject; submit documentA then adopt documentB with identical stack/view → rejectA; stale exact result must not enter cache. Every cacheStore call from a render callback must be dominated by the same freshness predicate as publication. No sleeps or actual asynchronous race timing are required for acceptance.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: pure request-key state machine and callback-order fixtures, NOT RUN.

## Risk

Over-invalidating wastes work but is safer than stale pixels. Keep cache hits for identical snapshot/params/view and never conflate draft with exact.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 23: Make GUI render-job completion exception-safe

Depends on: 3, 22

Confidence: **CONFIRMED**

Scope: **REPAIR — asynchronous lifecycle**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/gui/main_window.cpp` — snapshot lines 2936–2955, 3001–3021, 792–796
- `src/gui/main_window.h`
- `tests/grain_ui_tests.cpp`

**Shared-file coordination:** `src/gui/main_window.cpp` also appears in Tasks 19, 21, 22, 24, 25, 32, 34, 36, 37, 40, 41, 42, 44, 45, 46, 50, 51; `src/gui/main_window.h` also appears in Tasks 22, 24, 40, 50, 51; `tests/grain_ui_tests.cpp` also appears in Tasks 1, 22, 24, 34, 36, 39, 40, 41, 42, 44, 45, 46, 47, 48, 49, 50, 51, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

## Context

Draft and accurate preview jobs are detached lambdas capturing this. Their allocations and rendering calls lack the export worker’s outer try/catch, and busyThreads decrements are manually placed. A source/model failure can escape the thread or leave lifecycle bookkeeping incomplete.

## Evidence

`src/gui/main_window.cpp:2936–2955`
```cpp
2936:     std::thread([this, doc, stack, v, ch, gen, rev, enabled, draftMode] {
2937:         // At reduced zoom the grain is generated on the decimated raster
2938:         // (scaled coordinates), a fast preview approximation; at 100%+ the
2939:         // coordinates are exact and the preview matches export bit-for-bit.
2940:         // renderStackOnCrop handles context margins and multi-pass routing.
2941:         RenderRegion core{v.x0 / v.step, v.y0 / v.step, v.outW, v.outH,
2942:                           std::max<int64_t>(1, doc->info().width / v.step),
2943:                           std::max<int64_t>(1, doc->info().height / v.step)};
2944:         core.draft = draftMode;
2945:         core.renderScale = 1.0f / static_cast<float>(v.step);
2946:         int grow = enabled ? stackTotalGrow(*stack, core.imageWidth) : 0;
2947:         int bw = v.outW + 2 * grow, bh = v.outH + 2 * grow;
2948:         std::vector<float> big(static_cast<size_t>(bw) * bh * ch);
2949:         doc->crop(v.x0 - static_cast<int64_t>(grow) * v.step,
2950:                   v.y0 - static_cast<int64_t>(grow) * v.step, bw, bh, v.step,
2951:                   big.data());
2952:         if (enabled) {
2953:             stack->pointOps.apply(big.data(), bw * bh, ch);
2954:             renderStackOnCrop(big.data(), core, ch, *stack,
2955:                               std::clamp(2 * grow, 256, 1024), 0);
```

`src/gui/main_window.cpp:3001–3021`
```cpp
3001: void MainWindow::startAccurateRender(const Viewport::View& v, uint64_t gen,
3002:                                     uint64_t rev) {
3003:     auto doc = renderDoc();
3004:     auto stack = renderStack();
3005:     if (!doc || !stack) return;
3006:     renderLog("refine", v);
3007:     busyThreads_.fetch_add(1);
3008: 
3009:     std::thread([this, doc, stack, v, gen, rev] {
3010:         const ImageInfo& info = doc->info();
3011:         const int ch = info.channels;
3012:         const int step = v.step;
3013:         const int outW = v.outW, outH = v.outH;
3014:         // Full-resolution extent backing the viewport (clamped at edges).
3015:         const int64_t fw = std::min<int64_t>(static_cast<int64_t>(outW) * step,
3016:                                              info.width - v.x0);
3017:         const int grow = stackTotalGrow(*stack, info.width);
3018: 
3019:         std::vector<float> out(static_cast<size_t>(outW) * outH * ch, 0.0f);
3020:         // Full-res rows per slab: bounded memory, multiple of `step` so box
3021:         // averaging never straddles slabs.
```

`src/gui/main_window.cpp:792–796`
```cpp
792: MainWindow::~MainWindow() {
793:     qApp->removeEventFilter(this);
794:     renderGen_.fetch_add(1);
795:     while (busyThreads_.load() > 0)
796:         std::this_thread::sleep_for(std::chrono::milliseconds(10));
```

## Expected vs actual

**Expected:** Every submitted job completes its lifetime token once, posts either a guarded result or guarded error, and cannot terminate the process through an uncaught render exception.

**Actual, per source:** Exception paths are not covered by the manual completion accounting.

## Change

Introduce a scoped job token and a small launchPreviewJob wrapper. Catch exceptions at the thread boundary, including before the first allocation; marshal an error result to the UI using the captured RenderJobKey. Scope guards must decrement worker counts on success, stale discard and failure; handle std::thread creation failure on the calling thread too. Use an owner-bound queued callback/QPointer or equivalent lifetime-safe completion, and replace destructor busy-spin with owned joining/cancellation infrastructure without requiring UI callbacks to complete the join. Do not display modal dialogs from a worker. Do not add per-pixel try/catch.

## Acceptance

Inject an exception before render, during render and before result publication; source-level state-machine tests must prove the busy count returns to its prior value and no success result is emitted. Destruction must not depend on pumping the GUI event loop while waiting for a callback that owns the decrement. Diff must show no unguarded detached preview lambda.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: launcher injection and lifecycle unit fixtures; no running app or timing-based manual race test, NOT RUN.

## Risk

Deadlock is possible when a destructor waits on UI-thread completion. Keep joining/counter release independent of queued UI delivery.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 24: Make locked bakes immutable and bind them to their source snapshot

Depends on: 19, 22, 12, 23

Confidence: **CONFIRMED**

Scope: **REPAIR — wrong-document cache and file collision**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/gui/main_window.cpp` — snapshot lines 1118–1125, 1179–1194, 1223–1253
- `src/gui/main_window.h`
- `tests/grain_ui_tests.cpp`

**Shared-file coordination:** `src/gui/main_window.cpp` also appears in Tasks 19, 21, 22, 23, 25, 32, 34, 36, 37, 40, 41, 42, 44, 45, 46, 50, 51; `src/gui/main_window.h` also appears in Tasks 22, 23, 40, 50, 51; `tests/grain_ui_tests.cpp` also appears in Tasks 1, 22, 23, 34, 36, 39, 40, 41, 42, 44, 45, 46, 47, 48, 49, 50, 51, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I206, I207, I208, I209, I210, I211, I212, I213, I214, I215, I216, I217, I218, I219, I220, I221, I222, I223, I224, I225, I226. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

The bake destination is a fixed locked_bake.tif. The completion callback checks a prefix digest but not the captured source document. Opening another image with the same stack while a bake is in flight can make that digest still match. Reusing a fixed path also permits cache/export readers to race replacement.

## Evidence

`src/gui/main_window.cpp:1118–1125`
```cpp
1118: std::string MainWindow::prefixDumpFor(int lastIncl) const {
1119:     json j = stackJson();
1120:     json layers = j.value("grainLayers", json::array());
1121:     json arr = json::array();
1122:     for (int i = 0; i <= lastIncl && i < static_cast<int>(layers.size()); ++i)
1123:         arr.push_back(layers[i]);
1124:     j["grainLayers"] = arr;
1125:     return j.dump();
```

`src/gui/main_window.cpp:1179–1194`
```cpp
1179:         return;
1180:     }
1181:     const QString bakePath =
1182:         QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) +
1183:         QStringLiteral("/locked_bake.tif");
1184:     QDir().mkpath(QFileInfo(bakePath).absolutePath());
1185:     discardLock({}); // any previous bake is superseded
1186:     baking_.store(true);
1187:     setPreviewLight(PreviewLight::Amber,
1188:                     QStringLiteral("baking locked render…"), 0);
1189:     auto doc = doc_;
1190:     busyThreads_.fetch_add(1);
1191:     std::thread([this, doc, bakeStack, bakePath, prefixJson, layerIndex] {
1192:         QString err;
1193:         try {
1194:             auto reader = openReader(doc->path().toStdString());
```

`src/gui/main_window.cpp:1223–1253`
```cpp
1223:             [this, err, bakePath, prefixJson, layerIndex] {
1224:                 baking_.store(false);
1225:                 if (!err.isEmpty()) {
1226:                     setPreviewLight(PreviewLight::Red,
1227:                                     QStringLiteral("lock bake failed"));
1228:                     statusBar()->showMessage(
1229:                         QStringLiteral("Lock bake failed: %1").arg(err),
1230:                         8000);
1231:                     return;
1232:                 }
1233:                 // The stack may have changed while baking — a stale bake
1234:                 // must never install itself.
1235:                 if (prefixDumpFor(layerIndex) != prefixJson) {
1236:                     statusBar()->showMessage(
1237:                         QStringLiteral(
1238:                             "Layers changed during bake — lock discarded"),
1239:                         6000);
1240:                     schedulePreview();
1241:                     return;
1242:                 }
1243:                 auto baked = std::make_shared<ImageDocument>();
1244:                 QString derr;
1245:                 if (!baked->load(bakePath, &derr)) {
1246:                     setPreviewLight(PreviewLight::Red,
1247:                                     QStringLiteral("lock bake failed"));
1248:                     return;
1249:                 }
1250:                 lockedLayer_ = layerIndex;
1251:                 lockedPrefixJson_ = prefixJson;
1252:                 bakedDoc_ = std::move(baked);
1253:                 rebuildSuffixStack();
```

## Expected vs actual

**Expected:** A locked bake is an immutable optimisation of one exact source+prefix; it never changes the meaning of Original input or aliases another job’s file.

**Actual, per source:** The cache key excludes source identity and multiple jobs target the same pathname.

## Change

Use a unique RAII scratch artifact per bake and key it by DocumentId, decoder options, canonical prefix, colour policy and look version. Completion must match the live key before installation. Store the immutable stage output together with its immutable post-base original source reference; suffix layers selecting Original must still read the original, not the baked composite. Prefer RasterStore-backed stage-cache reuse to lossy TIFF re-import; where a TIFF compatibility cache is retained, apply exactly the planner’s checkpoint rule and no extra quantisation. Never overwrite an artifact still owned by an export or preview. Clean stale bakes by ownership release, not by deleting a global filename.

## Acceptance

Mock sequence bake(docA, prefixP), open(docB, prefixP), completeA must refuse installation. Two simultaneous bakes must have different artifact identities/paths. A suffix Original-context probe must receive the original snapshot even with the prefix locked. Unlocked versus locked plan results must be equal in added small fixtures. No literal locked_bake.tif may remain as a shared mutable destination.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: keys, ownership and stage-context fixtures, NOT RUN.

## Risk

Locking must remain a cache operation, not a new rendering look. Explicitly test no extra profile conversion/quantisation at the cache boundary.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 25: Use one ceiling-division geometry contract for draft edge pixels

Depends on: 2

Confidence: **CONFIRMED**

Scope: **REPAIR — incomplete decimated edge**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/gui/main_window.cpp` — snapshot lines 2939–2955
- `src/gui/viewport.cpp` — snapshot lines 85–95
- `src/gui/image_document.cpp`
- `src/core/image_geometry.h (new)`
- `tests/grain_tests.cpp`

**Shared-file coordination:** `src/gui/main_window.cpp` also appears in Tasks 19, 21, 22, 23, 24, 32, 34, 36, 37, 40, 41, 42, 44, 45, 46, 50, 51; `src/gui/image_document.cpp` also appears in Tasks 19, 20, 21; `tests/grain_tests.cpp` also appears in Tasks 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 26, 27, 28, 29, 30, 31, 32, 33, 35, 37, 38, 43, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I206, I207, I208, I209, I210, I211, I212, I213, I214, I215, I216, I217, I218, I219, I220, I221, I222, I223, I224, I225, I226. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

Viewport output dimensions use ceiling coverage. startRender computes coarse full-image dimensions using integer floor division by the decimation step. When dimensions are not divisible by step, a final row or column belongs to the sampled preview but can fall outside the rendering geometry.

## Evidence

`src/gui/viewport.cpp:85–95`
```cpp
85:     v.y0 = std::clamp<int64_t>(static_cast<int64_t>(centerY_ - v.srcH / 2.0), 0,
86:                                maxY0);
87:     // Snap the origin: coarse grid in the interior (grid is a step
88:     // multiple, so decimation rasters stay display-exact); at the image
89:     // edges only step-align, or the snap would uncover the edge itself.
90:     v.x0 -= (v.x0 > 0 && v.x0 < maxX0) ? v.x0 % gridX : v.x0 % v.step;
91:     v.y0 -= (v.y0 > 0 && v.y0 < maxY0) ? v.y0 % gridY : v.y0 % v.step;
92:     v.outW = static_cast<int>((v.srcW + v.step - 1) / v.step);
93:     v.outH = static_cast<int>((v.srcH + v.step - 1) / v.step);
94:     return v;
95: }
```

`src/gui/main_window.cpp:2939–2955`
```cpp
2939:         // coordinates are exact and the preview matches export bit-for-bit.
2940:         // renderStackOnCrop handles context margins and multi-pass routing.
2941:         RenderRegion core{v.x0 / v.step, v.y0 / v.step, v.outW, v.outH,
2942:                           std::max<int64_t>(1, doc->info().width / v.step),
2943:                           std::max<int64_t>(1, doc->info().height / v.step)};
2944:         core.draft = draftMode;
2945:         core.renderScale = 1.0f / static_cast<float>(v.step);
2946:         int grow = enabled ? stackTotalGrow(*stack, core.imageWidth) : 0;
2947:         int bw = v.outW + 2 * grow, bh = v.outH + 2 * grow;
2948:         std::vector<float> big(static_cast<size_t>(bw) * bh * ch);
2949:         doc->crop(v.x0 - static_cast<int64_t>(grow) * v.step,
2950:                   v.y0 - static_cast<int64_t>(grow) * v.step, bw, bh, v.step,
2951:                   big.data());
2952:         if (enabled) {
2953:             stack->pointOps.apply(big.data(), bw * bh, ch);
2954:             renderStackOnCrop(big.data(), core, ch, *stack,
2955:                               std::clamp(2 * grow, 256, 1024), 0);
```

## Expected vs actual

**Expected:** All sampled draft pixels are inside the declared coarse image domain, including partial bottom/right cells.

**Actual, per source:** Different callers use floor and ceiling for the same decimated image.

## Change

Add checked ceilDivPositive(int64_t value, int64_t step) and a shared DecimatedGeometry helper. Use it for whole coarse dimensions, crop output dimensions and rendering bounds; retain actual source dimensions for physical-unit calculations. Clip painting to the real image extent rather than extending a partial sample beyond the image. Do not change accurate full-resolution render coordinates or the existing downsampling filter.

## Acceptance

Arithmetic assertions:101×99 atstep4 →26×25; 40000 atstep3 →13334; step1 unchanged; zero/negative step rejected. Source search must show no info.width/v.step or info.height/v.step floor dimension in draft setup. Last coarse sample must map to a nonempty valid source cell.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: geometry-only tests, NOT RUN.

## Risk

Physical grain uses full-resolution width for micrometres. Keep source width distinct from coarse lattice width rather than replacing both with ceil-divided values.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 26: Render grain plates through the same input-routing stage planner

Depends on: 12, 18

Confidence: **CONFIRMED**

Scope: **REPAIR — ignored composite routing**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/core/pipeline.cpp` — snapshot lines 591–620
- `src/cli/main.cpp` — snapshot lines 166–177
- `tests/grain_tests.cpp`

**Shared-file coordination:** `src/core/pipeline.cpp` also appears in Tasks 2, 3, 8, 9, 10, 12, 13, 18, 21, 27; `src/cli/main.cpp` also appears in Tasks 2, 20, 33; `tests/grain_tests.cpp` also appears in Tasks 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 25, 27, 28, 29, 30, 31, 32, 33, 35, 37, 38, 43, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I227, I228, I229, I230, I231, I232, I233, I234, I235, I236, I237, I238, I239, I240, I241, I242, I243, I244, I245, I246, I247. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

renderGrainPlate invokes processBand with a constant base and the whole stack instead of split/input-aware execution. A plate can therefore ignore the same composite routing used by image export. Whether base photo-development controls should apply to a grain plate is a separate design choice.

## Evidence

`src/core/pipeline.cpp:591–620`
```cpp
591: void renderGrainPlate(int64_t width, int64_t height, ImageWriter& writer,
592:                       const GrainStack& stack, const PipelineOptions& opt) {
593:     const int ch = 3;
594:     // Same adaptive tiling as applyGrain: fewer, larger tiles when the
595:     // stack's context margins are deep. Output is tile-size invariant.
596:     const int growAll = stackTotalGrow(stack, width);
597:     const int tileSize =
598:         std::clamp(2 * growAll, std::max(64, opt.tileSize), 1024);
599:     const int m = stackLumaMargin(stack, width);
600:     std::vector<float> band(static_cast<size_t>(width) * tileSize * ch);
601:     // The plate's underlying field is constant mid-gray, so the padded
602:     // luma/color context for neighborhood layers is a constant plane.
603:     std::vector<float> lumaPlane, colorPlane;
604:     if (m > 0) {
605:         lumaPlane.assign(static_cast<size_t>(width + 2 * m) * (tileSize + 2 * m),
606:                          0.5f);
607:         if (stackWantsColor(stack))
608:             colorPlane.assign(lumaPlane.size() * 3, 0.5f);
609:     }
610:     for (int64_t y0 = 0; y0 < height; y0 += tileSize) {
611:         int bh = static_cast<int>(std::min<int64_t>(tileSize, height - y0));
612:         std::fill(band.begin(),
613:                   band.begin() + static_cast<size_t>(width) * bh * ch, 0.5f);
614:         processBand(band.data(), width, bh, ch, 0, y0, width, height, stack,
615:                     tileSize, opt.threads,
616:                     m > 0 ? lumaPlane.data() : nullptr, m,
617:                     colorPlane.empty() ? nullptr : colorPlane.data());
618:         writer.writeRows(bh, band.data());
619:         if (opt.progress) opt.progress(std::min(y0 + tileSize, height), height);
620:     }
```

`src/cli/main.cpp:166–177`
```cpp
166: int cmdPlate(const Args& a) {
167:     if (a.output.empty()) throw std::runtime_error("plate needs -o");
168:     int64_t w = a.width > 0 ? a.width : 1024;
169:     int64_t h = a.height > 0 ? a.height : 1024;
170:     GrainStack stack = loadStack(a);
171:     WriterOptions wopt;
172:     wopt.bitDepth = a.bitDepth ? a.bitDepth : 16;
173:     wopt.dpi = a.dpi;
174:     wopt.compression = a.compression;
175:     auto writer = openWriter(a.output, w, h, 3, wopt);
176:     renderGrainPlate(w, h, *writer, stack, pipelineOptions(a));
177:     writer->finish();
```

## Expected vs actual

**Expected:** A grain-only plate respects all grain-layer input dependencies just as the same stack over a constant image does.

**Actual, per source:** The plate path bypasses the chained stage planner.

## Change

Implement a procedural constant-midgray snapshot reader and delegate plate layer execution to executeRenderPlan. Preserve the current plate policy of omitting BasePointOps unless a separate owner decision changes it; explicitly clear those point ops in the plate adapter. Keep hidden parsed neighbourhood layers consistent with the existing plate contract and document their inclusion. Preserve seed, full output dimensions, colour choice and output bit depth. Do not introduce a full-frame constant buffer.

## Acceptance

A plate with A(original), B(composite), C(original) must match the same grain-layer plan over a constant source with point ops disabled. Assert original input always remains constant post-base plate source, while composite input sees previous effects. Output tile sizes64/127 must be equivalent in small fixtures. Source must not contain an independent full-stack processBand route that ignores the planner.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: constant reader plus context-probe tests and small raster comparison, NOT RUN.

## Risk

Base/plate semantics are not fully specified by the UI. Preserve the current omission rather than silently adding photo adjustments.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 27: Apply Invert to supported single-channel images

Depends on: 12

Confidence: **CONFIRMED**

Scope: **REPAIR — skipped adjustment**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/core/pipeline.cpp` — snapshot lines 58–68
- `src/core/stack.h`
- `src/grain/adjust_layers.h` — snapshot lines 17–27
- `tests/grain_tests.cpp`

**Shared-file coordination:** `src/core/pipeline.cpp` also appears in Tasks 2, 3, 8, 9, 10, 12, 13, 18, 21, 26; `src/core/stack.h` also appears in Tasks 4, 8, 50; `tests/grain_tests.cpp` also appears in Tasks 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 25, 26, 28, 29, 30, 31, 32, 33, 35, 37, 38, 43, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I122. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

Image readers support one-channel images, and Invert is a scalar-safe adjustment. processBand skips every adjustment when channels<3, so even a simple negative cannot affect such input.

## Evidence

`src/core/pipeline.cpp:58–68`
```cpp
58:                 if (layer.adjustment) {
59:                     // Adjustment layer: per-pixel transform of the running
60:                     // composite (color images only), opacity-mixed.
61:                     if (channels < 3) continue;
62:                     const bool gated = layer.blendIfActive();
63:                     for (int yy = 0; yy < bandH; ++yy) {
64:                         float* row = band +
65:                                      (static_cast<int64_t>(yy) * width + x0) * channels;
66:                         for (int xx = 0; xx < tw; ++xx) {
67:                             float* px = row + static_cast<int64_t>(xx) * channels;
68:                             float adj[3] = {px[0], px[1], px[2]};
```

`src/grain/adjust_layers.h:17–27`
```cpp
17: inline float adjLuma(const float* px) {
18:     return 0.2126f * px[0] + 0.7152f * px[1] + 0.0722f * px[2];
19: }
20: 
21: class InvertAdjust final : public PixelAdjustment {
22: public:
23:     explicit InvertAdjust(float amount) : a_(std::clamp(amount, 0.0f, 1.0f)) {}
24:     void apply(float* px) const override {
25:         for (int c = 0; c < 3; ++c)
26:             px[c] = px[c] + ((1.0f - px[c]) - px[c]) * a_;
27:     }
```

## Expected vs actual

**Expected:** For one channel, Invert amount1 mapsx to 1−x with opacity and Blend If applied normally.

**Actual, per source:** The shared color-only guard skips Invert entirely.

## Change

Introduce an explicit adjustment capability or a narrow mono-safe dispatch for Invert. For mono input apply its scalar formula without reading px[1]/px[2]; preserve alpha/layout contracts. Preserve the documented behavior of other colour-only adjustments until their grayscale-promotion policy is decided. Do not blindly replicate mono through every colour-producing adjustment and discard its extra channels.

## Acceptance

Assertions for mono values0,.25, 1 at amount1 give1,.75, 0; amount0 is identity; amount.5 yields.5 for allthree before other gates; layer opacity.5 gives expected interpolation. Source review must prove no out-of-bounds colour-channel access. Add an explicit diagnostic/disabled capability for unsupported colour-only adjustments rather than pretending they ran.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: scalar/core fixtures, NOT RUN.

## Risk

Gradient Map on mono raises a separate colour-output question. Keep that out of this narrow fix.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 28: Configure PNG transforms once and reject unsupported interlace explicitly

Depends on: 2, 7

Confidence: **CONFIRMED**

Scope: **REPAIR — decoder contract**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/io/png_io.cpp` — snapshot lines 31–52, 62–81
- `tests/grain_tests.cpp`

**Shared-file coordination:** `src/io/png_io.cpp` also appears in Tasks 31; `tests/grain_tests.cpp` also appears in Tasks 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 25, 26, 27, 29, 30, 31, 32, 33, 35, 37, 38, 43, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I206, I207, I208, I209, I210, I211, I212, I213, I214, I215, I216, I217, I218, I219, I220, I221, I222, I223, I224, I225, I226. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

The PNG reader calls png_read_update_info, then enables gray-to-RGB for gray-alpha and calls update_info again. Libpng documents that transforms must be configured first and update_info called only once. The sequential reader also lacks Adam7 pass handling.

## Evidence

`src/io/png_io.cpp:31–52`
```cpp
31:         png_get_IHDR(png_, pngInfo_, &w, &h, &bitDepth, &colorType,
32:                      nullptr, nullptr, nullptr);
33:         // Normalize exotic layouts to 8/16-bit gray/RGB/RGBA.
34:         if (colorType == PNG_COLOR_TYPE_PALETTE) png_set_palette_to_rgb(png_);
35:         if (colorType == PNG_COLOR_TYPE_GRAY && bitDepth < 8)
36:             png_set_expand_gray_1_2_4_to_8(png_);
37:         if (png_get_valid(png_, pngInfo_, PNG_INFO_tRNS))
38:             png_set_tRNS_to_alpha(png_);
39:         if (bitDepth == 16) png_set_swap(png_); // PNG is big-endian
40:         png_read_update_info(png_, pngInfo_);
41: 
42:         info_.width = w;
43:         info_.height = h;
44:         info_.bitDepth = png_get_bit_depth(png_, pngInfo_);
45:         info_.channels = png_get_channels(png_, pngInfo_);
46:         if (info_.channels == 2) {
47:             // gray+alpha: rare; promote to RGBA for a uniform pipeline
48:             png_set_gray_to_rgb(png_);
49:             png_read_update_info(png_, pngInfo_);
50:             info_.channels = png_get_channels(png_, pngInfo_);
51:         }
52: 
```

`src/io/png_io.cpp:62–81`
```cpp
62:     }
63: 
64:     ~PngReader() override {
65:         if (png_) png_destroy_read_struct(&png_, &pngInfo_, nullptr);
66:         if (fp_) std::fclose(fp_);
67:     }
68: 
69:     const ImageInfo& info() const override { return info_; }
70: 
71:     void readRows(int count, float* dst) override {
72:         if (setjmp(png_jmpbuf(png_))) fail(path_, "decode error");
73:         const int64_t rowVals = info_.width * info_.channels;
74:         for (int i = 0; i < count; ++i) {
75:             png_read_row(png_, rowBuf_.data(), nullptr);
76:             float* out = dst + static_cast<int64_t>(i) * rowVals;
77:             if (info_.bitDepth == 8) {
78:                 for (int64_t k = 0; k < rowVals; ++k)
79:                     out[k] = rowBuf_[k] * (1.0f / 255.0f);
80:             } else {
81:                 const uint16_t* s = reinterpret_cast<const uint16_t*>(rowBuf_.data());
```

## Expected vs actual

**Expected:** Supported PNG layouts are configured before row sizing and have an explicit, correct interlace/profile policy.

**Actual, per source:** Gray-alpha takes a forbidden transform/update sequence; interlaced input is not processed through the required passes.

## Change

Read original colour/depth/interlace metadata, configure palette/low-bit-depth/tRNS/gray-alpha promotion before exactly one png_read_update_info, then obtain final channels/rowbytes. For this bounded repair reject Adam7 explicitly before allocating/reading rows rather than adding a full-frame fallback. Keep noninterlaced1/3/4-channel8/16-bit support. A gray ICC profile on promotedRGBA data must not be relabelled as RGB: return a specific unsupported gray-alpha-profile error for this bounded repair. Full profiled gray-alpha conversion is a separate owner-approved extension. Add constructor error cleanup for FILE/png handles. Do not silently copy a mismatched profile.

## Acceptance

Source must contain one reader update_info call after all reader transform setup. An interlace!=NONE branch must fail descriptively before sequential row decoding. Add grayscale+alpha8/16-bit fixtures including tRNS, and verify alpha preservation for supported noninterlaced input. Add invalid/truncated-header cleanup assertions through a failure-injection seam. All decoder tests NOT RUN. Primary API reference: https://libpng.org/pub/png/libpng-manual.txt, “Reading image data” and update_info sequencing.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: small generated PNG fixtures and mocked failures. No application launch required.

## Risk

Explicit rejection narrows formerly nominal acceptance but avoids misdecoded pixels. Do not claim Adam7 support from a file merely opening.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 29: Respect TIFF alpha association and channel metadata

Depends on: 2

Confidence: **CONFIRMED**

Scope: **REPAIR — image interpretation**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/io/tiff_io.cpp` — snapshot lines 27–55, 111–116
- `src/io/image_io.h`
- `tests/grain_tests.cpp`

**Shared-file coordination:** `src/io/tiff_io.cpp` also appears in Tasks 30, 31; `src/io/image_io.h` also appears in Tasks 2, 11, 19, 20, 30; `tests/grain_tests.cpp` also appears in Tasks 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 25, 26, 27, 28, 30, 31, 32, 33, 35, 37, 38, 43, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

## Context

The TIFF reader accepts four samples but does not interpret extra-sample association. The writer always tags four-channel output as unassociated alpha. Passing associated/premultiplied RGB through unchanged under that tag changes its meaning.

## Evidence

`src/io/tiff_io.cpp:27–55`
```cpp
27:         uint16_t spp = 1, bps = 8, photometric = PHOTOMETRIC_MINISBLACK;
28:         uint16_t planar = PLANARCONFIG_CONTIG, sampleFormat = SAMPLEFORMAT_UINT;
29:         TIFFGetField(tif_, TIFFTAG_IMAGEWIDTH, &w);
30:         TIFFGetField(tif_, TIFFTAG_IMAGELENGTH, &h);
31:         TIFFGetFieldDefaulted(tif_, TIFFTAG_SAMPLESPERPIXEL, &spp);
32:         TIFFGetFieldDefaulted(tif_, TIFFTAG_BITSPERSAMPLE, &bps);
33:         TIFFGetFieldDefaulted(tif_, TIFFTAG_PHOTOMETRIC, &photometric);
34:         TIFFGetFieldDefaulted(tif_, TIFFTAG_PLANARCONFIG, &planar);
35:         TIFFGetFieldDefaulted(tif_, TIFFTAG_SAMPLEFORMAT, &sampleFormat);
36: 
37:         if (planar != PLANARCONFIG_CONTIG) fail(path, "planar TIFF not supported");
38:         if (sampleFormat != SAMPLEFORMAT_UINT) fail(path, "only unsigned integer samples supported");
39:         if (bps != 8 && bps != 16) fail(path, "only 8/16-bit supported");
40:         if (spp != 1 && spp != 3 && spp != 4) fail(path, "only gray/RGB/RGBA supported");
41:         if (photometric != PHOTOMETRIC_MINISBLACK &&
42:             photometric != PHOTOMETRIC_MINISWHITE && photometric != PHOTOMETRIC_RGB)
43:             fail(path, "unsupported photometric interpretation");
44: 
45:         invert_ = photometric == PHOTOMETRIC_MINISWHITE;
46:         info_.width = w;
47:         info_.height = h;
48:         info_.channels = spp;
49:         info_.bitDepth = bps;
50: 
51:         uint32_t iccLen = 0;
52:         const void* iccData = nullptr;
53:         if (TIFFGetField(tif_, TIFFTAG_ICCPROFILE, &iccLen, &iccData) && iccLen > 0) {
54:             info_.icc.assign(static_cast<const uint8_t*>(iccData),
55:                              static_cast<const uint8_t*>(iccData) + iccLen);
```

`src/io/tiff_io.cpp:111–116`
```cpp
111:         TIFFSetField(tif_, TIFFTAG_PHOTOMETRIC,
112:                      channels >= 3 ? PHOTOMETRIC_RGB : PHOTOMETRIC_MINISBLACK);
113:         TIFFSetField(tif_, TIFFTAG_ORIENTATION, ORIENTATION_TOPLEFT);
114:         if (channels == 4) {
115:             uint16_t extra = EXTRASAMPLE_UNASSALPHA;
116:             TIFFSetField(tif_, TIFFTAG_EXTRASAMPLES, 1, &extra);
```

## Expected vs actual

**Expected:** Internal RGBA samples are straight/unassociated, and reader/writer metadata agree on their interpretation.

**Actual, per source:** Four-channel TIFF association metadata is ignored on read and fixed to unassociated on write.

## Change

Validate photometric/sample-count combinations. Read TIFFTAG_EXTRASAMPLES; for associated-alpha RGBA convert RGB to straight colour with a defined alpha0 rule (RGB0) before processing, preserving alpha. Retain already-straight RGBA unchanged. Reject ambiguous/unsupported extra-sample layouts rather than assuming their meaning. Preserve UINT8/UINT16 precision as far as the float conversion permits and document that unpremultiplication is not a byte-identity transform. Keep alpha untouched by grain and ICC transforms. Do not add CMYK/Lab or tiled-TIFF decoding in this task.

## Acceptance

Fixtures: associated(0.1, 0.2, 0.3, 0.5) → straight(0.2, 0.4, 0.6, 0.5) within source precision; alpha0 → finite zeroRGB; unassociated values unchanged. A4-sample unsupported photometric must fail before row interpretation. Export metadata must describe the actual stored association. NOT RUN.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: sample-conversion and metadata fixtures, no GUI.

## Risk

Associated input cannot preserve both its original premultiplied bytes and straight internal values. Test semantic colour/alpha interpretation, not original packed bytes.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 30: Reject unhandled orientation rather than silently reinterpret image coordinates

Depends on: 2

Confidence: **CONFIRMED**

Scope: **REPAIR — metadata-dependent geometry**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/io/tiff_io.cpp` — snapshot lines 27–43, 111–114
- `src/io/jpeg_io.cpp` — snapshot lines 40–50
- `src/io/image_io.h`
- `tests/grain_tests.cpp`

**Shared-file coordination:** `src/io/tiff_io.cpp` also appears in Tasks 29, 31; `src/io/jpeg_io.cpp` also appears in Tasks 31; `src/io/image_io.h` also appears in Tasks 2, 11, 19, 20, 29; `tests/grain_tests.cpp` also appears in Tasks 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 25, 26, 27, 28, 29, 31, 32, 33, 35, 37, 38, 43, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

## Context

TIFF output is always top-left, but the reader does not inspect input orientation. JPEG saves ICC APP2 data, not EXIF APP1 orientation. Normalising all eight orientations in a streaming pipeline is a separate extension; the safe bounded repair is to detect and refuse unhandled ones.

## Evidence

`src/io/tiff_io.cpp:27–43`
```cpp
27:         uint16_t spp = 1, bps = 8, photometric = PHOTOMETRIC_MINISBLACK;
28:         uint16_t planar = PLANARCONFIG_CONTIG, sampleFormat = SAMPLEFORMAT_UINT;
29:         TIFFGetField(tif_, TIFFTAG_IMAGEWIDTH, &w);
30:         TIFFGetField(tif_, TIFFTAG_IMAGELENGTH, &h);
31:         TIFFGetFieldDefaulted(tif_, TIFFTAG_SAMPLESPERPIXEL, &spp);
32:         TIFFGetFieldDefaulted(tif_, TIFFTAG_BITSPERSAMPLE, &bps);
33:         TIFFGetFieldDefaulted(tif_, TIFFTAG_PHOTOMETRIC, &photometric);
34:         TIFFGetFieldDefaulted(tif_, TIFFTAG_PLANARCONFIG, &planar);
35:         TIFFGetFieldDefaulted(tif_, TIFFTAG_SAMPLEFORMAT, &sampleFormat);
36: 
37:         if (planar != PLANARCONFIG_CONTIG) fail(path, "planar TIFF not supported");
38:         if (sampleFormat != SAMPLEFORMAT_UINT) fail(path, "only unsigned integer samples supported");
39:         if (bps != 8 && bps != 16) fail(path, "only 8/16-bit supported");
40:         if (spp != 1 && spp != 3 && spp != 4) fail(path, "only gray/RGB/RGBA supported");
41:         if (photometric != PHOTOMETRIC_MINISBLACK &&
42:             photometric != PHOTOMETRIC_MINISWHITE && photometric != PHOTOMETRIC_RGB)
43:             fail(path, "unsupported photometric interpretation");
```

`src/io/tiff_io.cpp:111–114`
```cpp
111:         TIFFSetField(tif_, TIFFTAG_PHOTOMETRIC,
112:                      channels >= 3 ? PHOTOMETRIC_RGB : PHOTOMETRIC_MINISBLACK);
113:         TIFFSetField(tif_, TIFFTAG_ORIENTATION, ORIENTATION_TOPLEFT);
114:         if (channels == 4) {
```

`src/io/jpeg_io.cpp:40–50`
```cpp
40:         }
41:         jpeg_create_decompress(&cinfo_);
42:         created_ = true;
43:         jpeg_stdio_src(&cinfo_, fp_);
44:         jpeg_save_markers(&cinfo_, JPEG_APP0 + 2, 0xFFFF); // ICC markers
45:         jpeg_read_header(&cinfo_, TRUE);
46: 
47:         cinfo_.out_color_space =
48:             cinfo_.jpeg_color_space == JCS_GRAYSCALE ? JCS_GRAYSCALE : JCS_RGB;
49:         jpeg_start_decompress(&cinfo_);
50: 
```

## Expected vs actual

**Expected:** An image whose stored scanlines need rotation/mirroring is either normalised deliberately or rejected, never silently exported under top-left metadata.

**Actual, per source:** The source ignores orientation metadata while writing top-left output.

## Change

Check TIFFTAG_ORIENTATION and reject values other thanTOPLEFT with a clear message before pixels are accepted. For JPEG preserve/read APP1 segments and add a bounded EXIF-TIFF orientation extractor: verify signature, byte order, offsets/counts/entry sizes and tag0x0112 typeSHORT/count1; reject malformed bounds without unchecked pointer arithmetic. Treat absent orientation as1; reject2…8 until a separately approved normalisation adapter exists. Use existing library parsing support if already available; do not add a large dependency. Do not rotate dimensions or modify source files in this task.

## Acceptance

Byte-array metadata fixtures cover orientations1…8, little/big endian, missing EXIF and out-of-bounds offsets. Only orientation1/absent may enter the current untransformed row path. TIFF writer orientation must remainTOPLEFT. No tests need a running window. NOT RUN.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: metadata parser and reader-validation unit fixtures.

## Risk

Some previously openable photos will produce an explicit orientation error. That is preferable to undocumented coordinate changes; actual orientation normalisation remains a separate feature choice.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 31: Check final writer errors before committing staged exports

Depends on: 2, 3

Confidence: **CONFIRMED**

Scope: **REPAIR — durable error reporting**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/io/tiff_io.cpp` — snapshot lines 160–166
- `src/io/png_io.cpp` — snapshot lines 155–170
- `src/io/jpeg_io.cpp`
- `src/gui/file_safety.cpp` — snapshot lines 31–47
- `tests/grain_tests.cpp`

**Shared-file coordination:** `src/io/tiff_io.cpp` also appears in Tasks 29, 30; `src/io/png_io.cpp` also appears in Tasks 28; `src/io/jpeg_io.cpp` also appears in Tasks 30; `src/gui/file_safety.cpp` also appears in Tasks 34; `tests/grain_tests.cpp` also appears in Tasks 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 25, 26, 27, 28, 29, 30, 32, 33, 35, 37, 38, 43, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

## Context

TIFF finish closes a void-returning handle without checking a flush result. PNG finish ignores fclose errors. The GUI stages exports, but it can only avoid committing a failed file when the writer reports failure. Constructor exceptions also need to release raw codec handles.

## Evidence

`src/io/tiff_io.cpp:160–166`
```cpp
160:     void finish() override {
161:         if (tif_) {
162:             TIFFClose(tif_);
163:             tif_ = nullptr;
164:         }
165:     }
166: 
```

`src/io/png_io.cpp:155–170`
```cpp
155: 
156:     void finish() override {
157:         if (png_) {
158:             if (setjmp(png_jmpbuf(png_))) fail(path_, "encode error");
159:             png_write_end(png_, nullptr);
160:             png_destroy_write_struct(&png_, &pngInfo_);
161:             png_ = nullptr;
162:             pngInfo_ = nullptr;
163:         }
164:         if (fp_) {
165:             std::fclose(fp_);
166:             fp_ = nullptr;
167:         }
168:     }
169: 
170: private:
```

`src/gui/file_safety.cpp:31–47`
```cpp
31:       temporary_(QFileInfo(destination).dir().filePath(
32:           QStringLiteral(".grain-export-XXXXXX.") + QFileInfo(destination).suffix())) {
33:     if (!temporary_.open()) fail(destination_, temporary_.errorString());
34:     temporary_.close();
35: }
36: 
37: void StagedImageExport::commit() {
38:     QFile source(path());
39:     QSaveFile output(destination_);
40:     if (!source.open(QIODevice::ReadOnly)) fail(destination_, source.errorString());
41:     if (!output.open(QIODevice::WriteOnly)) fail(destination_, output.errorString());
42:     while (!source.atEnd()) {
43:         const QByteArray bytes = source.read(1024 * 1024);
44:         if (source.error() != QFileDevice::NoError) fail(destination_, source.errorString());
45:         if (output.write(bytes) != bytes.size()) fail(destination_, output.errorString());
46:     }
47:     if (!output.commit()) fail(destination_, output.errorString());
```

## Expected vs actual

**Expected:** A write/flush/close failure propagates before commit, and temporary resources are released on construction or finish failure.

**Actual, per source:** Some final I/O failures have no checked return path.

## Change

In TIFF finish check TIFFFlush before TIFFClose, preserve its error and close safely once. In PNG finish check png_write_end error handling plus fflush/fclose results, clear owned handles exactly once and propagate an error. Make destructors noexcept best-effort cleanup only; explicit finish is the reporting operation. Use RAII or constructor guards for FILE/TIFF/png/jpeg handles acquired before a possible exception. Keep libpng/libjpeg longjmp regions free of newly created nontrivial automatic objects whose destruction would be bypassed. Preserve existing GUI staged-file commit semantics; do not claim image+plate form one atomic transaction.

## Acceptance

Fault-injection fixtures must show a flush/close error prevents commit and retains any previous destination. Calling finish twice must either be safely idempotent or report a documented state error without double-close. The TIFF implementation must check TIFFFlush()==1. No ignored final fclose return may remain in the PNG explicit finish path. NOT RUN. API reference: https://libtiff.gitlab.io/libtiff/functions/TIFFFlush.html.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: writer I/O abstraction/failure injection, not a real disk-full experiment.

## Risk

Throwing from a destructor can terminate unwinding. Keep errors in explicit finish and destructors nonthrowing.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 32: Apply requested grayscale gamma to mono input and prohibit silent alpha loss

Depends on: 7, 2

Confidence: **CONFIRMED**

Scope: **REPAIR — output mode contract**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/io/image_io.cpp` — snapshot lines 28–43
- `src/screen/gray_space.cpp` — snapshot lines 23–55, 68–78
- `src/gui/main_window.cpp`
- `tests/grain_tests.cpp`

**Shared-file coordination:** `src/io/image_io.cpp` also appears in Tasks 2, 20; `src/screen/gray_space.cpp` also appears in Tasks 7; `src/gui/main_window.cpp` also appears in Tasks 19, 21, 22, 23, 24, 25, 34, 36, 37, 40, 41, 42, 44, 45, 46, 50, 51; `tests/grain_tests.cpp` also appears in Tasks 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 25, 26, 27, 28, 29, 30, 31, 33, 35, 37, 38, 43, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I227, I228, I229, I230, I231, I232, I233, I234, I235. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

openWriter wraps grayscale conversion only when channels>=3, although GrayConverter has a mono path. Thus an already-mono image can ignore the selected gray gamma. The RGB-to-gray adapter also drops an alpha channel without an explicit matte policy.

## Evidence

`src/io/image_io.cpp:28–43`
```cpp
28: std::unique_ptr<ImageWriter> openWriter(const std::string& path, int64_t width,
29:                                         int64_t height, int channels,
30:                                         const WriterOptions& opt) {
31:     if (opt.grayscale && channels >= 3) {
32:         // Open the real file as 1-channel tagged with the gray profile,
33:         // then wrap it so the RGB pipeline output is reduced to gray.
34:         WriterOptions inner = opt;
35:         inner.grayscale = false;
36:         inner.icc = screen::grayProfileIcc(opt.grayGamma);
37:         auto innerW = openWriter(path, width, height, 1, inner);
38:         screen::GraySpace gs;
39:         gs.gamma = opt.grayGamma;
40:         return screen::makeGrayWriter(std::move(innerW),
41:                                       static_cast<int>(width), opt.icc,
42:                                       channels, gs);
43:     }
```

`src/screen/gray_space.cpp:23–55`
```cpp
23: GrayConverter::GrayConverter(const std::vector<uint8_t>& srcIcc, int channels,
24:                              const GraySpace& gs)
25:     : ch_(channels) {
26:     cmsHPROFILE src = nullptr;
27:     if (!srcIcc.empty()) {
28:         src = cmsOpenProfileFromMem(
29:             srcIcc.data(), static_cast<cmsUInt32Number>(srcIcc.size()));
30:         if (src) {
31:             const cmsColorSpaceSignature sig = cmsGetColorSpace(src);
32:             const bool ok = (channels >= 3 && sig == cmsSigRgbData) ||
33:                             (channels == 1 && sig == cmsSigGrayData);
34:             if (!ok) {
35:                 cmsCloseProfile(src);
36:                 src = nullptr;
37:             }
38:         }
39:     }
40:     if (!src) {
41:         if (channels == 1) return; // untagged gray IS working gray
42:         src = cmsCreate_sRGBProfile(); // untagged color: assume sRGB
43:     }
44: 
45:     cmsHPROFILE work = makeGrayProfile(gs.gamma);
46:     cmsUInt32Number flags = cmsFLAGS_NOCACHE | cmsFLAGS_HIGHRESPRECALC;
47:     if (gs.blackPointComp) flags |= cmsFLAGS_BLACKPOINTCOMPENSATION;
48:     const cmsUInt32Number inFmt =
49:         channels == 1 ? TYPE_GRAY_FLT : TYPE_RGB_FLT;
50:     xform_ = cmsCreateTransform(src, inFmt, work, TYPE_GRAY_FLT,
51:                                 std::clamp(gs.intent, 0, 3), flags);
52:     cmsCloseProfile(src);
53:     cmsCloseProfile(work);
54:     if (!xform_)
55:         throw std::runtime_error("gray working-space transform failed");
```

`src/screen/gray_space.cpp:68–78`
```cpp
68:     if (ch_ == 4) {
69:         // Strip alpha; LCMS transforms 3-channel runs.
70:         std::vector<float> rgb(static_cast<size_t>(pixelCount) * 3);
71:         for (int64_t i = 0; i < pixelCount; ++i) {
72:             rgb[static_cast<size_t>(i) * 3] = src[i * 4];
73:             rgb[static_cast<size_t>(i) * 3 + 1] = src[i * 4 + 1];
74:             rgb[static_cast<size_t>(i) * 3 + 2] = src[i * 4 + 2];
75:         }
76:         cmsDoTransform(static_cast<cmsHTRANSFORM>(xform_), rgb.data(), dst,
77:                        static_cast<cmsUInt32Number>(pixelCount));
78:         return;
```

## Expected vs actual

**Expected:** Selecting gray gamma has the same explicit meaning for supported RGB and mono inputs; transparency is never silently discarded.

**Actual, per source:** The mono writer bypasses grayscale conversion, and RGBA conversion reduces to one channel.

## Change

Run the requested grayscale conversion for channels1 as well as3, using the consistent gray ICC policy from ColorManager/GrayConverter and embedding the selected output gray profile. For RGBA→gray, reject with an explicit transparency-policy error until the owner chooses gray+alpha output or a matte; do not assume white/black. Detect this before creating output files and present the error in the export UI. Preserve normal RGBA colour export unchanged. Do not implement a new alpha compositing policy under this repair.

## Acceptance

Add tests that the writer adapter is invoked for mono with grayGamma1, 1.8, 2.2 and that attached profile changes consistently with pixel conversion. RGBA+grayscale must fail before destination creation unless an explicit supported alpha policy has been separately added. No alpha-dropping loop may silently proceed. NOT RUN.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: writer-wrapper selection and profile/sample fixtures.

## Risk

This intentionally makes an ambiguous previously allowed export fail safely. The owner must choose the long-term gray-alpha/matte design in Section4.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 33: Stage CLI exports and reject source or companion-output aliases

Depends on: 2, 31

Confidence: **CONFIRMED**

Scope: **REPAIR — destructive path collision**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/cli/main.cpp` — snapshot lines 123–144, 154–160
- `src/io/staged_output.h (new)`
- `src/io/staged_output.cpp (new)`
- `tests/grain_tests.cpp`
- `CMakeLists.txt`

**Shared-file coordination:** `src/cli/main.cpp` also appears in Tasks 2, 20, 26; `tests/grain_tests.cpp` also appears in Tasks 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 25, 26, 27, 28, 29, 30, 31, 32, 35, 37, 38, 43, 52; `CMakeLists.txt` also appears in Tasks 1, 4, 5, 6, 9, 10, 11, 16, 17, 18, 37, 38, 39, 45, 50. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I236, I237, I238, I239, I240, I241, I242, I243, I244, I245, I246, I247. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

CLI apply opens a reader, then directly opens the output path for writing with no source-alias check. The optional grain-plate destination can alias either source or primary output. GUI already has staging/path checks, but importing Qt into graingen for safety is unnecessary.

## Evidence

`src/cli/main.cpp:123–144`
```cpp
123:     auto reader = openReader(a.input);
124:     const ImageInfo& info = reader->info();
125:     std::fprintf(stderr,
126:                  "input: %lld x %lld, %d channel(s), %d-bit%s | stack \"%s\" "
127:                  "(%zu layer%s)\n",
128:                  static_cast<long long>(info.width),
129:                  static_cast<long long>(info.height), info.channels,
130:                  info.bitDepth, info.icc.empty() ? "" : ", ICC",
131:                  stack.name.c_str(), stack.layers.size(),
132:                  stack.layers.size() == 1 ? "" : "s");
133:     if (info.width * info.height > 50LL * 1000 * 1000)
134:         std::fprintf(stderr, "note: >50MP image on CPU; this may take a while\n");
135: 
136:     WriterOptions wopt;
137:     wopt.bitDepth = a.bitDepth ? a.bitDepth : info.bitDepth;
138:     wopt.dpi = a.dpi;
139:     wopt.icc = info.icc; // pass the source profile through
140:     wopt.compression = a.compression;
141:     wopt.grayscale = a.gray;
142:     wopt.grayGamma = a.grayGamma;
143: 
144:     auto writer = openWriter(a.output, info.width, info.height, info.channels, wopt);
```

`src/cli/main.cpp:154–160`
```cpp
154:     if (!a.grainPlate.empty()) {
155:         WriterOptions popt;
156:         popt.bitDepth = 16;
157:         popt.compression = a.compression;
158:         auto pw = openWriter(a.grainPlate, info.width, info.height, 3, popt);
159:         renderGrainPlate(info.width, info.height, *pw, stack, pipelineOptions(a));
160:         pw->finish();
```

`src/gui/main_window.cpp:3249–3272`
```cpp
3249:     QString path = pathEdit->text().trimmed();
3250:     if (path.isEmpty()) return;
3251:     if (QFileInfo(path).suffix().isEmpty()) path += QStringLiteral(".tif");
3252:     const QString suffix = QFileInfo(path).suffix().toLower();
3253:     if (suffix != QStringLiteral("tif") && suffix != QStringLiteral("tiff") &&
3254:         suffix != QStringLiteral("png")) {
3255:         QMessageBox::warning(this, QStringLiteral("Export"),
3256:                              QStringLiteral("Choose a TIFF or PNG filename."));
3257:         return;
3258:     }
3259:     const bool wantPlate = plate->isChecked();
3260:     const QString platePath = grainPlatePath(path);
3261:     QStringList destinations{path};
3262:     if (wantPlate) destinations << platePath;
3263:     QStringList existing;
3264:     for (const QString& destination : destinations) {
3265:         const QFileInfo target(destination);
3266:         if (target.isDir() || (!target.canonicalFilePath().isEmpty() &&
3267:             target.canonicalFilePath() == QFileInfo(doc_->path()).canonicalFilePath())) {
3268:             QMessageBox::warning(this, QStringLiteral("Export"),
3269:                 QStringLiteral("Choose an output file separate from the source image:\n%1")
3270:                     .arg(destination));
3271:             return;
3272:         }
```

## Expected vs actual

**Expected:** CLI cannot truncate its source or overwrite its primary image with a companion plate; failures preserve previous destinations.

**Actual, per source:** No canonical/equivalent-path or staged-write protection exists in CLI.

## Change

Add a Qt-free staged-output utility using unique sibling temporaries and an explicit checked commit. Before any writer opens, compare canonical/weakly-canonical destinations and existing-file equivalence against the input and against each other; handle symlinks and hardlinks where the filesystem supports equivalence. Use staging for apply, plate and demo outputs. Define overwrite behavior explicitly and do not remove a previous file until a complete replacement is ready. Keep image and plate commits individually atomic where the platform supports it; do not claim pair-level atomicity. Register new .cpp units in the existing appropriate CMake target and retain all current target names. Review target membership statically; do not launch a build.

## Acceptance

Path-only fixtures reject input==output, a symlink/hardlink alias, plate==input and plate==output. Inject writer failure and assert the pre-existing destination survives. A successfully closed staged file is the only object eligible for commit. Source must contain no direct openWriter(a.output,...) before staging and alias validation. NOT RUN.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: temporary-file/path and injected-writer fixtures; no image UI.

## Risk

Cross-platform replacement semantics differ. Document supported atomic replacement and return an error rather than fall back to deleting the destination first.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 34: Give each LRE handoff its own completed immutable artifact

Depends on: 19, 31, 22

Confidence: **CONFIRMED**

Scope: **REPAIR — inter-application handoff only**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/gui/main_window.cpp` — snapshot lines 3448–3456, 3464–3476
- `src/gui/file_safety.cpp`
- `tests/grain_ui_tests.cpp`

**Shared-file coordination:** `src/gui/main_window.cpp` also appears in Tasks 19, 21, 22, 23, 24, 25, 32, 36, 37, 40, 41, 42, 44, 45, 46, 50, 51; `src/gui/file_safety.cpp` also appears in Tasks 31; `tests/grain_ui_tests.cpp` also appears in Tasks 1, 22, 23, 24, 36, 39, 40, 41, 42, 44, 45, 46, 47, 48, 49, 50, 51, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I206, I207, I208, I209, I210, I211, I212, I213, I214, I215, I216, I217, I218, I219, I220, I221, I222, I223, I224, I225, I226. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

Send to LRE writes a fixed AppData/to_lre/source_grain.tif directly. A second handoff can overwrite a file another application is reading. This task changes Grain Studio’s outbound file ownership only, not LRE halftoning or its UI.

## Evidence

`src/gui/main_window.cpp:3448–3456`
```cpp
3448:         QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) +
3449:         QStringLiteral("/to_lre");
3450:     QDir().mkpath(dir);
3451:     const QString base = QFileInfo(doc_->path()).completeBaseName();
3452:     const QString outPath =
3453:         QDir(dir).filePath(base + QStringLiteral("_grain.tif"));
3454: 
3455:     WriterOptions wopt;
3456:     wopt.bitDepth = 16;
```

`src/gui/main_window.cpp:3464–3476`
```cpp
3464:     auto doc = renderDoc(); // a locked bake is handed over without re-rendering
3465:     busyThreads_.fetch_add(1);
3466:     std::thread([this, doc, stack, outPath, wopt] {
3467:         QString err;
3468:         try {
3469:             auto reader = openReader(doc->path().toStdString());
3470:             const ImageInfo& info = reader->info();
3471:             auto writer = openWriter(outPath.toStdString(), info.width,
3472:                                      info.height, info.channels, wopt);
3473:             ColorManager cm(info.icc, info.channels);
3474:             PipelineOptions opt;
3475:             opt.progress = [this](int64_t done, int64_t total) {
3476:                 int p = static_cast<int>(100 * done /
```

## Expected vs actual

**Expected:** LRE receives a unique complete render from the captured snapshot; concurrent/failed handoffs cannot alter another handoff file.

**Actual, per source:** A fixed mutable pathname is reused and written without the GUI export staging wrapper.

## Change

Capture the immutable document/stack/options key, render to a unique owned staged path, check writer finish, then publish a distinct final handoff pathname before launching/opening LRE. Keep the published file alive after Grain Studio’s callback completes; do not delete it while LRE may read it. Add a conservative age/ownership cleanup policy that never removes the active handoff. Reuse the established render stage path and file-safety helpers. Do not modify src/tilegui or src/screen algorithms.

## Acceptance

Two mock handoffs must produce distinct final paths; failure of the second preserves the first. The external-open call must occur only after finish and successful publish. No fixed source_grain.tif direct writer may remain. Document cleanup ownership and retained-file policy. NOT RUN.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: path-generation/order-of-operations fixtures without launching LRE.

## Risk

Premature cleanup breaks the receiving app. Prefer retained files with bounded explicit cleanup over deleting immediately after open returns.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 35: Guard spectral plan and scratch allocation failures

Depends on: 3, 2

Confidence: **CONFIRMED**

Scope: **REPAIR — model allocation handling**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/grain/spectral.cpp` — snapshot lines 18–34, 108–117
- `tests/grain_tests.cpp`

**Shared-file coordination:** `tests/grain_tests.cpp` also appears in Tasks 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 25, 26, 27, 28, 29, 30, 31, 32, 33, 37, 38, 43, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I033, I034, I035, I036, I037, I038, I039, I040. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

Spectral synthesis allocates FFTW buffers and creates a reusable plan without checking each returned pointer/plan before subsequent use. These failures are uncommon but source-visible, especially while large image jobs contend for memory.

## Evidence

`src/grain/spectral.cpp:18–34`
```cpp
18: // FFTW plans are shared across render threads via the thread-safe
19: // new-array execute API; creation happens once, in the constructor.
20: struct FftPlan {
21:     fftwf_plan plan = nullptr;
22:     FftPlan() {
23:         int n = Spectral::kBlock;
24:         fftwf_complex* buf = fftwf_alloc_complex(static_cast<size_t>(n) * n);
25:         plan = fftwf_plan_dft_2d(n, n, buf, buf, FFTW_BACKWARD, FFTW_ESTIMATE);
26:         fftwf_free(buf);
27:     }
28:     ~FftPlan() { if (plan) fftwf_destroy_plan(plan); }
29: };
30: 
31: const fftwf_plan& sharedPlan() {
32:     static FftPlan p;
33:     return p.plan;
34: }
```

`src/grain/spectral.cpp:108–117`
```cpp
108: void Spectral::synthesizeBlock(int64_t bx, int64_t by, float* dst) const {
109:     const int n = kBlock;
110:     uint64_t blockHash = hashCoords(p_.seed, bx, by, 11);
111:     fftwf_complex* buf = fftwf_alloc_complex(static_cast<size_t>(n) * n);
112:     for (int v = 0; v < n; ++v) {
113:         for (int u = 0; u < n; ++u) {
114:             size_t i = static_cast<size_t>(v) * n + u;
115:             float a = envelope_[i];
116:             if (a <= 0.0f) {
117:                 buf[i][0] = buf[i][1] = 0.0f;
```

## Expected vs actual

**Expected:** Allocation/plan failure becomes a descriptive exception caught by the worker boundary; no null plan or buffer is used.

**Actual, per source:** Returned allocation/plan handles are used without complete validation.

## Change

Wrap FFTW allocations/plans in local RAII types, check every fftwf_malloc and fftwf_plan creation, and propagate a model-specific error before execute. Preserve the fixed256 block, overlap window, normalization, seed/hash scheme and plan execution order. Ensure failed one-time initialisation does not cache a falsely valid plan. Do not replace FFTW or change numerical precision in this task.

## Acceptance

Inject null allocator and null plan results; no execute call may occur and all successfully created earlier resources must be freed. Valid-path source expressions, block size and window coefficients must remain unchanged. Record unit tests NOT RUN.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: allocator/plan-factory seams, no rendered image needed.

## Risk

Changing FFTW planning flags can change numerical results. Leave flags and transforms unchanged; this is error handling only.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 36: Adopt canonical presets transactionally in the GUI

Depends on: 4, 5, 6

Confidence: **CONFIRMED**

Scope: **REPAIR — parameter plumbing**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/gui/main_window.cpp` — snapshot lines 1316–1334, 2272–2285, 2305–2310
- `src/core/stack.cpp` — snapshot lines 446–449
- `tests/grain_ui_tests.cpp`

**Shared-file coordination:** `src/gui/main_window.cpp` also appears in Tasks 19, 21, 22, 23, 24, 25, 32, 34, 37, 40, 41, 42, 44, 45, 46, 50, 51; `src/core/stack.cpp` also appears in Tasks 4, 5, 6, 43, 50; `tests/grain_ui_tests.cpp` also appears in Tasks 1, 22, 23, 24, 34, 39, 40, 41, 42, 44, 45, 46, 47, 48, 49, 50, 51, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I120, I121, I127, I128, I129, I130, I192, I193, I194, I195, I196, I197, I198. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

The GUI asks the engine to validate a preset, then independently reads the original JSON into its own layer representation. Missing high-pass blend defaults to Add in this second parser, while the engine defaults to Overlay. Gradient-map editor fallback colours also differ from engine defaults. Some array/object forms accepted by the engine are indexed differently by the GUI.

## Evidence

`src/gui/main_window.cpp:1316–1334`
```cpp
1316: bool MainWindow::loadPresetPath(const QString& path) {
1317:     try {
1318:         std::ifstream f(path.toStdString());
1319:         json root = json::parse(f);
1320:         loadStackFromJson(root.dump()); // validate before adopting
1321:         std::vector<UiLayer> next;
1322:         for (const auto& jl : root.at("grainLayers")) {
1323:             UiLayer l;
1324:             l.type = jl.at("type").get<std::string>();
1325:             l.params = jl.value("parameters", json::object());
1326:             double op = jl.value("opacity", 1.0);
1327:             l.opacity = op > 1.0 ? op / 100.0 : op;
1328:             l.blendMode = jl.value("blendMode",
1329:                                    l.type == "halation" ? std::string("screen")
1330:                                                         : std::string("add"));
1331:             l.enabled = jl.value("enabled", true);
1332:             l.input = jl.value("input", isTapType(l.type)
1333:                                             ? std::string("composite")
1334:                                             : std::string("original"));
```

`src/gui/main_window.cpp:2272–2285`
```cpp
2272:     } else if (l.type == "gradientMap") {
2273:         // Luma -> 3-stop gradient: the general form of duotone/toning that
2274:         // used to hide inside the stipple layers' ink/paper colors.
2275:         auto colorRow = [this, &l, form](const char* key, double dr, double dg,
2276:                                          double db, const QString& label) {
2277:             auto* btn = new QPushButton;
2278:             btn->setFixedSize(46, 20);
2279:             auto current = [&l, key, dr, dg, db]() {
2280:                 if (l.params.contains(key) && l.params[key].is_array())
2281:                     return QColor::fromRgbF(l.params[key][0].get<double>(),
2282:                                             l.params[key][1].get<double>(),
2283:                                             l.params[key][2].get<double>());
2284:                 return QColor::fromRgbF(dr, dg, db);
2285:             };
```

`src/grain/adjust_layers.h:86–91`
```cpp
86: struct GradientMapParams {
87:     float shadow[3] = {0.0f, 0.0f, 0.0f};
88:     float mid[3] = {0.5f, 0.5f, 0.5f};
89:     float high[3] = {1.0f, 1.0f, 1.0f};
90:     float midPos = 0.5f; // luma position of the mid stop
91: };
```

`src/core/stack.cpp:446–449`
```cpp
446:         std::string defaultBlend = layer.type == "halation"   ? "screen"
447:                                    : layer.type == "highPass" ? "overlay"
448:                                                               : "add";
449:         layer.blendMode = blendModeFromString(jl.value("blendMode", defaultBlend));
```

`src/gui/main_window.cpp:2305–2310`
```cpp
2305:         colorRow("shadowColor", 0.05, 0.02, 0.10, QStringLiteral("Shadows"));
2306:         colorRow("midColor", 0.55, 0.30, 0.25, QStringLiteral("Midtones"));
2307:         colorRow("highColor", 0.98, 0.94, 0.85, QStringLiteral("Highlights"));
2308:         form->addRow(QStringLiteral("Mid position"),
2309:                      sliderRow(0.05, 0.95, 2, pval(l.params, "midPos", 0.5),
2310:                                0.5, set("midPos")));
```

## Expected vs actual

**Expected:** One canonical, validated parameter document supplies both engine construction and every GUI initial value. A rejected preset leaves the old document and history untouched.

**Actual, per source:** Two defaulting/parsing paths can change the preset or display values other than the effective engine values.

## Change

Use the pure canonicalisation result introduced by the prerequisite in loadPreset, addLayer, stackJson and editor construction. Construct a complete candidate UI/edit state before swapping it into MainWindow. Validate RGB array lengths, numeric types, curve point forms, enum values and all parameter pairs before adoption. Missing highPass blend must resolve to overlay; missing gradient colours must resolve to the existing engine black/.5gray/white defaults, not the warm GUI fallback. Support the already accepted curve object{x, y} and pair[x, y] forms through one canonical point representation. Preserve lookVersion migration rules and all explicitly supplied valid values. Do not create a second schema or catch indexing errors after partially adopting a preset.

## Acceptance

Fixtures: a highPass layer without blend remains overlay after GUI load/save; an empty gradientMap has identical UI and engine colours; two-element RGB arrays and malformed curve points produce an error without changing stack JSON/history; object-form curve points load identically to pair-form points. No raw preset array is indexed in editor construction without prior canonical validation. Tests NOT RUN.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: canonical-state and UI-state conversion tests, plus source checks. The tests need no image rendering.

## Risk

Changing defaults accidentally changes legacy looks. Compare absent-key behavior with engine defaults from this exact snapshot; do not replace explicit warm gradient presets.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 37: Declare typed parameter descriptors instead of inferring precision from widget decimals

Depends on: 4, 36

Confidence: **CONFIRMED**

Scope: **REPAIR — shared control contract explicitly requested by owner**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/core/parameter_spec.h (new)`
- `src/core/parameter_spec.cpp (new)`
- `src/gui/main_window.cpp` — snapshot lines 1646–1650, 2092–2096
- `src/gui/style_kit.h`
- `tests/grain_tests.cpp`
- `CMakeLists.txt`

**Shared-file coordination:** `src/core/parameter_spec.cpp` also appears in Tasks 41, 42, 43, 44, 45; `src/gui/main_window.cpp` also appears in Tasks 19, 21, 22, 23, 24, 25, 32, 34, 36, 40, 41, 42, 44, 45, 46, 50, 51; `src/gui/style_kit.h` also appears in Tasks 39; `tests/grain_tests.cpp` also appears in Tasks 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 25, 26, 27, 28, 29, 30, 31, 32, 33, 35, 38, 43, 52; `CMakeLists.txt` also appears in Tasks 1, 4, 5, 6, 9, 10, 11, 16, 17, 18, 33, 38, 39, 45, 50. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I155. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

sliderRow receives only min/max/decimals/value/default. It cannot distinguish a float Poisson mean from a loop count, an integer seed, or a deliberately quantised morphology radius. It also uses a fixed 1001-position slider. This task declares control metadata; it does not change rendering mathematics.

## Evidence

`src/gui/style_kit.cpp:212–225`
```cpp
212: QWidget* sliderRow(double min, double max, int decimals, double value,
213:                    double def, const std::function<void(double)>& onChange) {
214:     auto* host = new QWidget;
215:     auto* lay = new QHBoxLayout(host);
216:     lay->setContentsMargins(0, 0, 0, 0);
217:     lay->setSpacing(4);
218:     auto* slider = new ResetSlider(Qt::Horizontal);
219:     slider->setRange(0, 1000);
220:     auto* spin = new QDoubleSpinBox;
221:     spin->setRange(min, max);
222:     int shownDecimals = decimals == 0 ? 0 : std::max(decimals, 2);
223:     spin->setDecimals(shownDecimals);
224:     // Arrow keys nudge by exactly one unit of the last displayed decimal.
225:     spin->setSingleStep(decimals == 0 ? 1.0 : std::pow(0.1, shownDecimals));
```

`src/gui/main_window.cpp:1646–1650`
```cpp
1646:         form->addRow(QStringLiteral("Impulses / cell"),
1647:                      sliderRow(0.5, 32, 1, pval(l.params, "impulses", 6), 6,
1648:                                set("impulses")));
1649:         form->addRow(QStringLiteral("Amplitude"),
1650:                      sliderRow(0, 3, 2, pval(l.params, "amplitude", 1), 1,
```

`src/gui/main_window.cpp:2092–2096`
```cpp
2092:                      sliderRow(0, 12, 0, pval(l.params, "iterations", 8), 8,
2093:                                set("iterations")));
2094:         form->addRow(QStringLiteral("Samples / site"),
2095:                      sliderRow(8, 96, 0, pval(l.params, "samples", 32), 32,
2096:                                set("samples")));
```

## Expected vs actual

**Expected:** Every Grain Studio scalar parameter declares its domain, units, continuous/discrete semantics, display quantum, base nudge, default and stable parameter ID.

**Actual, per source:** The current widget factory has insufficient information to implement the requested modifier/precision contract consistently.

## Change

Add ParameterSpec with stable model/key ID, finite min/max, quantum as a decimal rational, baseStep as integer quantum ticks, trueInteger, units and default. A count must have quantum1. Explicit count keys: waveletNoise.octaves; physicalGrain.samples; crystal.layers; pointillist.vertices/segments/phases/buckets; voronoiStipple.iterations/samples; saltPepper.size; mode-specific Kuwahara window. Seeds use a separate uint64 adapter. gaborNoise.impulses is a continuous Poisson mean, not a count. Continuous ISO, angles, pointillist line lengths and Ink Stipple spatial scales may retain their current base nudge while allowing one finer decimal for Option. Preserve current finite domains except separately specified validated bounds. For existing fractional fields keep the existing base nudge and permit one finer decimal tick; do not imply that each tick must change a quantised output pixel. Mark bokeh radius, Ink Stipple dot growth and existing quality caps as deliberately quantised, not automatically corrected. Include base, common opacity/response controls and export DPI metadata. Do not silently round imported values when constructing a descriptor or widget: retain exact canonical values until an actual edit; display a round-trippable imported value when off the regular edit grid. Do not add shape controls. Keep the UI edit domain separate from the engine-supported preset domain: a valid legacy engine value outside the ordinary UI range must be displayed as an imported effective value, not silently clamped or rejected merely because the GUI has a narrower range. Register new .cpp units in the existing appropriate CMake target and retain all current target names. Review target membership statically; do not launch a build.

## Acceptance

A table-driven source/unit check must enumerate every scalar key used by the nineteen layer editor branches and base/common scalar controls. Count keys have integer domains; gaborNoise.impulses has a fractional quantum. For every descriptor baseStepTicks>=1, bounds are finite and representable, and defaults pass domain validation. Imported value .123456 must not mutate on widget creation. No renderer or preset look changes in this diff. NOT RUN.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: descriptor completeness and domain arithmetic assertions. The consumption inventory is evidence, not a substitute for these checks.

## Risk

An incorrect descriptor can make a valid preset inaccessible. Keep old values unchanged on load and require an explicit edit before snapping.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 38: Implement drift-free numeric parsing, snapping and modifier arithmetic

Depends on: 37

Confidence: **CONFIRMED**

Scope: **REPAIR — shared numeric behavior**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/core/numeric_edit.h (new)`
- `src/core/numeric_edit.cpp (new)`
- `tests/grain_tests.cpp`
- `CMakeLists.txt`

**Shared-file coordination:** `tests/grain_tests.cpp` also appears in Tasks 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 25, 26, 27, 28, 29, 30, 31, 32, 33, 35, 37, 43, 52; `CMakeLists.txt` also appears in Tasks 1, 4, 5, 6, 9, 10, 11, 16, 17, 18, 33, 37, 39, 45, 50. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

## Context

Existing numeric behavior is delegated to QDoubleSpinBox plus float slider interpolation. The requested contract requires a common arithmetic definition independent of Qt style: base step, Shift10x, Option0.1x where representable, range clamp and one exact step grid.

## Evidence

`src/gui/style_kit.cpp:225–238`
```cpp
225:     spin->setSingleStep(decimals == 0 ? 1.0 : std::pow(0.1, shownDecimals));
226:     spin->setValue(value);
227:     auto toSlider = [min, max](double v) {
228:         return static_cast<int>((v - min) / (max - min) * 1000.0 + 0.5);
229:     };
230:     slider->setValue(toSlider(value));
231:     QObject::connect(slider, &QSlider::valueChanged, spin, [=](int s) {
232:         double v = min + (max - min) * s / 1000.0;
233:         if (std::abs(v - spin->value()) > 1e-9) spin->setValue(v);
234:     });
235:     QObject::connect(spin, &QDoubleSpinBox::valueChanged, slider, [=](double v) {
236:         QSignalBlocker block(slider);
237:         slider->setValue(toSlider(v));
238:         onChange(v);
```

## Expected vs actual

**Expected:** Parsing and nudging produce a finite domain value on a declared decimal tick grid without accumulating repeated binary floating-point additions.

**Actual, per source:** There is no shared modifier/grid implementation; slider movement and numeric increments use different quantisation paths.

## Change

Add a pure NumericEditState and helpers parseCommittedNumber(text, spec), snapToTicks(value, spec), nudgeTicks(current, direction, shift, option, spec), and formatTicks(ticks, spec). Use checked integer tick arithmetic and decimal-string parsing; convert to float/double only at the engine/UI boundary. Choose nearest tick with ties away from zero, then clamp to representable range. The grid origin is zero, not an arbitrary floating minimum. Up/Down applies +/-baseStepTicks; Shift multiplies by 10; Option divides by 10 only if this yields at least one integral tick; simultaneous Shift+Option cancels. True integers never gain fractional values. Reject empty committed input, trailing junk, NaN, Inf and overflow; permit these to remain uncommitted editing states in the later widget adapter. Out-of-range finite committed values clamp to range. Do not add locale-dependent thousands parsing; accept the active decimal separator through one explicit adapter and reject ambiguous mixed separators. No Qt dependency and no rendering changes. Register new .cpp units in the existing appropriate CMake target and retain all current target names. Review target membership statically; do not launch a build.

## Acceptance

For min0, max1, quantum.001, baseStep.01:100 Up nudges end exactly at 1; 100 Down return0; Shift Up from.1→.2; Option Up→.101; Shift+Option Up→.11. Integer step1+Option stays1. Clamp -2→0 and 2→1. Reject "", "nan", "1x", and overflow strings. Repeated parse/format returns identical ticks. Tests are pure assertions and remain NOT RUN until executed.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: exhaustive small-domain tick transitions and parse boundary tests.

## Risk

Decimal conversion can hide overflow or locale ambiguity. Use checked arithmetic, document tie/locale policy, and never infer valid input merely because a prefix parsed.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 39: Implement the shared slider and numeric field interaction contract

Depends on: 38

Confidence: **CONFIRMED**

Scope: **REPAIR — owner-selected interaction requirements**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/gui/style_kit.h`
- `src/gui/style_kit.cpp` — snapshot lines 57–71, 212–247
- `src/gui/numeric_control.h (new)`
- `src/gui/numeric_control.cpp (new)`
- `tests/grain_ui_tests.cpp`
- `CMakeLists.txt`

**Shared-file coordination:** `src/gui/style_kit.h` also appears in Tasks 37; `src/gui/style_kit.cpp` also appears in Tasks 44; `src/gui/numeric_control.cpp` also appears in Tasks 40; `tests/grain_ui_tests.cpp` also appears in Tasks 1, 22, 23, 24, 34, 36, 40, 41, 42, 44, 45, 46, 47, 48, 49, 50, 51, 52; `CMakeLists.txt` also appears in Tasks 1, 4, 5, 6, 9, 10, 11, 16, 17, 18, 33, 37, 38, 45, 50. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I155. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

ResetSlider handles double-click reset, while the factory maps positions0…1000 into a QDoubleSpinBox. No explicit track-jump or Shift/Option nudge implementation exists. Native style behavior is undetermined and must not be called a reproduced bug. This task implements the already selected application contract.

## Evidence

`src/gui/style_kit.cpp:57–71`
```cpp
57: class ResetSlider : public QSlider {
58: public:
59:     explicit ResetSlider(Qt::Orientation o) : QSlider(o) {}
60:     std::function<void()> onReset;
61: 
62: protected:
63:     void mouseDoubleClickEvent(QMouseEvent* e) override {
64:         if (onReset) {
65:             onReset();
66:             e->accept();
67:             return;
68:         }
69:         QSlider::mouseDoubleClickEvent(e);
70:     }
71: };
```

`src/gui/style_kit.cpp:212–247`
```cpp
212: QWidget* sliderRow(double min, double max, int decimals, double value,
213:                    double def, const std::function<void(double)>& onChange) {
214:     auto* host = new QWidget;
215:     auto* lay = new QHBoxLayout(host);
216:     lay->setContentsMargins(0, 0, 0, 0);
217:     lay->setSpacing(4);
218:     auto* slider = new ResetSlider(Qt::Horizontal);
219:     slider->setRange(0, 1000);
220:     auto* spin = new QDoubleSpinBox;
221:     spin->setRange(min, max);
222:     int shownDecimals = decimals == 0 ? 0 : std::max(decimals, 2);
223:     spin->setDecimals(shownDecimals);
224:     // Arrow keys nudge by exactly one unit of the last displayed decimal.
225:     spin->setSingleStep(decimals == 0 ? 1.0 : std::pow(0.1, shownDecimals));
226:     spin->setValue(value);
227:     auto toSlider = [min, max](double v) {
228:         return static_cast<int>((v - min) / (max - min) * 1000.0 + 0.5);
229:     };
230:     slider->setValue(toSlider(value));
231:     QObject::connect(slider, &QSlider::valueChanged, spin, [=](int s) {
232:         double v = min + (max - min) * s / 1000.0;
233:         if (std::abs(v - spin->value()) > 1e-9) spin->setValue(v);
234:     });
235:     QObject::connect(spin, &QDoubleSpinBox::valueChanged, slider, [=](double v) {
236:         QSignalBlocker block(slider);
237:         slider->setValue(toSlider(v));
238:         onChange(v);
239:     });
240:     auto* reset = new QToolButton;
241:     reset->setText(QStringLiteral("↺"));
242:     reset->setToolTip(QStringLiteral("Reset to %1").arg(def));
243:     reset->setAutoRaise(true);
244:     QObject::connect(reset, &QToolButton::clicked, spin,
245:                      [spin, def] { spin->setValue(def); });
246:     // Double-clicking the slider is the same reset, closer to hand.
247:     slider->onReset = [spin, def] { spin->setValue(def); };
```

## Expected vs actual

**Expected:** Track click jumps to the mapped value. Slider and field have identical Up/Down/Shift/Option steps. Invalid intermediate typing never changes the document. A completed valid edit produces one value event.

**Actual, per source:** The source relies on native behavior and emits changes directly from spin valueChanged, including intermediate valid typed prefixes under Qt’s default keyboard tracking.

## Change

Add NumericControl using ParameterSpec/NumericEditState. Use Qt style groove/handle geometry and orientation/inversion rules to map track clicks; a click inside the thumb preserves normal drag offset. Slider focus must intercept the same Up/Down modifiers as the field. Use the exact tick model, not a fixed1000 range; where QSlider int range cannot encode all ticks, keep a visual position adapter but compute pointer values and keyboard edits in the exact model. A narrow physical slider cannot reach every value by pointer; the field must. Disable per-character document mutation: commit on Return/focus-out; Escape restores last committed text; invalid commit shows an error and retains the old value. Keep a temporary empty/minus text buffer. Paste goes through the same parser. Expose beginGesture/valueEdited/endGesture plus a stable parameter ID. Preserve double-click/reset behavior as one committed edit, wheel-to-parent behavior, accessibility name and focus navigation. Keep the old sliderRow signature as a compatibility adapter for Laser Raster Engine, but migrate Grain Studio call sites in later tasks. No engine algorithms, layout redesign, or new colour/shape controls. Register new .cpp units in the existing appropriate CMake target and retain all current target names. Review target membership statically; do not launch a build.

## Acceptance

Offscreen event tests must assert: click at a known groove fraction maps to expected clamped ticks; thumb drag offset is preserved; focused slider and field produce the same Shift/Option values; typing "0.25" emits no document value until commit; empty/NaN/paste junk emits none; Escape restores; reset emits exactly one final change. Source must not let Qt’s native modified step apply a second time. Existing WheelGuard remains. Test execution NOT RUN; owner visual check is consolidated in Section4.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: pure geometry adapter and existing offscreen Qt event tests; absence of execution is recorded.

## Risk

Style-dependent handle geometry and focus can differ on macOS. Isolate geometry calculation and leave only the consolidated owner interaction check for native appearance.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 40: Coalesce keyboard nudges and slider gestures into one undo edit

Depends on: 39, 36

Confidence: **CONFIRMED**

Scope: **REPAIR — undo grouping, not a replacement undo stack**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/gui/main_window.h`
- `src/gui/main_window.cpp` — snapshot lines 85–90, 118–136
- `src/gui/numeric_control.cpp`
- `tests/grain_ui_tests.cpp`

**Shared-file coordination:** `src/gui/main_window.h` also appears in Tasks 22, 23, 24, 50, 51; `src/gui/main_window.cpp` also appears in Tasks 19, 21, 22, 23, 24, 25, 32, 34, 36, 37, 41, 42, 44, 45, 46, 50, 51; `src/gui/numeric_control.cpp` also appears in Tasks 39; `tests/grain_ui_tests.cpp` also appears in Tasks 1, 22, 23, 24, 34, 36, 39, 41, 42, 44, 45, 46, 47, 48, 49, 50, 51, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I206, I207, I208, I209, I210, I211, I212, I213, I214, I215, I216, I217, I218, I219, I220, I221, I222, I223, I224, I225, I226. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

MainWindow already records successful serialized stack edits and EditCommand merges identical nonzero gesture IDs. Its event filter creates IDs only on mouse press, clears on mouse release and does not identify a keyboard burst. Most ordinary parameter edits already have undo; this task fills the grouping gap.

## Evidence

`src/gui/main_window.cpp:85–90`
```cpp
85:     int id() const override { return gesture_ ? 1 : -1; }
86:     bool mergeWith(const QUndoCommand* other) override {
87:         const auto* edit = dynamic_cast<const EditCommand*>(other);
88:         if (!edit || !gesture_ || gesture_ != edit->gesture_) return false;
89:         after_ = edit->after_;
90:         return true;
```

`src/gui/main_window.cpp:118–136`
```cpp
118: void MainWindow::recordEdit() {
119:     if (!undoStack_ || restoringEdit_) return;
120:     const std::string current = stackJson().dump();
121:     if (current == lastEditJson_) return;
122:     auto next = editState();
123:     undoStack_->push(new EditCommand(this, lastEditState_, next, activeGesture_));
124:     lastEditState_ = std::move(next);
125:     lastEditJson_ = current;
126: }
127: 
128: bool MainWindow::eventFilter(QObject* watched, QEvent* event) {
129:     auto* widget = qobject_cast<QWidget*>(watched);
130:     if (widget && (widget == this || isAncestorOf(widget))) {
131:         if (event->type() == QEvent::MouseButtonPress && !activeGesture_)
132:             activeGesture_ = ++nextGesture_;
133:         else if (event->type() == QEvent::MouseButtonRelease ||
134:                  event->type() == QEvent::WindowDeactivate)
135:             activeGesture_ = 0;
136:     }
```

## Expected vs actual

**Expected:** A burst of nudges on one parameter coalesces into one undo command; unrelated controls and separate gestures never merge.

**Actual, per source:** Keyboard changes have no explicit burst gesture and can generate one command per nudge. Broad mouse gesture IDs also lack stable parameter identity.

## Change

Add a GestureCoordinator keyed by document ID and stable parameter ID, using a 250 ms idle timeout for keyboard bursts. Repeated key presses/autorepeat within the interval reuse one nonzero ID. Flush on focus leaving the parameter, another parameter/action, document switch, Undo/Redo, window deactivation or timeout. Pointer drag uses begin/end from NumericControl; reset/text commit is one separate gesture. Integrate IDs with existing EditCommand and recordEdit; do not push a second undo mechanism. Wire curve/levels/BlendIf pointer gestures to explicit begin/end IDs without changing their mathematical behavior. Ensure Undo flushes before executing, and redo restores both value and displayed control. Preserve non-document preferences outside image undo.

## Acceptance

Synthetic-clock tests: five same-control nudges50 ms apart create one command; a 300 ms pause creates a second; changing another control or document creates a boundary; Shift/Option do not split a same-control burst; Undo returns exactly to the pre-burst JSON; no-op input creates no entry. Existing layer add/remove/reorder/toggle and colour commit tests must remain. NOT RUN.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: coordinator can be tested without a window; integration assertions belong in existing grain_ui_tests.

## Risk

Merging unrelated edits loses expected undo steps. Make document+parameter identity mandatory, and test both coalescing and non-coalescing boundaries.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 41: Migrate all field-noise and crystal controls to the shared component

Depends on: 40, 37

Confidence: **CONFIRMED**

Scope: **REPAIR — first complete call-site group**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/gui/main_window.cpp` — snapshot lines 1605–1614, 1692–1708, 1772–1786
- `src/core/parameter_spec.cpp`
- `tests/grain_ui_tests.cpp`

**Shared-file coordination:** `src/gui/main_window.cpp` also appears in Tasks 19, 21, 22, 23, 24, 25, 32, 34, 36, 37, 40, 42, 44, 45, 46, 50, 51; `src/core/parameter_spec.cpp` also appears in Tasks 37, 42, 43, 44, 45; `tests/grain_ui_tests.cpp` also appears in Tasks 1, 22, 23, 24, 34, 36, 39, 40, 42, 44, 45, 46, 47, 48, 49, 50, 51, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I001, I002, I003, I004, I005, I006, I007, I008, I009, I010, I011, I012, I013, I014, I015, I016, I017, I018, I019, I020, I021, I022, I023, I024, I025, I026, I033, I034, I035, I036, I037, I038, I039, I040, I041, I042, I043, I044, I045, I046. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

This migration covers filmGrain, waveletNoise, gaborNoise, cellularNoise, physicalGrain, spectral and crystal editor branches. Each currently calls sliderRow with independent ranges/decimal arguments. It must use the descriptor and gesture implementation already provided by prerequisites.

## Evidence

`src/gui/main_window.cpp:1605–1614`
```cpp
1605:                      sliderRow(50, 6400, 0, pval(l.params, "iso", 400), 400, set("iso")));
1606:         form->addRow(QStringLiteral("Grain size (µm)"),
1607:                      sliderRow(0.5, 50, 1, pval(l.params, "grainSize", defs.grainSizeUm), defs.grainSizeUm,
1608:                                set("grainSize")));
1609:         form->addRow(QStringLiteral("Color saturation"),
1610:                      sliderRow(0, 1, 2,
1611:                                pval(l.params, "colorSaturation", defs.colorSaturation), defs.colorSaturation,
1612:                                set("colorSaturation")));
1613:         form->addRow(QStringLiteral("Amplitude"),
1614:                      sliderRow(0, 3, 2, pval(l.params, "amplitude", defs.amplitude), defs.amplitude,
```

`src/gui/main_window.cpp:1692–1708`
```cpp
1692:                      sliderRow(0.2, 40, 2, pval(l.params, "grainSize", 2.2),
1693:                                2.2, set("grainSize")));
1694:         form->addRow(QStringLiteral("Size variation"),
1695:                      sliderRow(0, 0.95, 2,
1696:                                pval(l.params, "sizeVariation", 0.25), 0.25,
1697:                                set("sizeVariation")));
1698:         auto* samples = sliderRow(1, 32, 0, pval(l.params, "samples", 6), 6,
1699:                                   set("samples"));
1700:         samples->setToolTip(QStringLiteral(
1701:             "Monte Carlo samples per pixel. More is smoother and slower — "
1702:             "this is the model's whole cost control."));
1703:         form->addRow(QStringLiteral("Samples"), samples);
1704:         form->addRow(QStringLiteral("Softness"),
1705:                      sliderRow(0.2, 2.0, 2,
1706:                                pval(l.params, "filterSigma", 0.8), 0.8,
1707:                                set("filterSigma")));
1708:         form->addRow(QStringLiteral("Amplitude"),
```

`src/gui/main_window.cpp:1772–1786`
```cpp
1772:                      sliderRow(0, 0.8, 2, pval(l.params, "variability", 0.25), 0.25,
1773:                                set("variability")));
1774:         form->addRow(QStringLiteral("Emulsion layers"),
1775:                      sliderRow(1, 12, 0, pval(l.params, "layers", 6), 6,
1776:                                [this, &l](double v) {
1777:                                    l.params["layers"] = static_cast<int>(v);
1778:                                    rebuildStack();
1779:                                }));
1780:         form->addRow(QStringLiteral("Filling"),
1781:                      sliderRow(0.05, 0.9, 2, pval(l.params, "filling", 0.5), 0.5,
1782:                                set("filling")));
1783:         form->addRow(QStringLiteral("Sensitivity (EV)"),
1784:                      sliderRow(-3, 3, 1, pval(l.params, "sensitivity", 0), 0,
1785:                                set("sensitivity")));
1786:         form->addRow(QStringLiteral("Amplitude"),
```

## Expected vs actual

**Expected:** Every scalar field in these seven model branches uses the shared numeric contract, preserving current parameter keys and effective values.

**Actual, per source:** These call sites still infer behavior from positional sliderRow arguments rather than typed parameter semantics.

## Change

Replace each scalar sliderRow in the filmGrain, waveletNoise, gaborNoise, cellularNoise, physicalGrain, spectral and crystal branches with NumericControl plus its stable descriptor ID and GestureCoordinator. Keep choices/checks connected through the canonical single-edit path. Explicit keys: film iso/grainSize/colorSaturation/amplitude; wavelet featureSize/octaves/lacunarity/gain/amplitude; Gabor featureSize/frequency/angle/spread/impulses/amplitude; cellular cellSize/jitter/amplitude; physical grainSize/sizeVariation/samples/filterSigma/amplitude; spectral customExponent/freqLow/freqHigh/anisotropy/angle/amplitude; crystal crystalSize/sizeVariation/layers/filling/sensitivity/amplitude. Preserve conditional visibility and stock/type/feature/metric choices. Do not change any generator arithmetic, RNG sequence, stock preset values or spectral bandwidth semantics.

## Acceptance

A source call-site check finds no legacy sliderRow in these seven branches. Each named key resolves to exactly one appropriate descriptor and canonical edit callback. Construction must emit no edit or undo event, including imported off-grid values. Count/Poisson distinctions must follow the descriptors. Add per-branch construction/value event assertions, NOT RUN.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: table-driven editor construction and scalar callback assertions.

## Risk

A key typo can silently introduce a new JSON parameter. Assert generated edit keys against canonical schema and preserve unchanged serialization.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 42: Migrate all discrete-mark and stipple controls without adding new geometry

Depends on: 41

Confidence: **CONFIRMED**

Scope: **REPAIR — second complete call-site group**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/gui/main_window.cpp` — snapshot lines 1713–1731, 1980–1995, 2089–2107, 2176–2184
- `src/core/parameter_spec.cpp`
- `tests/grain_ui_tests.cpp`

**Shared-file coordination:** `src/gui/main_window.cpp` also appears in Tasks 19, 21, 22, 23, 24, 25, 32, 34, 36, 37, 40, 41, 44, 45, 46, 50, 51; `src/core/parameter_spec.cpp` also appears in Tasks 37, 41, 43, 44, 45; `tests/grain_ui_tests.cpp` also appears in Tasks 1, 22, 23, 24, 34, 36, 39, 40, 41, 44, 45, 46, 47, 48, 49, 50, 51, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I027, I028, I029, I030, I031, I032, I047, I048, I049, I050, I051, I052, I053, I054, I055, I056, I057, I058, I059, I060, I061, I062, I063, I064, I065, I066, I067, I068, I069, I070, I071, I072, I073, I074, I075, I076, I077, I078, I079, I080, I081, I082, I083, I084, I085, I086, I087, I088, I089, I090, I091, I092, I093, I094, I095, I096, I097, I098, I099, I100, I101, I102. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

This migration covers stochastic, pointillist, inkStipple, voronoiStipple and saltPepper. Shape redesign is deliberately excluded: existing mark type, square cell size and deliberate binary morphology remain their current semantics.

## Evidence

`src/gui/main_window.cpp:1713–1731`
```cpp
1713:                      sliderRow(0.01, 0.95, 2, pval(l.params, "density", 0.4), 0.4,
1714:                                set("density")));
1715:         form->addRow(QStringLiteral("Disc size min (px)"),
1716:                      sliderRow(0.5, 100, 1, pval(l.params, "discSizeMin", 1), 1,
1717:                                set("discSizeMin")));
1718:         form->addRow(QStringLiteral("Disc size max (px)"),
1719:                      sliderRow(0.5, 100, 1, pval(l.params, "discSizeMax", 8), 8,
1720:                                set("discSizeMax")));
1721:         auto* colorNoise = new QCheckBox;
1722:         colorNoise->setChecked(l.params.value("colorNoise", false));
1723:         connect(colorNoise, &QCheckBox::toggled, this, [this, &l](bool on) {
1724:             l.params["colorNoise"] = on;
1725:             rebuildStack();
1726:         });
1727:         form->addRow(QStringLiteral("Color noise"), colorNoise);
1728:         form->addRow(QStringLiteral("Color amount"),
1729:                      sliderRow(0, 1, 2, pval(l.params, "colorNoiseAmount", 0.3), 0.3,
1730:                                set("colorNoiseAmount")));
1731:         form->addRow(QStringLiteral("Amplitude"),
```

`src/gui/main_window.cpp:1980–1995`
```cpp
1980:                          sliderRow(1, 64, 0, pval(l.params, "noiseScale", 4),
1981:                                    4, set("noiseScale")));
1982:         form->addRow(QStringLiteral("Noise amount"),
1983:                      sliderRow(0, 2, 2, pval(l.params, "noiseAmount", 1), 1,
1984:                                set("noiseAmount")));
1985:         form->addRow(QStringLiteral("Dot growth (px)"),
1986:                      sliderRow(0, 6, 1, pval(l.params, "minRadius", 1.5), 1.5,
1987:                                set("minRadius")));
1988:         form->addRow(QStringLiteral("Ripple amount (px)"),
1989:                      sliderRow(0, 8, 1, pval(l.params, "rippleAmount", 2.5),
1990:                                2.5, set("rippleAmount")));
1991:         form->addRow(QStringLiteral("Ripple scale (px)"),
1992:                      sliderRow(2, 64, 0, pval(l.params, "rippleScale", 9), 9,
1993:                                set("rippleScale")));
1994:         form->addRow(QStringLiteral("Sharpen"),
1995:                      sliderRow(0, 2, 2, pval(l.params, "sharpen", 0.4), 0.4,
```

`src/gui/main_window.cpp:2089–2107`
```cpp
2089:                      sliderRow(0, 24, 1, pval(l.params, "maxRadius", 0), 0,
2090:                                set("maxRadius")));
2091:         form->addRow(QStringLiteral("Relax iterations"),
2092:                      sliderRow(0, 12, 0, pval(l.params, "iterations", 8), 8,
2093:                                set("iterations")));
2094:         form->addRow(QStringLiteral("Samples / site"),
2095:                      sliderRow(8, 96, 0, pval(l.params, "samples", 32), 32,
2096:                                set("samples")));
2097:         form->addRow(QStringLiteral("Dot scale"),
2098:                      sliderRow(0.25, 2, 2, pval(l.params, "dotScale", 1), 1,
2099:                                set("dotScale")));
2100:         form->addRow(QStringLiteral("Min radius (px)"),
2101:                      sliderRow(0, 4, 2, pval(l.params, "minRadius", 0.5), 0.5,
2102:                                set("minRadius")));
2103:         form->addRow(QStringLiteral("Jitter"),
2104:                      sliderRow(0, 1, 2, pval(l.params, "jitter", 1), 1,
2105:                                set("jitter")));
2106:         form->addRow(QStringLiteral("Tone gamma"),
2107:                      sliderRow(0.25, 4, 2, pval(l.params, "gamma", 1), 1,
```

`src/gui/main_window.cpp:2176–2184`
```cpp
2176:                      sliderRow(0, 0.25, 3, pval(l.params, "amount", 0.03),
2177:                                0.03, set("amount")));
2178:         form->addRow(QStringLiteral("Salt / pepper balance"),
2179:                      sliderRow(0, 1, 2, pval(l.params, "balance", 0.5), 0.5,
2180:                                set("balance")));
2181:         form->addRow(QStringLiteral("Speck size (px)"),
2182:                      sliderRow(1, 4, 0, pval(l.params, "size", 1), 1,
2183:                                set("size")));
2184:         auto* colorful = new QCheckBox;
```

## Expected vs actual

**Expected:** All scalar controls in these five branches have common stepping, validation and undo; ordered pairs and true counts remain valid.

**Actual, per source:** The current branches use independent sliderRow declarations and in-place raw JSON updates.

## Change

Migrate every scalar sliderRow in stochastic, pointillist, inkStipple, voronoiStipple and saltPepper to NumericControl/ParameterSpec/GestureCoordinator. Include conditional polygon vertices, non-dot angles, line lengths/segments, warp and spacing pairs, colour-mode jitter/buckets/bucketSaturation, ink preblur/ripple/sharpen, every Voronoi scalar, and salt amount/balance/size. Route checkbox/combo/color-accept commits through the same canonical transaction path. Apply ordered-pair validation in a single edit, not two callbacks. Keep maxRadius0 as Auto with explicit sentinel display. Keep Gabor-style means out of integer rules; Voronoi iterations/samples and point vertices/segments/phases/buckets remain integers. Do not change dot-growth morphology, add radius/roundness/softness, or reinterpret size units. Preserve markType preset selectors until Section4 is approved.

## Acceptance

No legacy sliderRow remains in these five branches. A key enumeration check includes conditional controls even when hidden by the default mode. Input pair corrections yield one undo entry, not a separate entry per bound. Ink noiseAmount1.01 remains1.01 in canonical state. Salt size remains integer1…4 until a separate design decision. All new assertions NOT RUN.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: descriptor/key enumeration and canonical edit event tests.

## Risk

Conditional controls are easy to omit. Instantiate every markType/colourMode/placement branch in test source and assert its expected key set.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 43: Remove accidental motion-radius truncation and expose effective window bounds

Depends on: 37, 14

Confidence: **CONFIRMED**

Scope: **REPAIR — model-specific fake precision**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/grain/blur_layer.cpp` — snapshot lines 25–30, 147–164, 237–247
- `src/grain/blur_layer.h`
- `src/core/parameter_spec.cpp`
- `src/core/stack.cpp`
- `tests/grain_tests.cpp`

**Shared-file coordination:** `src/core/parameter_spec.cpp` also appears in Tasks 37, 41, 42, 44, 45; `src/core/stack.cpp` also appears in Tasks 4, 5, 6, 36, 50; `tests/grain_tests.cpp` also appears in Tasks 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 25, 26, 27, 28, 29, 30, 31, 32, 33, 35, 37, 38, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I103, I104, I105, I106, I107, I108, I109, I110, I111, I112, I113. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

Motion blur converts radius to ceil(radius) and uses only that integer in the sum, so6.01 and 6.99 consume the same kernel length. Surface and Kuwahara constructors cap radius at 16, while the GUI offers64. Surface retains fractional sigma; Kuwahara uses only an integer window.

## Evidence

`src/grain/blur_layer.cpp:25–30`
```cpp
25: BlurLayer::BlurLayer(BlurLayerParams p) : p_(p) {
26:     p_.radius = std::clamp(p_.radius, 0.5f, 64.0f);
27:     p_.threshold = std::clamp(p_.threshold, 0.01f, 1.0f);
28:     p_.highlightBoost = std::clamp(p_.highlightBoost, 1.0f, 3.0f);
29:     if (p_.mode == BlurMode::Surface || p_.mode == BlurMode::Kuwahara)
30:         p_.radius = std::min(p_.radius, 16.0f); // O(r^2) kernels
```

`src/grain/blur_layer.cpp:147–164`
```cpp
147:     if (p_.mode == BlurMode::Motion) {
148:         int L = std::min(cap, static_cast<int>(std::ceil(p_.radius)));
149:         float ca = std::cos(p_.angle * kPi / 180.0f);
150:         float sa = std::sin(p_.angle * kPi / 180.0f);
151:         for (int y = 0; y < h; ++y)
152:             for (int x = 0; x < w; ++x) {
153:                 float acc[3] = {0, 0, 0};
154:                 int n = 0;
155:                 for (int t = -L; t <= L; ++t, ++n) {
156:                     int dx = static_cast<int>(std::lround(ca * t));
157:                     int dy = static_cast<int>(std::lround(sa * t));
158:                     for (int c = 0; c < 3; ++c)
159:                         acc[c] += sample(x + dx, y + dy, c);
160:                 }
161:                 float b[3] = {acc[0] / n, acc[1] / n, acc[2] / n};
162:                 writeDelta(x, y, b);
163:             }
164:         return;
```

`src/grain/blur_layer.cpp:237–247`
```cpp
237:     // Kuwahara: mean color of the least-varying quadrant.
238:     int R = std::min(cap, std::max(1, static_cast<int>(std::ceil(p_.radius))));
239:     const int qx0[4] = {-R, 0, -R, 0};
240:     const int qy0[4] = {-R, -R, 0, 0};
241:     for (int y = 0; y < h; ++y)
242:         for (int x = 0; x < w; ++x) {
243:             float bestVar = 1e9f;
244:             float best[3] = {0, 0, 0};
245:             for (int q = 0; q < 4; ++q) {
246:                 float sum[3] = {0, 0, 0};
247:                 float lsum = 0.0f, l2sum = 0.0f;
```

## Expected vs actual

**Expected:** Motion radius has a genuinely fractional path; Surface reports its effective continuous range; Kuwahara reports an integer window with no fictitious decimal precision.

**Actual, per source:** Motion discards fractional radius, and two modes offer values beyond the effective cap.

## Change

For Motion compute the existing normalized integer-length kernel result at floor(radius) and ceil(radius), then linearly interpolate the two results by the fractional part. Define length0 as the centre sample. At an exact positive integer, execute the original single-kernel accumulation/order unchanged, preserving integer results. Keep the existing rounded angle/tap geometry and support ceil(radius); do not rewrite all blur modes. Set Surface descriptor to continuous.5…16 and Kuwahara to integer1…16. Canonicalise legacy Kuwahara radius with ceil then clamp to 1…16, explicitly reporting the effective-value migration; legacy Surface values>16 canonicalise to 16 because that is already the constructor’s effective value. Retain other modes’ existing values on preset load. Do not treat Gaussian ceil(kernel support) as truncating sigma. Do not alter bokeh’s intentionally binary disk or Spin/Zoom sampling in this task.

## Acceptance

Unit assertions: radius6.01 uses weights.99/.01 on integer kernels6/7; 6.99 uses.01/.99; radius6 is exactly the original length6 expression. A nonconstant impulse fixture distinguishes6.01 and 6.99 before output quantisation. Kuwahara.5→1, 6.01→7, 64→16; Surface16.01→16. Descriptor and canonical effective values agree. Golden values must be computed independently or captured only by an actual later execution, never invented. NOT RUN.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: pure weighted-kernel and canonical parameter tests.

## Risk

Fractional Motion results necessarily change; exact integer output must not. Deliberate blur quality/style changes are excluded.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 44: Migrate effect, base and common layer controls and close the call-site checklist

Depends on: 42, 43

Confidence: **CONFIRMED**

Scope: **REPAIR — final slider call-site group**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/gui/main_window.cpp` — snapshot lines 2223–2257, 2385–2394, 2595–2627
- `src/core/parameter_spec.cpp`
- `src/gui/style_kit.cpp`
- `tests/grain_ui_tests.cpp`
- `tools/audit_static.py`

**Shared-file coordination:** `src/gui/main_window.cpp` also appears in Tasks 19, 21, 22, 23, 24, 25, 32, 34, 36, 37, 40, 41, 42, 45, 46, 50, 51; `src/core/parameter_spec.cpp` also appears in Tasks 37, 41, 42, 43, 45; `src/gui/style_kit.cpp` also appears in Tasks 39; `tests/grain_ui_tests.cpp` also appears in Tasks 1, 22, 23, 24, 34, 36, 39, 40, 41, 42, 45, 46, 47, 48, 49, 50, 51, 52; `tools/audit_static.py` also appears in Tasks 1, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I103, I104, I105, I106, I107, I108, I109, I110, I111, I112, I113, I114, I115, I116, I117, I118, I119, I120, I121, I122, I123, I124, I125, I126, I127, I128, I129, I130, I131, I132, I133, I134, I135, I136, I137, I138, I145, I146, I147, I148, I149, I150, I151, I152, I156, I157, I158, I159, I160, I161, I162, I163, I164, I165, I166, I167, I168, I169. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

Remaining slider branches cover blur, blackWhite, highPass, invert, hueSat, gradientMap and halation; base controls and common opacity/response controls are separate. This task completes Grain Studio’s migration without removing the legacy adapter used by the sibling app.

## Evidence

`src/gui/main_window.cpp:2223–2257`
```cpp
2223:                      sliderRow(0.5, 64, 1, pval(l.params, "radius", 6), 6,
2224:                                set("radius")));
2225:         if (bm == QStringLiteral("motion"))
2226:             form->addRow(QStringLiteral("Angle (°)"),
2227:                          sliderRow(0, 180, 0, pval(l.params, "angle", 0), 0,
2228:                                    set("angle")));
2229:         if (bm == QStringLiteral("surface"))
2230:             form->addRow(QStringLiteral("Edge threshold"),
2231:                          sliderRow(0.01, 1, 2, pval(l.params, "threshold", 0.15),
2232:                                    0.15, set("threshold")));
2233:         if (bm == QStringLiteral("bokeh"))
2234:             form->addRow(QStringLiteral("Highlight boost"),
2235:                          sliderRow(1, 3, 2, pval(l.params, "highlightBoost", 1),
2236:                                    1, set("highlightBoost")));
2237:     } else if (l.type == "blackWhite") {
2238:         // Photoshop-style per-hue tonal remapping of everything below this
2239:         // layer. 3 washes a hue to white; -2 crushes it to black.
2240:         static const struct { const char* key; const char* name; double def; }
2241:             kBw[] = {{"reds", "Reds", 0.40},       {"yellows", "Yellows", 0.60},
2242:                      {"greens", "Greens", 0.40},   {"cyans", "Cyans", 0.60},
2243:                      {"blues", "Blues", 0.20},     {"magentas", "Magentas", 0.80}};
2244:         for (const auto& row : kBw)
2245:             form->addRow(QString::fromUtf8(row.name),
2246:                          sliderRow(-2, 3, 2, pval(l.params, row.key, row.def),
2247:                                    row.def, set(row.key)));
2248:     } else if (l.type == "highPass") {
2249:         form->addRow(QStringLiteral("Radius (px)"),
2250:                      sliderRow(0.5, 60, 1, pval(l.params, "radius", 8), 8,
2251:                                set("radius")));
2252:         form->addRow(QStringLiteral("Amount"),
2253:                      sliderRow(0, 4, 2, pval(l.params, "amount", 1), 1,
2254:                                set("amount")));
2255:     } else if (l.type == "invert") {
2256:         form->addRow(QStringLiteral("Amount"),
2257:                      sliderRow(0, 1, 2, pval(l.params, "amount", 1), 1,
```

`src/gui/main_window.cpp:2385–2394`
```cpp
2385:                    sliderRow(0, 1, 2, l.opacity, 1.0, [this, &l](double v) {
2386:                        l.opacity = v;
2387:                        rebuildStack();
2388:                    }));
2389: 
2390:         if (hasBlendMode) {
2391:             auto* blendCombo = new QComboBox;
2392:             for (const char* b : kBlendNames)
2393:                 blendCombo->addItem(QString::fromUtf8(b));
2394:             blendCombo->setCurrentText(QString::fromStdString(l.blendMode));
```

`src/gui/main_window.cpp:2595–2627`
```cpp
2595:                sliderRow(-1, 1, 2, get({"brightness"}, 0.0), 0.0, setp({"brightness"})));
2596:     tf->addRow(QStringLiteral("Contrast"),
2597:                sliderRow(-1, 1, 2, get({"contrast"}, 0.0), 0.0, setp({"contrast"})));
2598:     tf->addRow(QStringLiteral("Highlights"),
2599:                sliderRow(-1, 1, 2, get({"highlights"}, 0.0), 0.0,
2600:                          setp({"highlights"})));
2601:     tf->addRow(QStringLiteral("Shadows"),
2602:                sliderRow(-1, 1, 2, get({"shadows"}, 0.0), 0.0,
2603:                          setp({"shadows"})));
2604:     auto* detailBody = addPanel(QStringLiteral("detail"), QStringLiteral("DETAIL"));
2605:     auto* detailForm = new QFormLayout(detailBody);
2606:     detailForm->addRow(QStringLiteral("Clarity"),
2607:                sliderRow(-1, 1, 2, get({"clarity", "amount"}, 0.0), 0.0,
2608:                          setp({"clarity", "amount"})));
2609: 
2610:     // Capture One-style HDR toning: strong highlight recovery / shadow lift
2611:     // plus white and black point shaping, distinct from the fine TONE bells.
2612:     auto* hdrBody = addEditorSection(toneLayout, QStringLiteral("TONAL RECOVERY"),
2613:                                      QStringLiteral("base-recovery"), true);
2614:     auto* hf = new QFormLayout(hdrBody);
2615:     hf->addRow(QStringLiteral("Gamma"),
2616:                sliderRow(0.2, 3, 2, get({"gamma"}, 1.0), 1.0, setp({"gamma"})));
2617:     hf->addRow(QStringLiteral("Highlight recovery"),
2618:                sliderRow(0, 1, 2, get({"hdr", "highlight"}, 0.0), 0.0,
2619:                          setp({"hdr", "highlight"})));
2620:     hf->addRow(QStringLiteral("Shadow lift"),
2621:                sliderRow(0, 1, 2, get({"hdr", "shadow"}, 0.0), 0.0,
2622:                          setp({"hdr", "shadow"})));
2623:     hf->addRow(QStringLiteral("White"),
2624:                sliderRow(-1, 1, 2, get({"hdr", "white"}, 0.0), 0.0,
2625:                          setp({"hdr", "white"})));
2626:     hf->addRow(QStringLiteral("Black"),
2627:                sliderRow(-1, 1, 2, get({"hdr", "black"}, 0.0), 0.0,
```

## Expected vs actual

**Expected:** No Grain Studio scalar slider bypasses the shared control/gesture contract. Effective blur mode ranges agree with the renderer.

**Actual, per source:** Effect/base/common call sites still declare and mutate their values independently.

## Change

Migrate every remaining sliderRow in MainWindow: blur radius/angle/threshold/highlightBoost; six blackWhite channel weights; highPass radius/amount; invert amount; hueSat hue/saturation/vibrancy/lightness; gradientMap midPos; halation threshold/radius/strength/tintRGB; all layer opacity/shadows/highlights/channelGains; base brightness/contrast/highlights/shadows/clarity amount/gamma/HDR controls/whiteBalance temperature+tint/saturation/vibrancy. Use conditional mode descriptors for blur. Integrate export DPI as an integer numeric edit, but keep preferences/export settings outside image undo. Choices, checkboxes and accepted colours remain one canonical transaction each. Keep common input and blend mode enums unchanged. Add a static source checklist that rejects legacy sliderRow calls anywhere in src/gui/main_window.cpp. Preserve the style_kit compatibility wrapper for LRE and existing wheel behavior. Seed, Levels, curve and colour special widgets are covered by their dedicated tasks, not silently omitted.

## Acceptance

A text/static check finds zero sliderRow invocations in MainWindow and still finds the compatibility declaration/definition. Every scalar key in these branches has a descriptor lookup. Surface max16 and Kuwahara integer1…16 must appear through descriptors, not a generic mode-independent radius declaration. Preset load/editor rebuild produces no mutation. Tests NOT RUN.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: static call-site inventory plus existing offscreen callback assertions.

## Risk

Tint and common response parameters can be missed because they are outside the main model switch. Check all of MainWindow, not only the model branches.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 45: Represent the complete unsigned seed without double or int narrowing

Depends on: 4, 40

Confidence: **CONFIRMED**

Scope: **REPAIR — seed identity and unused control**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/gui/main_window.cpp` — snapshot lines 1558–1569, 2467–2477
- `src/gui/seed_edit.h (new)`
- `src/gui/seed_edit.cpp (new)`
- `src/core/parameter_spec.cpp`
- `tests/grain_ui_tests.cpp`
- `CMakeLists.txt`

**Shared-file coordination:** `src/gui/main_window.cpp` also appears in Tasks 19, 21, 22, 23, 24, 25, 32, 34, 36, 37, 40, 41, 42, 44, 46, 50, 51; `src/core/parameter_spec.cpp` also appears in Tasks 37, 41, 42, 43, 44; `tests/grain_ui_tests.cpp` also appears in Tasks 1, 22, 23, 24, 34, 36, 39, 40, 41, 42, 44, 46, 47, 48, 49, 50, 51, 52; `CMakeLists.txt` also appears in Tasks 1, 4, 5, 6, 9, 10, 11, 16, 17, 18, 33, 37, 38, 39, 50. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I153, I154. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

The engine consumes a uint64 seed, while the editor reads through pval/double and stores it in a QSpinBox limited to signed-int maximum. HighPass also receives a seed control although it has no stochastic seed consumption.

## Evidence

`src/gui/main_window.cpp:1558–1569`
```cpp
1558:     const bool isAdj = isAdjustmentType(l.type);
1559:     const bool replacementStyle = l.type == "pointillist" ||
1560:                                   l.type == "inkStipple" ||
1561:                                   l.type == "voronoiStipple";
1562:     const bool deterministic = l.type == "halation" || l.type == "blur";
1563:     // Input routing IS universal: splitIntoPasses() tests fromComposite for
1564:     // every layer with no adjustment check, so routing an adjustment from the
1565:     // composite really does open a new pass.
1566:     const bool hasInput = true;
1567:     const bool hasBlendMode = !isAdj; // blendMode is unread on the adj path
1568:     const bool hasResponse = !isAdj && !replacementStyle && !deterministic;
1569:     const bool hasSeed = !isAdj && !deterministic;
```

`src/gui/main_window.cpp:2467–2477`
```cpp
2467:         auto* seedSpin = new QSpinBox;
2468:         seedSpin->setRange(0, 2147483647);
2469:         seedSpin->setValue(static_cast<int>(pval(l.params, "seed", 1)));
2470:         connect(seedSpin, &QSpinBox::valueChanged, this, [this, &l](int v) {
2471:             l.params["seed"] = v;
2472:             rebuildStack();
2473:         });
2474:         auto* dice = new QPushButton(QStringLiteral("Randomize"));
2475:         connect(dice, &QPushButton::clicked, seedSpin, [seedSpin] {
2476:             seedSpin->setValue(
2477:                 QRandomGenerator::global()->bounded(1, 2147483647));
```

`src/core/stack.cpp:52–54`
```cpp
52: uint64_t seedFromJson(const json& params) {
53:     return params.value("seed", 1ull);
54: }
```

## Expected vs actual

**Expected:** All valid uint64 seed identities survive load, display, edit and save exactly; deterministic effects do not expose an ignored seed.

**Actual, per source:** The editor cannot represent values above 2147483647 and the intermediate double cannot preserve all integers above 2^53.

## Change

Add a decimal uint64 SeedEdit using full-token from_chars or equivalent checked parsing, with domain0…18446744073709551615. Read JSON through its unsigned-integer accessor, never pval/double/static_cast<int>. Invalid/negative/fractional/overflow text must retain the old seed. Up/Down step1; Shift10; Option cannot make an integer fractional; clamp safely at endpoints and coalesce gestures through the shared coordinator. Randomise must write an exact uint64 and one undo event, using an explicit non-security RNG appropriate to this UI; do not claim cryptographic properties. Add model capability metadata and omit seed for highPass and other models that do not consume one. Preserve existing seed values and generator algorithms. Duplicate-with-new-seed must use the same exact path. Register new .cpp units in the existing appropriate CMake target and retain all current target names. Review target membership statically; do not launch a build.

## Acceptance

Round-trip seeds0, 2147483648, 9007199254740993 and 18446744073709551615 exactly through JSON/editor helpers. Reject18446744073709551616, -1, 1.5 and NaN. Search the seed editor path for no double/int narrowing. highPass editor must not contain a seed control; seeded model editors must. NOT RUN.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: parser/JSON and UI construction tests.

## Risk

JSON libraries distinguish signed/unsigned/float numeric variants. Validate the type before conversion and preserve unsigned serialisation.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 46: Preserve unedited Levels values and keep endpoint bounds valid

Depends on: 38, 40, 36

Confidence: **CONFIRMED**

Scope: **REPAIR — precision loss and invalid bounds**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/gui/levels_widget.h`
- `src/gui/levels_widget.cpp` — snapshot lines 138–155, 245–277
- `src/gui/main_window.cpp`
- `tests/grain_ui_tests.cpp`

**Shared-file coordination:** `src/gui/main_window.cpp` also appears in Tasks 19, 21, 22, 23, 24, 25, 32, 34, 36, 37, 40, 41, 42, 44, 45, 50, 51; `tests/grain_ui_tests.cpp` also appears in Tasks 1, 22, 23, 24, 34, 36, 39, 40, 41, 42, 44, 45, 47, 48, 49, 50, 51, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I171, I172, I173, I174, I175, I176, I177, I178, I179, I180, I181, I182, I183, I184, I185, I186, I187, I188, I189, I190, I191. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

syncSpins rounds normalized endpoints to 8-bit integers. spinChanged then reads all five displayed fields after any one edit, quantising unedited graph values. Setting input black to 255 can force input white to 1.02 through max(white, black+.02).

## Evidence

`src/gui/levels_widget.cpp:138–155`
```cpp
138:     inB_->setValue(static_cast<int>(std::lround(v.inBlack * 255)));
139:     inW_->setValue(static_cast<int>(std::lround(v.inWhite * 255)));
140:     mid_->setValue(v.gamma);
141:     outB_->setValue(static_cast<int>(std::lround(v.outBlack * 255)));
142:     outW_->setValue(static_cast<int>(std::lround(v.outWhite * 255)));
143:     syncing_ = false;
144: }
145: 
146: void LevelsWidget::spinChanged() {
147:     if (syncing_) return;
148:     Values& v = vals_[channel_];
149:     v.inBlack = inB_->value() / 255.0;
150:     v.inWhite = std::max(inW_->value() / 255.0, v.inBlack + 0.02);
151:     v.gamma = mid_->value();
152:     v.outBlack = outB_->value() / 255.0;
153:     v.outWhite = outW_->value() / 255.0;
154:     update();
155:     emit valuesChanged();
```

`src/gui/levels_widget.cpp:245–277`
```cpp
245: void LevelsWidget::mouseMoveEvent(QMouseEvent* e) {
246:     if (drag_ == Handle::None) return;
247:     QRect r = histRect();
248:     double f = std::clamp(
249:         (e->position().x() - r.left()) / static_cast<double>(r.width()), 0.0,
250:         1.0);
251:     Values& v = vals_[channel_];
252:     switch (drag_) {
253:     case Handle::InBlack:
254:         v.inBlack = std::min(f, v.inWhite - 0.02);
255:         break;
256:     case Handle::InWhite:
257:         v.inWhite = std::max(f, v.inBlack + 0.02);
258:         break;
259:     case Handle::Mid: {
260:         double pfrac = std::clamp(
261:             (f - v.inBlack) / std::max(v.inWhite - v.inBlack, 1e-3), 0.02,
262:             0.98);
263:         v.gamma = std::clamp(std::log(pfrac) / std::log(0.5), 0.10, 5.0);
264:         break;
265:     }
266:     case Handle::OutBlack:
267:         v.outBlack = f;
268:         break;
269:     case Handle::OutWhite:
270:         v.outWhite = f;
271:         break;
272:     default:
273:         return;
274:     }
275:     syncSpins();
276:     update();
277:     emit valuesChanged();
```

## Expected vs actual

**Expected:** Editing one field changes only that field plus a necessary paired-bound correction; all endpoints remain0…1 and display precision reflects the editable value.

**Actual, per source:** Every field edit round-trips the other four, and the input bound repair can exceed1.

## Change

Replace the all-fields spinChanged slot with keyed edits. Maintain authoritative normalized values and update only the edited component. For paired input endpoints retain the existing minimum.02 separation: editing black clamps it to at most white-.02; editing white clamps it to at least black+.02, within[0, 1]. Validate imported pairs before widget construction. Keep endpoint labels in 0…255 units but use the shared decimal helper with.001 display-unit quantum and base step1; Option step.1 is representable. Keep gamma base step.05 with quantum.001 so Option.005 is exact. Graph movement snaps only the moved value to its corresponding grid, then enforces bounds. Preserve arbitrary valid imported values until that component is edited and display a round-trippable imported value rather than silently re-quantising it. OutBlack/OutWhite reversal remains supported if the engine supports it; do not invent an ordering restriction. Wire one gesture through the existing undo coordinator. Do not change ChannelLevels tone math.

## Acceptance

Initialize inBlack=.123456, inWhite=.876543, gamma1.234; changing only outBlack must leave these three bitwise unchanged in the authoritative state. Setting black to 255 display units with white1 clamps black to.98 or the nearest legal inward grid value; neither endpoint exceeds1. Gamma Shift/Option uses.5/.005. Graph/text edits use the same source value. Add assertions and mark NOT RUN.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: keyed update helper and offscreen edit-state assertions.

## Risk

Changing the display field class can accidentally quantise on construction. Block signals during sync and assert exact nonedited values survive repeated rebuilds.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 47: Prevent duplicate curve knots and invalid drag intervals

Depends on: 4, 40

Confidence: **CONFIRMED**

Scope: **REPAIR — ordered curve geometry**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/gui/curve_widget.h`
- `src/gui/curve_widget.cpp` — snapshot lines 63–68, 197–205, 220–224
- `src/core/curve.cpp` — snapshot lines 8–19
- `tests/grain_ui_tests.cpp`

**Shared-file coordination:** `tests/grain_ui_tests.cpp` also appears in Tasks 1, 22, 23, 24, 34, 36, 39, 40, 41, 42, 44, 45, 46, 48, 49, 50, 51, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I192, I193, I194, I195, I196, I197, I198. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

The editor inserts a point solely by x order, including a duplicate x when the y position is far from the existing handle. Drag bounds use previous.x+.01 and next.x-.01; these can be reversed for valid close imported points. The engine separately deduplicates x, so the drawn/editable knots can disagree with consumed knots.

## Evidence

`src/gui/curve_widget.cpp:63–68`
```cpp
63: void CurveWidget::setPoints(int channel, const std::vector<QPointF>& pts) {
64:     pts_[channel] = pts.size() >= 2 ? pts
65:                                     : std::vector<QPointF>{QPointF(0, 0),
66:                                                            QPointF(1, 1)};
67:     std::sort(pts_[channel].begin(), pts_[channel].end(),
68:               [](const QPointF& a, const QPointF& b) { return a.x() < b.x(); });
```

`src/gui/curve_widget.cpp:197–205`
```cpp
197:         // Add a point at the click position, keeping x order.
198:         QPointF c = toCurve(e->position());
199:         auto& pts = pts_[channel_];
200:         auto it = std::lower_bound(
201:             pts.begin(), pts.end(), c.x(),
202:             [](const QPointF& p, double x) { return p.x() < x; });
203:         dragIdx_ = static_cast<int>(it - pts.begin());
204:         pts.insert(it, c);
205:         emit pointsChanged();
```

`src/gui/curve_widget.cpp:220–224`
```cpp
220:         lo = pts[static_cast<size_t>(dragIdx_) - 1].x() + 0.01;
221:         hi = pts[static_cast<size_t>(dragIdx_) + 1].x() - 0.01;
222:     }
223:     pts[static_cast<size_t>(dragIdx_)] =
224:         QPointF(std::clamp(c.x(), lo, hi), c.y());
```

`src/core/curve.cpp:8–19`
```cpp
8: Curve::Curve(std::vector<CurvePoint> points) : points_(std::move(points)) {
9:     std::sort(points_.begin(), points_.end(),
10:               [](const CurvePoint& a, const CurvePoint& b) { return a.x < b.x; });
11:     // Drop duplicate x to keep segments well-defined.
12:     points_.erase(std::unique(points_.begin(), points_.end(),
13:                               [](const CurvePoint& a, const CurvePoint& b) {
14:                                   return std::abs(a.x - b.x) < 1e-6f;
15:                               }),
16:                   points_.end());
17: 
18:     // Fritsch-Carlson monotone tangents.
19:     size_t n = points_.size();
```

## Expected vs actual

**Expected:** Curve editing always operates on the canonical finite, sorted, unique-x points and never calls clamp with lower>upper.

**Actual, per source:** Insertion and imported close points can create an invalid drag interval and an editor/engine knot mismatch.

## Change

Use the same canonical finite point set for engine and widget. Preserve engine duplicate-x resolution order explicitly rather than inventing a different winner. On insertion at an existing x, select/update that knot instead of inserting another. Do not impose a new.01 spacing on existing valid curves: derive the interior drag interval from actual neighbours with representable strict ordering, and if no interior x is representable, hold x fixed while allowing y. Check interval validity before clamp. Endpoint x remains0/1 only for actual endpoint knots; canonical endpoint insertion must match existing engine policy. Keep interpolation type and valid curve output unchanged. Hook insertion/drag/delete into one gesture each.

## Acceptance

Fixtures with x values .500,.505,.510 never produce lower>upper; duplicate x with different y canonicalises identically in GUI and engine; moving a middle knot cannot cross neighbours; absent/invalid points fail or follow the documented canonical policy without partial mutation. No std::clamp call receives an unchecked neighbour-derived interval. Tests NOT RUN.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: pure knot insertion/bounds helper; GUI event tests add coverage.

## Risk

An aggressive minimum spacing changes legacy curves. Preserve valid close knots; only reject or canonicalise truly invalid/duplicate input.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 48: Repair Blend If ordering in both drag directions

Depends on: 40, 4

Confidence: **CONFIRMED**

Scope: **REPAIR — threshold ordering**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/gui/blendif_bar.cpp` — snapshot lines 90–106
- `src/gui/blendif_bar.h`
- `tests/grain_ui_tests.cpp`

**Shared-file coordination:** `tests/grain_ui_tests.cpp` also appears in Tasks 1, 22, 23, 24, 34, 36, 39, 40, 41, 42, 44, 45, 46, 47, 49, 50, 51, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I137, I138, I145, I146, I147, I148, I149, I150, I151, I152. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

BlendIfBar documents blackLo<=blackHi<=whiteLo<=whiteHi, but its forward-only neighbour repair is insufficient when moving a right-hand handle left through multiple neighbours.

## Evidence

`src/gui/blendif_bar.cpp:90–106`
```cpp
90: void BlendIfBar::mouseMoveEvent(QMouseEvent* e) {
91:     if (drag_ < 0) return;
92:     QRectF r = stripRect();
93:     float f = std::clamp(
94:         static_cast<float>((e->position().x() - r.left()) / r.width()), 0.0f,
95:         1.0f);
96:     v_[static_cast<size_t>(drag_)] = f;
97:     // keep blackLo <= blackHi <= whiteLo <= whiteHi
98:     for (int i = 0; i < 3; ++i)
99:         if (v_[static_cast<size_t>(i)] > v_[static_cast<size_t>(i) + 1]) {
100:             if (i < drag_)
101:                 v_[static_cast<size_t>(i)] = v_[static_cast<size_t>(i) + 1];
102:             else
103:                 v_[static_cast<size_t>(i) + 1] = v_[static_cast<size_t>(i)];
104:         }
105:     update();
106:     emit valuesChanged();
```

## Expected vs actual

**Expected:** All four thresholds remain ordered after every drag, with the existing push-neighbour behavior.

**Actual, per source:** Starting[.1,.2,.3,.4], moving index3 to 0 only repairs index2 late in the loop, leaving index1 greater than index2.

## Change

After assigning the dragged value, propagate left from drag-1 down to 0 with min(current, next); then propagate right from drag+1 up to 3 with max(current, previous). Clamp all inputs to[0, 1] and validate initial imported thresholds in the canonical schema. Preserve the existing push-neighbour semantics, normalized float range, Blend If transfer function and pointer-only display. Do not replace it with a redesigned numeric panel. Keep one pointer gesture in undo.

## Acceptance

Pure tests: [.1,.2,.3,.4], drag3→0 gives[0, 0, 0, 0]; drag0→1 gives[1, 1, 1, 1]. For every handle and a grid of target values, assert0<=v0<=v1<=v2<=v3<=1. Existing ordered input with no edit remains unchanged. Tests NOT RUN.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: exhaustive small-grid threshold propagation assertions.

## Risk

A one-direction patch can break the opposite direction. Test every handle in both directions and preserve the renderer’s threshold formula.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 49: Reject invalid colour text and preserve unedited RGB components

Depends on: 38, 40

Confidence: **CONFIRMED**

Scope: **REPAIR — colour editor input contract**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/gui/color_picker.cpp` — snapshot lines 175–195, 214–225
- `src/gui/color_picker.h`
- `tests/grain_ui_tests.cpp`

**Shared-file coordination:** `tests/grain_ui_tests.cpp` also appears in Tasks 1, 22, 23, 24, 34, 36, 39, 40, 41, 42, 44, 45, 46, 47, 48, 50, 51, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I199, I200, I201, I202, I203, I204, I205. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

Invalid hex on editingFinished returns without repairing the visible text or preventing OK; the dialog then accepts the previous HSV colour. Editing one RGB spin also reconstructs all channels from rounded8-bit field values, discarding finer unedited components selected on the HSV canvas.

## Evidence

`src/gui/color_picker.cpp:175–195`
```cpp
175:     auto fromRgb = [&] {
176:         if (guard) return;
177:         QColor c(rSpin->value(), gSpin->value(), bSpin->value());
178:         float h, s, v;
179:         c.getHsvF(&h, &s, &v);
180:         if (h < 0.0f) h = ch; // preserve hue for greys
181:         setHSV(h, s, v);
182:     };
183:     QObject::connect(rSpin, &QSpinBox::valueChanged, &dlg, [&](int) { fromRgb(); });
184:     QObject::connect(gSpin, &QSpinBox::valueChanged, &dlg, [&](int) { fromRgb(); });
185:     QObject::connect(bSpin, &QSpinBox::valueChanged, &dlg, [&](int) { fromRgb(); });
186:     QObject::connect(hexEdit, &QLineEdit::editingFinished, &dlg, [&] {
187:         if (guard) return;
188:         QString t = hexEdit->text().trimmed();
189:         if (!t.startsWith('#')) t.prepend('#');
190:         QColor c(t);
191:         if (!c.isValid()) return;
192:         float h, s, v;
193:         c.getHsvF(&h, &s, &v);
194:         if (h < 0.0f) h = ch;
195:         setHSV(h, s, v);
```

`src/gui/color_picker.cpp:214–225`
```cpp
214:     auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok |
215:                                     QDialogButtonBox::Cancel);
216:     QObject::connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
217:     QObject::connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
218: 
219:     auto* root = new QVBoxLayout(&dlg);
220:     root->addLayout(top);
221:     root->addWidget(bb);
222: 
223:     setHSV(ch, cs, cv);
224:     if (dlg.exec() != QDialog::Accepted) return QColor();
225:     return QColor::fromHsvF(ch, cs, cv);
```

## Expected vs actual

**Expected:** Accepted text matches the returned colour, and editing one RGB component does not unnecessarily quantise the other two.

**Actual, per source:** Visible invalid hex can be accepted while an older colour is returned; individual RGB edits round-trip all components.

## Change

Keep a canonical floating RGB/HSV state and last-valid text. For an RGB field edit replace only that channel with value/255, retaining the other canonical channels; derive HSV from the resulting full-precision colour. On hex commit require exactly six valid hex digits after optional#; reject incomplete/invalid input visibly and disable acceptance until corrected or explicitly reverted. Escape/Cancel returns no edit. Accept must first commit/validate the focused text. Keep RGB/hex precision intentionally8-bit for edited components; do not redesign this as a 16-bit colour picker. Use shared numeric keyboard behavior for integer RGB fields, but apply only one document edit when the dialog is accepted. Preserve hue for greys where current code intentionally does so.

## Acceptance

Invalid #12ZZ34 cannot yield an Accepted dialog result; corrected #123456 returns that exact RGB8 colour. With canonical green=.123456 and blue=.654321, editing red must preserve green/blue within the existing QColor representation rather than replacing them by rounded8-bit values. Cancel produces no stack/undo mutation. Tests NOT RUN.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: parser/state-update helpers and dialog acceptance event tests.

## Risk

QColor itself may quantise to its supported representation. The guarantee is no extra8-bit round-trip of untouched components, not arbitrary precision beyond QColor.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 50: Move expensive model construction behind validated edit coalescing

Depends on: 36, 22, 23, 44

Confidence: **CONFIRMED**

Scope: **REWRITE — edit-to-render scheduling seam**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/gui/main_window.h`
- `src/gui/main_window.cpp` — snapshot lines 749–752, 1268–1285
- `src/core/stack.h`
- `src/core/stack.cpp`
- `src/core/model_cache.h (new)`
- `src/core/model_cache.cpp (new)`
- `tests/grain_ui_tests.cpp`
- `CMakeLists.txt`

**Shared-file coordination:** `src/gui/main_window.h` also appears in Tasks 22, 23, 24, 40, 51; `src/gui/main_window.cpp` also appears in Tasks 19, 21, 22, 23, 24, 25, 32, 34, 36, 37, 40, 41, 42, 44, 45, 46, 51; `src/core/stack.h` also appears in Tasks 4, 8, 27; `src/core/stack.cpp` also appears in Tasks 4, 5, 6, 36, 43; `tests/grain_ui_tests.cpp` also appears in Tasks 1, 22, 23, 24, 34, 36, 39, 40, 41, 42, 44, 45, 46, 47, 48, 49, 51, 52; `CMakeLists.txt` also appears in Tasks 1, 4, 5, 6, 9, 10, 11, 16, 17, 18, 33, 37, 38, 39, 45. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I206, I207, I208, I209, I210, I211, I212, I213, I214, I215, I216, I217, I218, I219, I220, I221, I222, I223, I224, I225, I226. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

The application already debounces preview120 ms and histograms150 ms. However rebuildStack synchronously reparses and constructs the entire model stack before those timers start, on each successful callback. Therefore the debounce does not protect expensive model constructors or repeated unchanged-model allocation.

## Evidence

`src/gui/main_window.cpp:749–752`
```cpp
749:     debounce_ = new QTimer(this);
750:     debounce_->setSingleShot(true);
751:     debounce_->setInterval(120);
752:     connect(debounce_, &QTimer::timeout, this, &MainWindow::startRender);
```

`src/gui/main_window.cpp:1268–1285`
```cpp
1268: void MainWindow::rebuildStack() {
1269:     try {
1270:         stack_ = std::make_shared<GrainStack>(loadStackFromJson(stackJson().dump()));
1271:         recordEdit();
1272:         if (lockedLayer_ >= 0) {
1273:             if (lockedLayer_ >= static_cast<int>(layers_.size()) ||
1274:                 prefixDumpFor(lockedLayer_) != lockedPrefixJson_)
1275:                 discardLock(QStringLiteral(
1276:                     "Render lock discarded — layers at or below it changed"));
1277:             else
1278:                 rebuildSuffixStack();
1279:         }
1280:         ++stackRev_;
1281:         previewCache_.clear();
1282:         updateFlowDiagram();
1283:         if (histDebounce_) histDebounce_->start(); // refresh chained histograms
1284:         schedulePreview();
1285:     } catch (const std::exception& e) {
```

`src/grain/spectral.cpp:18–34`
```cpp
18: // FFTW plans are shared across render threads via the thread-safe
19: // new-array execute API; creation happens once, in the constructor.
20: struct FftPlan {
21:     fftwf_plan plan = nullptr;
22:     FftPlan() {
23:         int n = Spectral::kBlock;
24:         fftwf_complex* buf = fftwf_alloc_complex(static_cast<size_t>(n) * n);
25:         plan = fftwf_plan_dft_2d(n, n, buf, buf, FFTW_BACKWARD, FFTW_ESTIMATE);
26:         fftwf_free(buf);
27:     }
28:     ~FftPlan() { if (plan) fftwf_destroy_plan(plan); }
29: };
30: 
31: const fftwf_plan& sharedPlan() {
32:     static FftPlan p;
33:     return p.plan;
34: }
```

## Expected vs actual

**Expected:** A validated edit updates authoritative state and undo immediately, but expensive immutable model construction is coalesced/cached and never leaves an accepted-looking control paired with an older effective stack after failure.

**Actual, per source:** Full model construction precedes debounce; an exception reports a stale preview but leaves raw UI state already changed.

## Change

Separate canonical parameter validation from materialisation. Cache immutable model instances by model type plus all canonical engine parameters and backend identity; shared opacity/blend/response/input settings belong to the layer wrapper, not the model key unless consumed by construction. Reuse unchanged models for base/common edits. Schedule changed-model construction after the existing edit debounce, capturing document/edit epoch and invalidating old work immediately. A failed construction must surface a specific error and restore the last materialisable canonical state as one coherent transaction, or mark the uncommitted edit visibly invalid without pretending it is rendered; choose restoration for this implementation. Do not roll back newer edits on an old job failure. Bound cache memory and evict by ownership/budget. No renderer math, timer-shortening performance guesses, or promise that draft rendering is exact. Register new .cpp units in the existing appropriate CMake target and retain all current target names. Review target membership statically; do not launch a build.

## Acceptance

Inject a counting model factory:100 same-control edits inside one debounce window cause one final changed-model construction; an opacity-only edit reuses all model objects; editing modelA leaves modelB cached. Factory failure at epochN cannot restore over epochN+1. Undo contains the validated burst but state restoration/failure policy is tested explicitly. Add static check that loadStackFromJson/materialise is not called synchronously by every numeric value callback. NOT RUN.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: injected factory, synthetic clock and state-machine tests; no performance benchmark required.

## Risk

Shared mutable model caches can create races. Cache only immutable/thread-safe instances, include all constructor inputs in keys and keep job snapshots owned until completion.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 51: Make RAW development options an undoable document edit

Depends on: 20, 19, 22, 36

Confidence: **CONFIRMED**

Scope: **REWRITE — document edit-state boundary**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `src/gui/main_window.h` — snapshot lines 87–102
- `src/gui/main_window.cpp` — snapshot lines 825–834, 2580–2585
- `src/gui/image_document.h`
- `tests/grain_ui_tests.cpp`

**Shared-file coordination:** `src/gui/main_window.h` also appears in Tasks 22, 23, 24, 40, 50; `src/gui/main_window.cpp` also appears in Tasks 19, 21, 22, 23, 24, 25, 32, 34, 36, 37, 40, 41, 42, 44, 45, 46, 50; `src/gui/image_document.h` also appears in Tasks 19, 20; `tests/grain_ui_tests.cpp` also appears in Tasks 1, 22, 23, 24, 34, 36, 39, 40, 41, 42, 44, 45, 46, 47, 48, 49, 50, 52. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

**Inventory references:** I170. The context/change below is self-contained; these rows are supporting audit references, not missing instructions.

## Context

RAW highlight selection writes a global preference then reopens the same path. EditState includes layers/base/lookVersion/selection but no decoder options or source snapshot identity; reopening clears the existing history. This is a parameter change outside the otherwise central stack undo path.

## Evidence

`src/gui/main_window.h:87–102`
```cpp
87:     struct EditState {
88:         std::vector<UiLayer> layers;
89:         nlohmann::json base;
90:         int lookVersion = 2;
91:         int selection = -1;
92:     };
93:     class EditCommand;
94:     EditState editState() const;
95:     void restoreEditState(const EditState& state);
96:     void recordEdit();
97:     QUndoStack* undoStack_ = nullptr;
98:     EditState lastEditState_;
99:     std::string lastEditJson_;
100:     bool restoringEdit_ = false;
101:     uint64_t nextGesture_ = 0;
102:     uint64_t activeGesture_ = 0;
```

`src/gui/main_window.cpp:825–834`
```cpp
825:         QMessageBox::warning(this, QStringLiteral("Open Image"), err);
826:         return false;
827:     }
828:     doc_ = std::move(doc);
829:     // A new source begins a new editing session, retaining its current look.
830:     if (undoStack_) undoStack_->clear();
831:     lastEditState_ = editState();
832:     lastEditJson_ = stackJson().dump();
833:     discardLock({});
834:     const ImageInfo& info = doc_->info();
```

`src/gui/main_window.cpp:2580–2585`
```cpp
2580:         connect(hl, &QComboBox::currentIndexChanged, this, [this](int i) {
2581:             int m = i == 0 ? 0 : i == 1 ? 2 : 3;
2582:             QSettings().setValue(QStringLiteral("rawHighlight"), m);
2583:             QString rp = doc_ ? doc_->path() : QString();
2584:             if (!rp.isEmpty())
2585:                 QTimer::singleShot(0, this, [this, rp] { openImagePath(rp); });
```

## Expected vs actual

**Expected:** Changing RAW highlight recovery is one undoable edit with an immutable decoded result and does not discard earlier layer/base edits.

**Actual, per source:** RAW redevelopment is implemented as opening a new document and loses its history/state relationship.

## Change

Extend document edit state with immutable ReaderOptions and decoded snapshot identity. Redevelop the current original source into a new owned snapshot under a captured document/edit epoch; commit option+snapshot together only on success, preserving layers/base and prior history. Undo/Redo restores the captured option and corresponding snapshot, not a new decode using global settings. QSettings may supply the default for a newly opened RAW file, but is not authoritative for an existing edit/export. Keep new-file Open as a history boundary. Account retained snapshots against disk budget: share identical snapshots, release when no history/job owns them, and reject redevelopment before allocation if it cannot be budgeted rather than secretly discarding undo. Do not implement non-RAW decoder features.

## Acceptance

State tests: add layer, change RAW option, Undo restores old option+snapshot while retaining the layer; second Undo removes the layer. Redo restores the exact captured new snapshot. Failed or stale redevelopment changes no current state/history. Search RAW change callback for no openImagePath call. No rendering test is claimed executed; NOT RUN.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: mocked decoder and document/undo state transitions.

## Risk

History can retain large files. Explicit snapshot ownership/budget is required; a fixed200-command limit alone is not a disk-space guarantee.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


---

# TASK 52: Close the source-only regression matrix without asserting unrun success

Depends on: 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51

Confidence: **CONFIRMED**

Scope: **REPAIR — integration evidence and handoff closure**

**Execution constraint:** inspect/edit source only. Do not build or launch either application. Added C++/Qt tests are specifications marked **NOT RUN** unless an actual isolated execution later becomes available. Do not invent passing tests, rendered pixels, timings or a reproduced crash. Apply this task only after its prerequisites exist in the repo. If cited code materially differs, report the mismatch rather than applying a guessed patch.

## Files

- `tests/grain_tests.cpp`
- `tests/grain_ui_tests.cpp` — snapshot lines 154–173
- `tools/audit_static.py`
- `docs/audit/verification.md`
- `docs/audit/regression_matrix.md (new)`

**Shared-file coordination:** `tests/grain_tests.cpp` also appears in Tasks 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 25, 26, 27, 28, 29, 30, 31, 32, 33, 35, 37, 38, 43; `tests/grain_ui_tests.cpp` also appears in Tasks 1, 22, 23, 24, 34, 36, 39, 40, 41, 42, 44, 45, 46, 47, 48, 49, 50, 51; `tools/audit_static.py` also appears in Tasks 1, 44; `docs/audit/verification.md` also appears in Tasks 1. Implement serially on one integration branch; a shared test file alone is still a merge conflict risk.

## Context

The audit is source-only. Existing or added assertions are valuable specifications, but cannot be called passing without an actual execution. Architectural patches span readers, colour, stage execution, controls and async state; a final matrix must make uncovered combinations visible.

## Evidence

`CMakeLists.txt:249–252`
```cpp
249: enable_testing()
250: add_executable(grain_tests tests/grain_tests.cpp)
251: target_link_libraries(grain_tests PRIVATE graincore)
252: add_test(NAME grain_tests COMMAND grain_tests)
```

`CMakeLists.txt:271–277`
```cpp
271: if(TARGET GrainStudio)
272:   get_target_property(GRAIN_UI_SOURCES GrainStudio SOURCES)
273:   list(REMOVE_ITEM GRAIN_UI_SOURCES src/gui/app_main.cpp ${GRAINSTUDIO_ICON})
274:   add_executable(grain_ui_tests tests/grain_ui_tests.cpp ${GRAIN_UI_SOURCES})
275:   target_link_libraries(grain_ui_tests PRIVATE graincore Qt6::Widgets)
276:   add_test(NAME grain_ui_tests COMMAND grain_ui_tests)
277:   set_tests_properties(grain_ui_tests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
```

`tests/grain_ui_tests.cpp:154–173`
```cpp
154:         // Drive the actual slider callback through many values in one mouse
155:         // gesture: one Undo must return all the way to the original value.
156:         const auto beforeDrag = Access::state(window);
157:         const int count = history->count();
158:         QMouseEvent press(QEvent::MouseButtonPress, QPointF(1, 1), QPointF(1, 1),
159:                           Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
160:         QApplication::sendEvent(&window, &press);
161:         auto* slider = Access::slider(window);
162:         check(slider, "layer has a slider");
163:         const int value = slider->value();
164:         for (int i = 1; i <= 6; ++i) slider->setValue(value + i);
165:         QMouseEvent release(QEvent::MouseButtonRelease, QPointF(1, 1), QPointF(1, 1),
166:                             Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
167:         QApplication::sendEvent(&window, &release);
168:         check(history->count() == count + 1, "one drag is one undo command");
169:         const auto afterDrag = Access::state(window);
170:         history->undo();
171:         check(Access::state(window) == beforeDrag, "undo whole slider gesture");
172:         history->redo();
173:         check(Access::state(window) == afterDrag, "redo whole slider gesture");
```

## Expected vs actual

**Expected:** Every repaired contract has a specific assertion, source check, and truthful execution status; only a few native UI observations remain for the owner.

**Actual, per source:** The supplied source contains tests, but their existence does not establish these contracts or prove this dirty snapshot matches the binary.

## Change

Add a matrix covering all 19 layer types, source-original versus composite input, disabled/opacity0, seeds0/1/2^53+1/UINT64_MAX where supported, tile sizes64/127/512/1024, crop origin at tile edges/half-coordinate cases, normal and reversed tile evaluation order, RGB/gray/RGBA, 8/16-bit inputs and outputs, valid RGB/gray ICC plus malformed/mismatched profiles, and exact CPU versus explicitly approximate draft backend. Use small deterministic fixtures for behavior; use checked arithmetic and fake sparse stores for 40000 px scale, never allocate a 40k-square unit fixture. Add no-op-stack exact sample preservation, boundary support, immutable snapshot/cache/undo and fault-injection assertions from the tasks. Keep a recorded expected-result rationale, not newly invented golden bytes. Run only stdlib static checks and git diff --check where available. List all C++/Qt tests as NOT RUN unless actual execution is later supplied. Do not weaken failing assertions to make the ledger look complete. Cross-platform bit identity is not an acceptance claim.

## Acceptance

Every task number has a matrix row and each row has one of SOURCE CHECKED, ASSERTION ADDED—NOT RUN, OWNER CHECK PENDING, or BLOCKED with reason. No entry says PASS merely because source was read. Static command output lists exactly which checks were performed. The owner list is limited to the consolidated checks in Section4. All overlaps/dependencies and any unresolved implementation deviations are recorded.

Static baseline: inspect the diff and new fixtures, run `git diff --check`, and use `python3 tools/audit_static.py --repo . --check` after Task 1 is present. Those commands must not build or launch the app. Report which checks actually ran. Do not report an unrun C++ assertion as a passed test.

## Testable

Yes: the matrix specifies executable tests; execution remains explicitly unavailable. Source checks only establish their stated structural properties.

## Risk

A matrix can become ceremonial. Each row must name concrete values and the exact helper/code path being pinned; mark missing coverage instead of replacing it with a generic “works”.

## Required completion note

Return changed files, the source invariant now established, exact checks performed, added assertions with their execution status, and any blocked requirement. Do not expand into Section 4 design work or unrelated refactoring. Source line numbers refer to the original audit snapshot and will move after earlier tasks.


## Section 4 — Discussion, not tasks

No item in this section authorizes a smaller model to redesign a generator. Existing presets and interface structure remain the default. A DESIGN item can have a likely repair-sized or rewrite-sized implementation, but it is not an implementation task until the owner chooses its semantics.

### D01 — Independent mark size, roundness and edge softness

**DESIGN — generator/UI extension; REWRITE of mark geometry/coverage if selected.** The requested direction is three independent parameters, not a square/circle preset selector:

- **Size:** define a physical geometric measure, preferably full bounding-box width/diameter in image pixels, with any existing radius field explicitly migrated rather than silently relabeled.
- **Roundness:** continuous 0 = square, 1 = circle. Intermediate values must be a documented shape family, not a mixture of two differently seeded images.
- **Edge softness:** a separate geometric transition width in image pixels. Zero softness still needs pixel-coverage antialiasing; it should mean a hard mathematical boundary, not an aliased staircase.

This is a desired design change, not evidence that the current salt-and-pepper square renderer malfunctions. Its integer `size` divides global pixel coordinates into cells; the hash classifies each entire cell. No dot centre/radius/roundness representation exists to expose with a slider (`src/grain/salt_pepper.cpp:9–38`). Adding a radius widget alone would not create round grains.

#### Option A: superellipse

For equal half-extents `h`, use the interior test

`(|x|/h)^p + (|y|/h)^p <= 1`.

At `p=2` this is a circle; the limit `p→∞` is a square. One possible roundness mapping is `p=2/r` for `0<r<=1`, with an explicit max-norm square branch at `r=0`. That mapping is a proposal, not perceptually uniform roundness. Large exponents require numerically stable evaluation and special treatment at the square endpoint.

The implementation tradeoff is the softness control. The implicit function above is **not a signed Euclidean distance**. Applying the same `smoothstep` width to its raw value gives different physical edge widths at different slopes/roundness. A gradient-normalized near-boundary approximation or a proper distance solve is needed to make “1 pixel softness” approximately or exactly consistent. Superellipse shapes are useful when the desired intermediate family has smoothly changing squareness across the whole contour, but the edge metric requires additional work.

The analytic hard-shape area, derived by integrating one quadrant, is

`A = 4*h²*Γ(1+1/p)² / Γ(1+2/p)`.

This provides an area normalization target; it does not include antialiasing, soft coverage, clipping or overlap.

#### Option B: rounded-square signed distance

For a square half-extent `h`, let the corner radius be `c = roundness*h`. With `q = abs(position) - (h-c)` componentwise, the signed distance is

`d = length(max(q,0)) + min(max(q.x,q.y),0) - c`.

At `c=0` it is a square; at `c=h` it is a circle. This is a rounded-square family, not the same intermediate family as a superellipse. Distance is in image-pixel units, making a separate softness parameter straightforward. Define hard coverage from the pixel integral of `d<=0`; for soft edges, define a documented coverage transition around `d=0`, then integrate that coverage over the pixel. A cheap sampling approximation must be specified and tested independently of tile dimensions.

Its hard area is

`A = 4*h² - (4-π)*c²`.

This follows by replacing four corner squares of side `c` with four quarter-circles. It is a particularly simple area formula for tests and normalization. For this requested three-control interface, a rounded-square SDF provides the simpler distance/softness contract. That is an implementation recommendation for the owner’s design decision, not permission for the repair tasks to add it.

**Both options need one shared coverage function**, global coordinates, deterministic subpixel sampling, geometry-aware halo support and an explicit size unit. Shape and softness must not advance placement/colour RNG streams or move the mark centres. Existing seed/placement should be held fixed when only roundness changes. Salt-and-pepper cannot preserve its entire square-cell appearance at every nonzero roundness while also claiming independent isolated marks; that compatibility boundary needs an explicit new mark mode or preset version.

#### The second-order problem: shape changes tone

Holding bounding width fixed, a square has area `4h²`; a circle has area `πh²`. Square-to-circle therefore reduces isolated hard-mark area to `π/4`, about **78.54%**, before overlap or antialiasing. A darker background showing through a white mark, or a lighter background showing through a black mark, changes the sign but not the geometric issue. Roundness is not automatically tone-neutral.

There are two coherent policies:

**Geometric-size policy:** width truly remains fixed; shape and softness are allowed to change coverage/tone. This is transparent for a texture generator. Tone/density remains a separate creative adjustment.

**Tone-preserving policy:** preserve target integrated mark coverage by changing geometric scale, count/density or contrast. At the square/circle endpoints, equal isolated hard area requires circle half-extent `2h/√π`, about **1.12838h**. The bounding width no longer stays fixed. The UI must not promise both fixed width and fixed area without disclosing which other parameter compensates.

Softness complicates this further. The relevant quantity is the integrated coverage `A_eff = ∫α(x,y)dxdy`, not the hard contour’s area. Depending on edge profile, clipping and overlap, increasing softness may change this integral and therefore tone. An area-normalized lookup or a small deterministic root solve can hold `A_eff` fixed. A raw blur radius does not guarantee that result.

For an ideal uncorrelated Poisson placement with opaque equal-area marks, the union coverage is `1-exp(-λA_eff)`; the inverse density for target coverage `f` is `λ=-log(1-f)/A_eff`. This is a model calculation under those assumptions, **not** a claim that the current capped, correlated or layered generators obey it. Pointillist overprint, Voronoi relaxation, salt/pepper polarity mixing and morphology-based ink patterns have different overlap/acceptance rules; their tonal normalization must be derived from their own representation.

#### Halftone dot area must be addressed explicitly

There is **no Grain Studio halftone layer in this source registry**; LRE owns separate screening code. A future shared mark library could be reused there, but the current task pack does not edit LRE’s tone reproduction (`src/core/stack.cpp:378–442`; sibling code under `src/screen` and `src/tilegui`).

For a cell-based halftone, dot coverage is the encoded tone mechanism. Under a chosen polarity and linear/encoded-light convention, a cell of area `C` targeting coverage `f` should integrate to `f*C`. Merely retaining the old radius when roundness changes alters the tone curve. Solve size against the **clipped cell-integrated coverage**, including softness and antialiasing, rather than only the isolated shape area. At large dot sizes, overlap, cell boundaries and highlight/shadow topology can invalidate the simple area formula. A monotonic coverage-to-size lookup with explicit endpoint saturation is a practical alternative. Complementary highlight holes may require a polarity transition; that is not just a radius normalization.

Before implementing, the owner must choose whether roundness preserves width or tone, and whether “tone” is encoded image value, linear-light coverage or an output-calibrated device response. There is no single neutral answer to those different purposes.

#### Which present models can use the new geometry?

**Salt-and-pepper:** yes, after replacing its cell-fill representation with cell-anchored marks and explicit coverage. Preserve classification/hash identity while deciding whether marks can extend beyond cells, overlap and reveal the source between them. This is more than a new control (`src/grain/salt_pepper.cpp:18–38`).

**Stochastic discs:** yes, the existing centres/radii provide a natural insertion point. A one-pixel coverage transition currently couples geometric edge handling to the renderer; replace it with the selected shape/softness model only after the tone policy is approved (`src/grain/stochastic.cpp:55–106`).

**Voronoi Stipple:** yes for rasterized marks, after exact global placement is stabilized. Radius currently derives from mass and is capped; changing area without renormalizing that mass-to-coverage mapping changes tone. Adaptive split capacity also depends on mark capacity, so shape should not accidentally alter topology unless that is explicitly intended (`src/grain/voronoi_stipple.cpp:375–380, 399–432, 447–461, 497–567`).

**Pointillist:** yes for dot/square-like marks. Polygon and line modes already have other geometry: “roundness” could mean corner rounding, end caps or square-to-circle, which are not the same operation. Limit the first design to discrete dot/square marks rather than overloading all modes (`src/grain/pointillist.cpp:290–354`).

**Ink Stipple:** not as a simple per-dot substitution. It produces a thresholded/morphological mask, including binary disk dot growth, rather than an independent list of separable circular marks. Independent mark size/roundness would require a new mark representation or a deliberately chosen morphology-distance operation; do not promise that an SDF slider alone solves it (`src/grain/ink_stipple.cpp:177–246, 435–457`).

**Physical Grain:** it has stochastic grain/disc geometry, but its optical/statistical model should not be casually relabeled as generic square/circle marks. A new artistic-shape variant would need its own coverage/statistical normalization (`src/grain/physical_grain.cpp:27–70, 126–157`).

**Out of scope for this mark control:** Spectral and Gabor synthesize fields/wave packets, not independently rasterized dot boundaries. Wavelet and Cellular noise likewise produce scalar fields. Roundness is not an existing object property there. Crystal has faceted geometry but needs a separate shape-family decision. Reaction–diffusion is absent; a future reaction–diffusion field would also not gain a meaningful per-mark corner radius without segmentation or another model change (`src/grain/spectral.cpp:56–91, 139–177`; `src/grain/gabor_noise.cpp:32–87`; `src/grain/wavelet_noise.cpp:136–158`; `src/grain/cellular_noise.cpp:50–115`; `src/grain/crystal.cpp:76–138`).

### D02 — Deliberately quantised kernels, plateaus and quality caps

**DESIGN — local quality repair or algorithm REWRITE depending on the selected option.** These are not silently converted into implementation tasks:

**Bokeh radius and Ink Stipple dot growth.** Binary disk support changes when a radius crosses a lattice distance `sqrt(dx²+dy²)`. A fractional value is not necessarily fake; the set of thresholds is not just the integers. Option one: retain the binary operation and expose its discrete support/coverage character. Option two: introduce fractional coverage kernels or distance-based morphology with a new compatibility version. The latter changes the look (`src/grain/blur_layer.cpp:115–144`; `src/grain/ink_stipple.cpp:223–246, 435–457`).

**Film Grain’s minimum pitch, High Pass’s minimum sigma and bounded blur kernels.** Their floors/caps are deliberate implementation limits. Option one: explain the effective limit and preserve the current look; option two: remove or rescale it with a new quality contract. A generic “all decimals must change the image” patch would damage these models (`src/grain/film_grain.cpp:82–89`; `src/grain/high_pass.cpp:9–39`; `src/grain/blur_layer.cpp:60–63`).

**Pointillist candidate cap.** Exact placement limits candidates per cell to 512. At extreme small-spacing/large-cell combinations, requested density is not unconstrained. Option one: retain/document the cap; option two: use a different bounded candidate enumeration with a deliberate compatibility change. A smaller model must not remove this cap without a resource plan (`src/grain/pointillist.cpp:182–215`).

**Spin/Zoom and draft approximations.** Fixed rounded sampling, context caps, decimated marks and GPU float calculations are approximation choices, not proof of a particular observed defect. Exact output and Draft need different claims. Option one: clearly retain approximate preview/quality limits; option two: define a higher-quality sampling path and independently bound its resource use (`src/grain/blur_layer.cpp:167–200`; `src/grain/pointillist.cpp:175–195`; `src/grain/voronoi_stipple.cpp:149–176`).

### D03 — Working gamut, blending domain and preset compatibility

**DESIGN — REWRITE if a new colour-processing contract is selected.** The current application’s working values are bounded encoded sRGB. A linear intermediate used during ICC conversion is not the same as linear-light layer blending. The pipeline’s actual blend path, not the unused/commentary intention of a helper, determines the result (`src/core/pipeline.cpp:126–176, 195–215`; `src/core/blend.h:28–57`).

One direction is to preserve this legacy look, make profile interpretation/exact preview correct, bypass identity conversions and disclose gamut clipping for enabled edits. The other is a new versioned, extended-gamut float working pipeline with explicit blend/mask/luma conventions. That would affect base adjustments, channel-dependent noise response, blend functions, ICC boundary handling, checkpoints and preset compatibility. It cannot be hidden in a “preserve ICC” patch. The owner must decide whether existing appearance or wide-gamut edit fidelity takes precedence for a new look version.

### D04 — Spatial scale, periodic textures and the meaning of byte identity

**DESIGN — REWRITE of coordinate/scale policy if new semantics are selected.** There are three independent decisions.

**Scale:** retain physical-size parameters relative to a 36 mm reference width, or add an explicit pixel-scale mode. A copied preset across dimensions will differ under physical scaling by design (`src/grain/physical_grain.cpp:27–31`; `src/grain/halation.cpp:16–20`).

**Periodic output:** partition-independent rendering alone, or truly edge-repeatable textures. Periodic output requires a periodic hash/domain and periodic neighborhoods/iterative boundaries, not just more overlap. Image-conditioned layers also need a policy for nonperiodic input edges (`src/core/rng.h:13–26`; `src/core/pipeline.cpp:252–354`).

**Byte identity:** final decoded samples on a fixed backend, entire encoded files, or cross-platform/cross-version output. The pack targets the first. Whole-file and cross-platform guarantees need canonical metadata and explicitly frozen numerical/encoder behavior. They are not established by existing integer hashing.

### D05 — Supported image variants and transparency policy

**DESIGN — bounded REPAIR for explicit rejection; decoder/output extension if support is selected.** The current reader/writer abstractions are centered on 1/3/4 channels and 8/16-bit integer pixels; not every valid TIFF/PNG/JPEG variant is a supported workflow. Tagged gray+alpha PNG, interlaced PNG, non-top-left orientation, tiled/other TIFF layouts and gray+alpha export need explicit scope. The tasks prefer a clear safe error over adding a large unverified conversion branch (`src/io/image_io.h`; `src/io/tiff_io.cpp:20–81`; `src/io/png_io.cpp:31–53`; `src/io/jpeg_io.cpp:40–50`).

For RGBA-to-gray, choose gray+alpha preservation or compositing against a specified matte. Dropping alpha silently is not a third neutral option. For rotated images, choose a normalized orientation adapter or keep an explicit unsupported-orientation error. These policies should be decided before treating rejection as a usability bug.

### D06 — Resource limits, performance and persistence expectations

**DESIGN — configuration/storage extension where selected.** The pack makes memory and scratch space explicit, but cannot infer an acceptable RAM limit, free-disk reserve or wait threshold from source. Exact high-iteration Voronoi at 40k-square can be computationally large even with bounded storage. Choose a safe default resource budget and whether an owner can override it. No timeout should silently reduce the requested output quality.

Image and grain-plate exports are separately staged outputs, not a proven atomic two-file transaction. Pair-level transaction semantics would need another design. Layout/default/export preferences are stored through QSettings in several paths; this audit did **not** establish a general “settings never persist” defect. The RAW setting is a confirmed document-state/undo problem, already tasked. Whether image edits should autosave or recover after a crash is a separate feature, not evidence of a missing undo entry (`src/gui/main_window.cpp:529–540, 2744–2827, 3206–3229`; `src/gui/file_safety.cpp:31–47`).

## Primary API references

Local file/line citations refer to the audited snapshot and are authoritative for application behavior. These external references establish narrow library contracts only; they do not establish which linked binary was shipped.

[R1] libpng manual, reading transforms, `png_read_update_info` and interlace handling: https://libpng.org/pub/png/libpng-manual.txt — consulted 18 September 2026. Transform configuration must precede the one-time update; Adam7 requires its own pass handling.

[R2] Qt `QAbstractSpinBox` documentation, keyboard tracking and step modifiers: https://doc.qt.io/qt-6/qabstractspinbox.html — consulted 18 September 2026. Keyboard tracking is enabled by default; native modifiers are not the owner’s explicitly selected Shift/Option application contract.

[R3] libtiff `TIFFFlush`: https://libtiff.gitlab.io/libtiff/functions/TIFFFlush.html — consulted 18 September 2026. The return value reports failure/success; relying only on a void close loses that reporting opportunity.

No downloaded external image, font, application binary or third-party article is included in this pack.

#### Three consolidated owner-only checks

These are observations at the UI, not acceptance requirements for downstream models. Do not ask the owner to provoke an out-of-memory crash, damage an input file or repeat every unit fixture manually.

**Owner check A — numeric control and undo, after the control changes reach a build.** Add a Film Grain layer with custom settings. Set Amplitude to 1.00. Focus its numeric field, press Up five times within a burst, then Undo once: the field must return to 1.00. Repeat with the slider focused. Verify Shift applies ten times the displayed base increment and Option one tenth where available. Click an empty point on the track: the handle should jump there rather than page toward it. Clear the numeric text or paste `nan`, then leave the field: the committed value must remain valid and unchanged. This one sequence covers native focus/style behavior that source cannot visually certify.

**Owner check B — profiled 16-bit exact preview and export.** Open a known 16-bit RGB TIFF with a valid embedded non-sRGB profile and saturated coloured areas. Add one visible base adjustment plus one composite-input layer. At 100% view, wait until the UI explicitly reports Exact, export 16-bit TIFF, and compare the same crop with colour management enabled in the viewer. Record any visible colour/tonal or spatial mismatch; do not treat a visual match as proof of byte identity. Repeat the same comparison on one tagged grayscale file only if grayscale is part of the owner’s workflow. Core sample equality remains a unit-test assertion, not an eyeball test.

**Owner check C — document/job identity and original symptom capture.** With a costly Voronoi preview requested on image A, immediately open a visually different image B; no completed A result or locked bake should later replace B. Then, on a small disposable image, open Salt & Pepper and record the visible size controls/output. The current source predicts integer square cells and no roundness control; a radius/roundness control already present would identify source/build disagreement. This check is not an instruction to add geometry before the design questions above are settled.


### Unresolved observations and owner decisions

**SUSPECTED, not assigned as fixes — native display/interaction and deployed-build correspondence.** The source establishes the structural defects above, but the following observations are **undetermined**: which worktree produced the app the owner currently opens; the macOS style’s precise track/key behavior; whether the owner’s specific profiled image exhibits a visible preview/export difference; and which current Voronoi settings show visible boundary artifacts. Source-only implementers should not be sent to reproduce them.

The open questions are:

1. **Which binary is authoritative?** Is the owner opening the original/build executable identified in the manifest, or the different `dist` executable? Is the uploaded dirty worktree the intended next implementation baseline? If it is not, regenerate the source citations before patching affected areas.
2. **Which exactness contract is intended?** Same decoded samples for a fixed source/dimensions/backend, or whole-file/cross-platform identity as well? Does “tiling” also require opposite image edges to repeat? Should physical grain size remain physical across resizes or remain fixed in pixels?
3. **How should shape affect tone?** For the new size/roundness/softness design, preserve geometric width or integrated coverage? Should a future halftone preserve its existing calibrated tone curve? Which stipple families are included first, given that Ink Stipple is a mask rather than a list of dots?
4. **Which colour and format policy is wanted?** Preserve existing bounded-sRGB looks, or approve a new wide-gamut look version? Preserve alpha in gray output or choose a matte? Is explicit refusal acceptable for unsupported orientation/interlace variants until a decoder extension exists?
5. **What is the actual maximum job?** A 40,000-pixel long edge with modest height, or 40,000×40,000? What RAM and scratch-disk budget should be offered? Source alone cannot settle the practical throughput target.


### Closure addendum — interactive rebuild-performance audit (19 September 2026)

Branch `claude/infallible-tu-d88670`, HEAD `b079b4b`. Status of the narrow interactive rebuild-performance question: **CLOSED**. The §1.5 finding above ("debounce is too late for construction") describes the pre-fix snapshot; what follows records the verified end state on this branch. Broader audit work (including Tasks 21 and 52) is unaffected and remains open.

- **Original root cause:** drag-driven editors rebuilt the `GrainStack` from live per-move callbacks, so one pointer gesture constructed N stacks ahead of the preview/histogram debounce.
- **Commit-only architecture now in place:** `BlendIfBar` (`valuesChanged`/`valuesCommitted`), `LevelsWidget` (`valuesChanged`/`valuesCommitted`), `CurveWidget` (`pointsChanged`/`pointsCommitted`), `NumericControl` (`valueLive`/`valueCommitted`) — `src/gui/main_window.cpp` connects only the commit side. Commits are gated to at most one per gesture, and none on no-ops, by `GestureCommit` and `NumericController::endGesture()`. Live handlers repaint the control only.
- **Rebuild-path conclusion:** all 39 `rebuildStack()` call sites classified — every one is a discrete user action (combos, toggles, colour dialogs, add/remove/reorder, preset load, Reset Base) or a committed-gesture handler. No normal continuous gesture reaches synchronous stack/model reconstruction. GUI-side `loadStackFromJson` call sites: 4 (rebuild body, preset validation, suffix rebuild, lock-bake validation).
- **Histogram performance non-issue:** `computeHistograms()` runs only on image open and RAW redevelopment (2 callers, ~500k source samples); `rebuildStack()` never touches histograms. Task 21 stage-routing correctness stays open but has no per-edit cost.
- **Tests actually run on this branch:** `cmake -S . -B build`, build of `grain_tests` + `tile_tests`, `ctest --test-dir build` — 2/2 passing. `testCommitOnlyRebuild` and `testNumericController` prove the live-vs-commit contract in-tree. (`grain_ui_tests`/`lre_ui_tests` do not exist on this branch; the §1.7 "NOT RUN" statement still describes the original 18 September snapshot, not this verification.)
- **Out of scope / follow-up:** Task 21 (preview/histogram stage routing), Task 52 (regression matrix), Voronoi caching, rendering changes. Next recommended engineering task from the backlog: Task 21, the only remaining item that touches per-edit render-path correctness.


## Closure — interactive rebuild-performance audit
**Closed:** 2026-09-19
**Verified branch:** `claude/infallible-tu-d88670`
**Verified HEAD:** `b079b4b`


### Conclusion


The interactive rebuild-performance investigation is CLOSED.


All 39 GUI-side `rebuildStack()` call sites and all four GUI-side
`loadStackFromJson()` paths were classified and traced.


No normal continuous parameter gesture reaches synchronous
`GrainStack` reconstruction.


BlendIfBar, LevelsWidget, CurveWidget and NumericControl now use
separate live and committed paths. Live interaction updates control
state only; persistent parameter mutation and stack reconstruction
occur at commit time.


`computeHistograms()` is not part of the parameter-edit path. Its
remaining source-vs-render-stage discrepancy belongs to Task 21 and
is a correctness issue, not a cause of repeated interactive rebuilds.


### Verification


- `grain_tests`: PASS
- `tile_tests`: PASS
- `ctest`: 2/2 PASS
- `grain_ui_tests`: not present on this branch
- `lre_ui_tests`: not present on this branch


No C++ changes were required during the final closure pass.


### Task-status clarification


- Task 50: objective achieved through commit-only gesture architecture;
  the originally proposed model cache was not implemented and is not
  required for this issue.
- Task 51: RAW redevelopment portion implemented; original undo
  integration remains outstanding.
- Task 21: open, independent follow-up.
- Task 52: remains final regression-matrix work.

