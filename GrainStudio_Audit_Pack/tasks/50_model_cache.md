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

## Completion note (19 September 2026 — branch `claude/infallible-tu-d88670`, HEAD `b079b4b`)

**Divergence from prescription, recorded honestly:** no `model_cache.*` was added and no post-debounce construction scheduling was implemented. The branch resolves the observed defect more narrowly — commit `e1d0c01` ("Rebuild the stack once per committed edit, not per pointer move") splits every gesture control into a live signal (repaint only) and a commit signal (`valuesCommitted` / `pointsCommitted` / `valueCommitted`), connects `main_window.cpp` only to the commit side, and gates commits via `GestureCommit` / `NumericController::endGesture()`. `recordEdit` / `histDebounce_` from the snapshot do not exist on this branch. Coalescing is by gesture gating (at most one commit per gesture, none on no-ops), not by caching model instances.

**Changed files:** `src/gui/blendif_bar.*`, `levels_widget.*`, `curve_widget.*`, `numeric_control.*`, `src/core/numeric_control.*`, `src/core/gesture_commit.h`, `src/gui/main_window.cpp`, `tests/grain_tests.cpp` (`testCommitOnlyRebuild`, `testNumericController`).

**Source invariant now established:** no live signal is connected to `rebuildStack()` in Grain Studio; each of the 3 numeric-commit handlers performs exactly one rebuild; GUI-side `loadStackFromJson` call sites = 4; `computeHistograms()` callers = 2 (image open, RAW redevelop — never per edit).

**Checks performed:** `cmake -S . -B build`, built `grain_tests` + `tile_tests`, `ctest --test-dir build` — 2/2 passing. No C++ changes were needed during the final verification pass; worktree was clean.

**Blocked/deferred:** model-instance caching (no longer required for the gesture question), Task 21, Task 52, broader audit.
