#!/usr/bin/env python3
"""Source-only Grain Studio audit checks.

This script intentionally uses only the Python standard library.  It reads
checked-in text and JSON; it never builds, imports project binaries, or starts
an application.  --check exits non-zero when a required file, source contract,
or JSON fixture is missing/malformed.
"""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import sys


REQUIRED = (
    "CMakeLists.txt",
    "src/core/pipeline.cpp",
    "src/core/render_plan.cpp",
    "src/core/raster_store.cpp",
    "src/core/source_document.cpp",
    "src/core/preset_validation.cpp",
    "src/gui/main_window.cpp",
    "tests/grain_tests.cpp",
    "tests/grain_ui_tests.cpp",
    "docs/audit/verification.md",
    "docs/audit/regression_matrix.md",
)

CONTRACTS = {
    "render plan execution": (
        "src/core/pipeline.cpp",
        ("executeRenderPlan(", "renderSnapshotRegion("),
    ),
    "bounded scratch store": (
        "src/core/raster_store.cpp",
        ("RasterStore::", "readRect("),
    ),
    "immutable source snapshot": (
        "src/core/source_document.cpp",
        ("decodeSourceImage(", "openSnapshotReader("),
    ),
    "canonical preset validation": (
        "src/core/preset_validation.cpp",
        ("canonicalizePreset(",),
    ),
    "exact seed editor": (
        "src/gui/main_window.cpp",
        ("seedEditRow(",),
    ),
    "commit-only controls": (
        "src/gui/main_window.cpp",
        ("valueCommitted", "valuesCommitted"),
    ),
    "core audit assertions": (
        "tests/grain_tests.cpp",
        ("testTask21ExactSnapshotRegion", "testDocumentSnapshot"),
    ),
    "offscreen UI assertions": (
        "tests/grain_ui_tests.cpp",
        ("undo", "redo"),
    ),
}


def checked_files(repo: Path) -> list[Path]:
    # Keep the digest independent of the audit ledger that records it.  The
    # ledger files are required above, but including verification.md here
    # would make the recorded digest self-referential and unstable.
    roots = [repo / "src", repo / "tests", repo / "presets"]
    files = [repo / "CMakeLists.txt"]
    for root in roots:
        if not root.exists():
            continue
        files.extend(
            p
            for p in root.rglob("*")
            if p.is_file() and p.suffix.lower() in {".cpp", ".h", ".json", ".md", ".txt"}
        )
    return sorted(set(files))


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repo", default=".")
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    repo = Path(args.repo).resolve()
    errors: list[str] = []

    for rel in REQUIRED:
        path = repo / rel
        if not path.is_file():
            errors.append(f"missing required file: {rel}")

    for name, (rel, needles) in CONTRACTS.items():
        path = repo / rel
        if not path.is_file():
            continue
        text = path.read_text(encoding="utf-8")
        missing = [needle for needle in needles if needle not in text]
        if missing:
            errors.append(f"{name}: {rel} lacks {', '.join(missing)}")

    json_count = 0
    for path in sorted((repo / "presets").rglob("*.json")):
        json_count += 1
        try:
            json.loads(path.read_text(encoding="utf-8"))
        except (OSError, UnicodeError, json.JSONDecodeError) as exc:
            errors.append(f"malformed JSON: {path.relative_to(repo)}: {exc}")

    digest = hashlib.sha256()
    files = checked_files(repo)
    for path in files:
        rel = path.relative_to(repo).as_posix().encode("utf-8")
        digest.update(len(rel).to_bytes(4, "big"))
        digest.update(rel)
        digest.update(path.read_bytes())

    print(f"repository: {repo}")
    print(f"source/text files hashed: {len(files)}")
    print(f"preset JSON fixtures parsed: {json_count}")
    print(f"source digest: {digest.hexdigest()}")
    if errors:
        for error in errors:
            print(f"ERROR: {error}", file=sys.stderr)
        return 1
    print("static source checks: OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
