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


## Task execution index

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


### Status addendum — interactive rebuild-performance audit CLOSED (19 September 2026)

The §1.5 claim "debounce is too late for construction" and the §1.7 "NOT RUN" statement describe the 18 September snapshot. On branch `claude/infallible-tu-d88670` (HEAD `b079b4b`): commit-only rebuild is in place (live signals repaint only; `main_window.cpp` connects solely to commit signals, gated to one commit per gesture), all 39 `rebuildStack()` sites are discrete-or-committed, histograms run only on image open / RAW redevelop, and `ctest` passes 2/2 (`grain_tests`, `tile_tests`). Full record: closure addendum in `GrainStudio_Audit.md` and completion notes on pack Tasks 50/51. Tasks 21, 52 and the broader audit remain open.

