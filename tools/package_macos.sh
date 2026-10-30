#!/usr/bin/env bash
# Build a self-contained GrainStudio.app that runs on a Mac without Homebrew.
#
#   tools/package_macos.sh          # build, test, bundle, sign, zip
#   tools/package_macos.sh --skip-tests
#
# Output: pkg/GrainStudio-macos.zip and pkg/GrainStudio.app
#
# The build tree links Homebrew Qt and image libraries out of
# /opt/homebrew, so build/GrainStudio.app only runs on a machine with the
# same `brew install`. This script bundles those libraries into the app,
# strips the leftovers macdeployqt cannot resolve, signs it, and fails if
# any bundled binary still points at Homebrew — a bundle that leaks does
# run locally and fails on every other Mac, which is exactly the kind of
# breakage CI and the recipient, not the author, tend to discover.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
APP="$ROOT/pkg/GrainStudio.app"
ZIP="$ROOT/pkg/GrainStudio-macos.zip"
SKIP_TESTS=0
[[ "${1:-}" == "--skip-tests" ]] && SKIP_TESTS=1

die() { printf '\033[31merror:\033[0m %s\n' "$*" >&2; exit 1; }
step() { printf '\033[36m==>\033[0m %s\n' "$*"; }

command -v brew >/dev/null || die "Homebrew not found; see README 'Building (macOS)'."
QT_PREFIX="$(brew --prefix qt)"
[[ -x "$QT_PREFIX/bin/macdeployqt" ]] || die "macdeployqt not found under $QT_PREFIX"

step "Building"
cmake --build "$ROOT/build" --target GrainStudio grain_tests grain_ui_tests

if [[ $SKIP_TESTS -eq 0 ]]; then
    # Run sequentially: the suites share the system temp directory, so
    # running them in parallel races over each other's fixture files.
    step "Testing"
    "$ROOT/build/grain_tests" | tail -1
    QT_QPA_PLATFORM=offscreen "$ROOT/build/grain_ui_tests" | tail -1
    "$ROOT/build/tile_tests" | tail -1
fi

step "Bundling"
rm -rf "$ROOT/pkg"
mkdir -p "$ROOT/pkg"
cp -R "$ROOT/build/GrainStudio.app" "$APP"

# macdeployqt exits 0 while failing to resolve some frameworks, so its status
# is not a gate; the leak check below is.
"$QT_PREFIX/bin/macdeployqt" "$APP" >/dev/null 2>&1 || true

# Leftovers macdeployqt leaves behind:
#  - QML/virtual-keyboard plugins reference frameworks it never copies;
#  - the libwebp chain resolves libsharpyuv through an @rpath that falls back
#    to the host's Homebrew install;
#  - libbrotlicommon keeps an absolute /opt/homebrew install name.
step "Removing Homebrew edges"
CONTENTS="$APP/Contents"
rm -rf "$CONTENTS/PlugIns/iconengines" \
       "$CONTENTS/PlugIns/platforminputcontexts" \
       "$CONTENTS/Frameworks/QtQml.framework" \
       "$CONTENTS/Frameworks/QtQmlMeta.framework" \
       "$CONTENTS/Frameworks/QtQmlModels.framework" \
       "$CONTENTS/Frameworks/QtQmlWorkerScript.framework" \
       "$CONTENTS/Frameworks/QtQuick.framework"
rm -f  "$CONTENTS/PlugIns/imageformats/libqsvg.dylib" \
       "$CONTENTS/PlugIns/imageformats/libqpdf.dylib"

for f in "$CONTENTS"/Frameworks/libwebp{,demux,mux}*.dylib; do
    [[ -f "$f" ]] || continue
    install_name_tool -change @rpath/libsharpyuv.0.dylib \
        @executable_path/../Frameworks/libsharpyuv.0.dylib "$f" 2>/dev/null
done
install_name_tool -id @executable_path/../Frameworks/libbrotlicommon.1.dylib \
    "$CONTENTS/Frameworks/libbrotlicommon.1.dylib" 2>/dev/null

step "Signing"
codesign --force --deep --sign - "$APP"
codesign --verify --deep --strict "$APP"

step "Checking the bundle is self-contained"
leaked="$(for f in "$CONTENTS"/MacOS/* "$CONTENTS"/Frameworks/*; do
              [[ -f "$f" ]] && otool -L "$f" 2>/dev/null
          done | awk '$1 ~ /^\/opt\/homebrew/ { print $1 }' | sort -u)"
[[ -z "$leaked" ]] || die "bundle still links Homebrew libraries:
$leaked"

step "Zipping"
ditto -c -k --keepParent "$APP" "$ZIP"
printf '\n\033[32m%s\033[0m\n' "$ZIP"

# A signature can survive otool checks and still be broken by the zip round
# trip, so prove the artifact rather than the directory it came from.
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
ditto -x -k "$ZIP" "$tmp"
codesign --verify --deep --strict "$tmp/GrainStudio.app" \
    || die "extracted bundle fails signature verification"

printf '  %s\n  shasum: %s\n' \
    "$(du -h "$ZIP" | cut -f1)" "$(shasum -a 256 "$ZIP" | cut -d' ' -f1)"
printf '  ad-hoc signed: first launch on another Mac needs right-click -> Open\n'
