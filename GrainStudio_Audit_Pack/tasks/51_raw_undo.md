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

## Completion note (19 September 2026 — branch `claude/infallible-tu-d88670`, HEAD `b079b4b`)

**Status: PARTIAL — do not call the whole task complete.**

**Divergence from prescription, recorded honestly:** no undo-stack integration was added (no undo stack exists on this branch). Commit `b079b4b` ("Redevelop RAW in place instead of reopening the file") resolves the destructive half of the defect: `redevelopRaw` re-decodes the same document in place, applies the new option only for the decode, restores previous options on failure, and refreshes only pixel-dependent state (render lock, histograms, preview) while layer stack, edit state, file association and view are untouched.

**Source invariant now established:** the redevelop path never runs the new-document reset and never touches `layers_`, `baseJson_`, `rebuildStack`, `loadStackFromJson`, or `stackJson` (asserted in-tree by `testRawRedevelop` source assertions).

**Checks performed:** `ctest --test-dir build` — `grain_tests` (incl. `testRawRedevelop`: same-document identity, failure atomicity, snapshot consistency under concurrent readers) and `tile_tests` — all passing. Worktree clean; no C++ changes during final verification.

**Blocked/deferred:** undoable RAW options remain open as future work alongside the broader audit; Task 52 regression matrix still open.
