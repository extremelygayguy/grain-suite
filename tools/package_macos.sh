#!/usr/bin/env bash
# Build self-contained Grain Studio and Laser Raster Engine apps that run on
# a Mac without Homebrew.
#
#   tools/package_macos.sh          # build, test, bundle, sign, zip
#   tools/package_macos.sh --skip-tests
#
# Output: pkg/GrainStudio-and-LRE-macos.zip, containing both apps side by
# side. Grain Studio launches LRE as a sibling bundle, so they ship together.
#
# The build tree links Homebrew Qt and image libraries out of
# /opt/homebrew, so build/*.app only run on a machine with the same
# `brew install`. This script bundles those libraries into each app,
# strips the leftovers macdeployqt cannot resolve, signs them, and fails if
# any bundled binary still points at Homebrew — a bundle that leaks does
# run locally and fails on every other Mac, which is exactly the kind of
# breakage CI and the recipient, not the author, tend to discover.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PKG="$ROOT/pkg"
ZIP="$PKG/GrainStudio-and-LRE-macos.zip"
APPS=(GrainStudio LaserRasterEngine)
SKIP_TESTS=0
[[ "${1:-}" == "--skip-tests" ]] && SKIP_TESTS=1

die() { printf '\033[31merror:\033[0m %s\n' "$*" >&2; exit 1; }
step() { printf '\033[36m==>\033[0m %s\n' "$*"; }

command -v brew >/dev/null || die "Homebrew not found; see README 'Building (macOS)'."
QT_PREFIX="$(brew --prefix qt)"
[[ -x "$QT_PREFIX/bin/macdeployqt" ]] || die "macdeployqt not found under $QT_PREFIX"

step "Building"
cmake --build "$ROOT/build" --target GrainStudio LaserRasterEngine \
    grain_tests grain_ui_tests

if [[ $SKIP_TESTS -eq 0 ]]; then
    # Run sequentially: the suites share the system temp directory, so
    # running them in parallel races over each other's fixture files.
    step "Testing"
    "$ROOT/build/grain_tests" | tail -1
    QT_QPA_PLATFORM=offscreen "$ROOT/build/grain_ui_tests" | tail -1
    "$ROOT/build/tile_tests" | tail -1
fi

rm -rf "$PKG"
mkdir -p "$PKG"

for app in "${APPS[@]}"; do
    step "Bundling $app"
    cp -R "$ROOT/build/$app.app" "$PKG/$app.app"

    # macdeployqt exits 0 while failing to resolve some frameworks, so its
    # status is not a gate; the leak check below is.
    "$QT_PREFIX/bin/macdeployqt" "$PKG/$app.app" >/dev/null 2>&1 || true

    # Leftovers macdeployqt leaves behind:
    #  - QML/virtual-keyboard plugins reference frameworks it never copies;
    #  - the libwebp chain resolves libsharpyuv through an @rpath that falls
    #    back to the host's Homebrew install;
    #  - libbrotlicommon keeps an absolute /opt/homebrew install name.
    step "Removing Homebrew edges from $app"
    C="$PKG/$app.app/Contents"
    rm -rf "$C/PlugIns/iconengines" \
           "$C/PlugIns/platforminputcontexts" \
           "$C/Frameworks/QtQml.framework" \
           "$C/Frameworks/QtQmlMeta.framework" \
           "$C/Frameworks/QtQmlModels.framework" \
           "$C/Frameworks/QtQmlWorkerScript.framework" \
           "$C/Frameworks/QtQuick.framework"
    rm -f  "$C/PlugIns/imageformats/libqsvg.dylib" \
           "$C/PlugIns/imageformats/libqpdf.dylib"

    for f in "$C"/Frameworks/libwebp{,demux,mux}*.dylib; do
        [[ -f "$f" ]] || continue
        install_name_tool -change @rpath/libsharpyuv.0.dylib \
            @executable_path/../Frameworks/libsharpyuv.0.dylib "$f" 2>/dev/null
    done
    if [[ -f "$C/Frameworks/libbrotlicommon.1.dylib" ]]; then
        install_name_tool -id @executable_path/../Frameworks/libbrotlicommon.1.dylib \
            "$C/Frameworks/libbrotlicommon.1.dylib" 2>/dev/null
    fi

    step "Signing $app"
    codesign --force --deep --sign - "$PKG/$app.app"
    codesign --verify --deep --strict "$PKG/$app.app"

    step "Checking $app is self-contained"
    leaked="$(for f in "$C"/MacOS/* "$C"/Frameworks/*; do
                  [[ -f "$f" ]] && otool -L "$f" 2>/dev/null
              done | awk '$1 ~ /^\/opt\/homebrew/ { print $1 }' | sort -u)"
    [[ -z "$leaked" ]] || die "$app still links Homebrew libraries:
$leaked"
done

step "Zipping"
# Archive the two bundles at the root of the zip, not the pkg/ folder that
# also holds this zip — otherwise unpacking nests a copy of the archive.
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
stage="$work/GrainStudio-and-LRE"
mkdir -p "$stage"
for app in "${APPS[@]}"; do
    ditto "$PKG/$app.app" "$stage/$app.app"
done
ditto -c -k --keepParent "$stage" "$ZIP"

# Grain Studio finds LRE by looking for a sibling "LaserRasterEngine.app",
# so the two must unpack together. A signature can also survive otool checks
# and still break in the zip round trip, so verify the extracted artifact
# rather than the directory it came from.
for app in "${APPS[@]}"; do
    [[ -d "$stage/$app.app" ]] || die "$app.app missing from the package"
done
ditto -x -k "$ZIP" "$stage/unpacked"
extracted="$stage/unpacked/GrainStudio-and-LRE"  # the --keepParent folder
for app in "${APPS[@]}"; do
    codesign --verify --deep --strict "$extracted/$app.app" \
        || die "extracted $app fails signature verification"
done
[[ -d "$extracted/LaserRasterEngine.app" && -d "$extracted/GrainStudio.app" ]] \
    || die "the two apps did not stay together in the archive"

printf '\n\033[32m%s\033[0m\n' "$ZIP"
printf '  %s\n  shasum: %s\n' \
    "$(du -h "$ZIP" | cut -f1)" "$(shasum -a 256 "$ZIP" | cut -d' ' -f1)"
printf '  ad-hoc signed: first launch on another Mac needs right-click -> Open\n'
printf '  keep both apps in the same folder; Grain Studio launches LRE from there\n'
