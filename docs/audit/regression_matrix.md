# Grain Studio source and regression matrix

Status vocabulary follows Task 52. `SOURCE CHECKED` means the named structure
was inspected; it does not imply execution. Actual local execution is recorded
separately in [verification.md](verification.md). `BLOCKED` identifies a
contract whose implementation or focused assertion is still absent.

| Task | Status | Concrete coverage or blocker |
|---:|---|---|
| 1 | SOURCE CHECKED | Existing CMake test targets retained; `tools/audit_static.py` and this ledger added. |
| 2 | SOURCE CHECKED | `testResourceLimits`: invalid tile/thread values and checked allocation arithmetic before output creation. |
| 3 | SOURCE CHECKED | `testRunWorkersExceptionSafety`, `testParallelForCoverageAndErrors`: worker throw/join and partial-launch behavior. |
| 4 | SOURCE CHECKED | `testCanonicalPresetValidation`: canonical validation without render-model construction. |
| 5 | SOURCE CHECKED | `testTask5PairedBoundsAndDomains`: paired ranges and active-mode domains. |
| 6 | SOURCE CHECKED | `testTask6InkStippleNoiseAmount`: values around 1.0 and documented 0..2 domain. |
| 7 | SOURCE CHECKED | `testTask7ExplicitIccInterpretation`: RGB/gray, malformed and mismatched ICC profiles. |
| 8 | SOURCE CHECKED | `testTask8IdentityBypass`: exact no-op samples for gray/RGB/RGBA and tagged/untagged sources. |
| 9 | SOURCE CHECKED | `testTask9WorkingCheckpoint`: UNORM16 boundary and half-step cases. |
| 10 | SOURCE CHECKED | `testTask10RenderPlan`: explicit original/composite IDs and checkpoint flags. |
| 11 | SOURCE CHECKED | `testRasterStore`, `testRasterStoreSampleSizes`: bounded pages, sparse 40k geometry, reads and failures. |
| 12 | SOURCE CHECKED | `testTask12PlanExecutor`: stage routing, tile sizes and bounded fake scratch stores. |
| 13 | SOURCE CHECKED | `testTask13HaloBudget`: declared support, refusal, and no silent context clipping. |
| 14 | SOURCE CHECKED | `testTask14KernelSupport`: each convolution consumes its own declared support. |
| 15 | SOURCE CHECKED | `testTask15PhysicalGrainSupportAndRounding` covers the finite six-sigma support bound, wide-image arithmetic, render-scale conversion, and global half-coordinate rounding; varying-luma tile invariance remains covered by `testPhysicalGrain`. |
| 16 | SOURCE CHECKED | `testTask16VoronoiSolver`: extracted arithmetic and deterministic solver behavior. |
| 17 | SOURCE CHECKED | `testVoronoiStateStore` and padding/budget fixtures: bounded paged generations. |
| 18 | SOURCE CHECKED | Global Voronoi requested-iteration, tile-invariance, legacy-match, negative-control, refusal and key-mismatch fixtures. |
| 19 | SOURCE CHECKED | `testDocumentSnapshot`: immutable snapshot identity, bounded store, mutation isolation and injected failures. |
| 20 | SOURCE CHECKED | `ReaderOptions` is captured per open, passed into `RawReader`, and stored in each immutable source snapshot; `testRawRedevelop` verifies independent modes and failed-publication rollback. |
| 21 | SOURCE CHECKED | `testTask21ExactSnapshotRegion`: 8/16-bit gray/RGB/RGBA, ICC boundary counts and checkpoint parity. |
| 22 | SOURCE CHECKED | `RenderJobKey` binds document, edit revision, view, quality, decoder revision, and request epoch; every render callback passes the same freshness predicate before cache or viewport publication. |
| 23 | SOURCE CHECKED | `launchOwnedJob` plus `runGuardedGuiJob` owns and joins every GUI worker, catches the outer thread boundary, and releases `ScopedJobToken` independently of queued UI completion. |
| 24 | SOURCE CHECKED | `LockedBakeKey` binds document, decoder revision/options, snapshot, canonical prefix, colour policy, and look version; unique RAII artifacts cannot alias, and the compatibility checkpoint is used only for profile-free composite-only suffix plans whose first stage requires that exact checkpoint. |
| 25 | SOURCE CHECKED | `testTask25DecimatedGeometry` covers checked ceiling division, 101×99/step 4 and 40000/step 3, invalid steps, retained source dimensions, and nonempty clipped final cells; viewport and renderer share `DecimatedGeometry`. |
| 26 | SOURCE CHECKED | `testTask26GrainPlateUsesRenderPlan` compares the procedural mid-gray plate adapter with normal plan execution, checks A(original)/B(composite)/C(original) contexts, proves BasePointOps omission, and verifies tile sizes 64/127. |
| 27 | SOURCE CHECKED | `testTask27MonochromeInvert` covers scalar values and amounts, layer opacity, safe mono dispatch, and explicit rejection by colour-only adjustments. |
| 28 | SOURCE CHECKED | `testTask28PngTransformContract` covers 8/16-bit gray-alpha, gray+tRNS alpha, one update-info call, Adam7 rejection, Gray-ICC refusal on promoted RGBA, and constructor-failure cleanup. |
| 29 | SOURCE CHECKED | `testTask29TiffAlphaAssociation` covers associated/unassociated RGBA at 8/16-bit, alpha-zero normalization, invalid channel metadata, and straight-alpha writer tagging. |
| 30 | SOURCE CHECKED | `testTask30RejectUnhandledOrientation` covers TIFF and little/big-endian JPEG EXIF orientations 1–8, missing EXIF, malformed bounds, and top-left output metadata. |
| 31 | SOURCE CHECKED | `testTask31WriterFinalization` plus GUI staged-export fixtures inject TIFF flush and PNG flush/close failures, prove errors propagate, preserve prior destinations, and verify idempotent cleanup. |
| 32 | SOURCE CHECKED, EXECUTED | `testGrayscaleExport`, `testGrayAndAlphaChannels` cover the underlying GrayConverter; `testTask32GrayscaleMonoAndAlphaPolicy` covers the actual defect (openWriter's grayscale wrap previously skipped channels==1): mono export now runs the requested-gamma conversion and embeds the matching profile for grayGamma 1.0/1.8/2.2, tagged and untagged sources, and RGBA+grayscale now refuses before any destination file is created. |
| 33 | BLOCKED | No focused CLI alias matrix covers source/output and companion-output collisions transactionally. |
| 34 | BLOCKED | No concurrent LRE handoff fixture proves each request owns a distinct completed immutable artifact. |
| 35 | BLOCKED | No focused spectral plan/scratch allocation fault-injection assertion. |
| 36 | SOURCE CHECKED | Canonical preset validation and GUI transaction paths are present; native dialog behavior remains owner check 3. |
| 37 | SOURCE CHECKED | `testParameterSpecTable`: typed descriptors for migrated numeric fields. |
| 38 | SOURCE CHECKED | `testNumericEdit`: decimal ticks, parsing, modifiers and drift-free snapping. |
| 39 | SOURCE CHECKED | `testNumericController` plus offscreen widget coverage for the shared control contract. |
| 40 | SOURCE CHECKED | `testCommitOnlyRebuild` and UI undo gesture assertion cover committed edit coalescing. |
| 41 | SOURCE CHECKED | `testNumericControlMigration`: field-noise and crystal descriptor call sites. |
| 42 | SOURCE CHECKED | `testNumericControlMigration`: mark/stipple discrete domains and migrated controls. |
| 43 | SOURCE CHECKED | `testBlurPrecision`: fractional motion radius and effective window bounds. |
| 44 | SOURCE CHECKED | `testNumericControlMigration`: effect/base/common call-site checklist. |
| 45 | SOURCE CHECKED | `testSeedExact`: 0, 1, 2^53+1 and UINT64_MAX decimal round trips. |
| 46 | SOURCE CHECKED | `testLevelsEdit`: keyed preservation and endpoint ordering. |
| 47 | SOURCE CHECKED | Curve fixtures cover duplicate knots and valid drag intervals. |
| 48 | SOURCE CHECKED | `testBlendIfOrdering`: both drag directions and ordered split handles. |
| 49 | BLOCKED | No focused colour-text assertion proves invalid text rejection while preserving untouched RGB components. |
| 50 | SOURCE CHECKED | User-directed follow-up replaces the commit-only display behavior: continuous editors feed one 33 ms live-preview queue while release still records one committed undo edit. |
| 51 | BLOCKED | RAW redevelopment is snapshot-safe, but the RAW option is not yet an undoable document edit. |
| 52 | SOURCE CHECKED | This matrix names every task, exact helper/path, execution boundary and unresolved deviation. |

## Required cross-cutting combinations

| Dimension | Coverage |
|---|---|
| All 19 layer types | Construction/render smoke coverage exists across core model tests; a single enumerated 19-type order matrix remains BLOCKED with Tasks 25–35. |
| Original vs composite | `testTask10RenderPlan`, `testTask12PlanExecutor`, `testChainedRouting`. |
| Disabled and opacity 0 | `testTask8IdentityBypass`, render-plan omission assertions. |
| Seeds | `testSeedExact`: 0, 1, 2^53+1, UINT64_MAX. |
| Tile sizes | Core invariance covers 64/128/512; exact required 127 and 1024 matrix remains BLOCKED. |
| Crop origins/order | Several region fixtures exist; tile-edge, half-coordinate and reversed-evaluation matrix remains BLOCKED. |
| Channels/depth/profile | Task 7, 8 and 21 fixtures cover gray/RGB/RGBA, 8/16 and valid/invalid ICC cases. |
| Exact vs draft | `testVoronoiGpuDraft` records tolerance-based approximate behavior; native display transition remains owner checks 1–2. |
| 40k scale | Sparse checked-arithmetic/store fixtures avoid a 40k-square allocation. |
| Fault injection | Reader, worker, store and decode failures covered; writer-finalization and several GUI job-owner cases remain BLOCKED. |

No row claims cross-platform bit identity.
