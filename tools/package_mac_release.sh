#!/bin/sh
# package_mac_release.sh - turn a macOS build of 8Cetra.app into the release archive.
#
# WHY THIS EXISTS. The Mac bundle used to be assembled by hand. Copying the working-tree
# library/banks/ picked up gitignored fixtures (game ROMs, PSF data, extracted set images) that live
# in a development tree, and older bundles kept a stale second copy of the whole library/ beside it.
# A release must ship only the project's committed library data, in ONE place:
#   Contents/MacOS/library/banks/     (the committed *.json catalogues)
#   Contents/MacOS/library/drivers/   (the committed notes)
#   Contents/MacOS/library/samples/   (the committed WAVs and FermataX template)
# No Contents/MacOS/banks/ copy is created. The app already searches <exe dir>/library/banks/.
#
# Usage: sh tools/package_mac_release.sh [BUILD_DIR [QT_DIR]]
#   BUILD_DIR defaults to $HOME/build-mac and must contain ui/8Cetra.app
#   QT_DIR    defaults to $HOME/Qt/6.7.3/macos
#
# The tracked working tree must be clean: library/ is extracted from `git archive HEAD`, so the
# package contains exactly what the commit records and nothing local.
set -eu

fail() { echo "package_mac_release: $*" >&2; exit 1; }

SCRIPT_DIR=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
REPO=$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)
BUILD_DIR=${1:-"$HOME/build-mac"}
QT_DIR=${2:-"$HOME/Qt/6.7.3/macos"}
APP="$BUILD_DIR/ui/8Cetra.app"
BIN="$APP/Contents/MacOS/8Cetra"
export PATH="$QT_DIR/bin:$HOME/tools/bin:$PATH"

[ -x "$BIN" ] || fail "no app executable at $BIN (build ui/8Cetra.app first)"
[ -d "$REPO/.git" ] || fail "not a git checkout at $REPO (needed to ship only committed library data)"
[ -d "$APP/Contents/MacOS" ] || fail "no bundle layout at $APP/Contents/MacOS"
command -v macdeployqt >/dev/null 2>&1 || fail "macdeployqt not found (Qt bin not on PATH)"
command -v git >/dev/null 2>&1 || fail "git not found"

if [ -n "$(git -C "$REPO" status --porcelain --untracked-files=no)" ]; then
  git -C "$REPO" status --short --untracked-files=no >&2
  fail "the tracked working tree is dirty; commit first so the package reproduces a commit"
fi

VER=$(sed -n 's/.*kString = "\([^"]*\)".*/\1/p' "$REPO/core/include/akseq/version.h" | head -n 1)
[ -n "$VER" ] || fail "could not read kString from core/include/akseq/version.h"

VERSION_LINE=$("$BIN" --version 2>&1 | head -n 1)
case "$VERSION_LINE" in
  *"$VER"*) ;;
  *) fail "the bundle reports '$VERSION_LINE' but version.h says $VER" ;;
esac
PLIST_VER=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$APP/Contents/Info.plist" 2>/dev/null || true)
[ "$PLIST_VER" = "$VER" ] || fail "Info.plist version '$PLIST_VER' does not match version.h '$VER'"
echo "bundle: $VERSION_LINE (Info.plist $PLIST_VER)"

echo "=== macdeployqt ==="
macdeployqt "$APP" -always-overwrite > "$BUILD_DIR/mac-deploy.log" 2>&1
tail -n 2 "$BUILD_DIR/mac-deploy.log" || true

# Remove every old resource copy first. Older hand packaging left both a stale library/ (whose banks/
# held uncommitted fixtures) and a separately-copied banks/ beside it. There must be exactly one:
# library/, taken from the commit.
rm -rf "$APP/Contents/MacOS/library" "$APP/Contents/MacOS/banks"
rm -rf "$APP/Contents/MacOS/locales" "$APP/Contents/MacOS/sound"
rm -f "$APP/Contents/MacOS/driver-status.md"
git -C "$REPO" archive HEAD library | tar -x -C "$APP/Contents/MacOS"
git -C "$REPO" archive HEAD locales sound | tar -x -C "$APP/Contents/MacOS"
git -C "$REPO" show HEAD:docs/driver-status.md > "$APP/Contents/MacOS/driver-status.md"

[ -f "$APP/Contents/MacOS/library/banks/ff7.instruments.json" ] || fail "library/banks/ff7.instruments.json is missing from the bundle"
[ -f "$APP/Contents/MacOS/library/samples/chipsynth_sfc_template.fermatax" ] || fail "the FermataX template is missing from the bundle library/samples/"
[ -f "$APP/Contents/MacOS/locales/en.txt" ] && [ -f "$APP/Contents/MacOS/locales/ja.txt" ] || fail "a locale catalog is missing from the bundle"
[ -f "$APP/Contents/MacOS/sound/Beat1.wav" ] || fail "the metronome sounds are missing from the bundle"
[ -e "$APP/Contents/MacOS/banks" ] && fail "a legacy Contents/MacOS/banks/ copy is present"

# The packaged library/ may contain ONLY project data. This is an allowlist, not a blocklist: ROMs,
# PSF data, N64S set images and cartridge dumps are all fixtures and must never ship.
STRAY=$(find "$APP/Contents/MacOS/library" -type f \
  ! -name '*.json' ! -name '*.md' ! -name '*.wav' ! -name '*.fermatax' -print)
if [ -n "$STRAY" ]; then
  echo "$STRAY" >&2
  fail "the bundle library/ contains non-project file type(s); refusing to package game fixtures"
fi
CATALOGS=$(find "$APP/Contents/MacOS/library/banks" -maxdepth 1 -type f -name '*.json' | wc -l | tr -d ' ')
[ "$CATALOGS" -ge 5 ] || fail "only $CATALOGS catalogue JSON file(s) in the bundle library/banks/"
echo "library: $(find "$APP/Contents/MacOS/library" -type f | wc -l | tr -d ' ') project file(s), $CATALOGS catalogue JSON; legacy banks/ copy absent"

echo "=== ui strings ==="
for LOC in en ja; do
  LOG="$BUILD_DIR/mac-ui-strings-$LOC.txt"
  if ! "$BIN" --locale "$LOC" --ui-strings > "$LOG" 2>&1; then
    cat "$LOG"
    fail "--ui-strings failed in $LOC"
  fi
  grep -q 'ui strings: .*PASS' "$LOG" || { cat "$LOG"; fail "--ui-strings did not report PASS in $LOC"; }
  echo "  $LOC: $(grep 'ui strings:' "$LOG" | tail -n 1)"
done

# With the FF7 fixture present, prove the bundle's own library/banks/*.json is what supplies the
# instrument names (the same check package_dist.ps1 runs on the Windows package).
FF7_FIXTURE="$REPO/FF7PSF/101 The Prelude.minipsf"
if [ -f "$FF7_FIXTURE" ]; then
  LOG="$BUILD_DIR/mac-instrument-list.txt"
  if ! AKSEQ_INSTRUMENT_LIST_DUMP=1 "$BIN" --exit-after 6000 "$FF7_FIXTURE" > "$LOG" 2>&1; then
    tail -n 30 "$LOG"
    fail "the instrument catalogue check did not exit 0"
  fi
  grep -q 'instrument list: 128 row' "$LOG" || { tail -n 30 "$LOG"; fail "the packaged bundle did not list the FF7 instrument bank"; }
  grep -q 'Sine Wave Mid' "$LOG" || { tail -n 30 "$LOG"; fail "the packaged bundle has no catalogue names (library/banks/ not found)"; }
  if grep -Eq '\[\s*0\]\s+000\s+Program 0' "$LOG"; then
    tail -n 30 "$LOG"
    fail "the packaged bundle has the generic 'Program 0' name; library/banks/ is not being read"
  fi
  echo "  instrument catalogue from the bundle: PASS"
else
  echo "  instrument catalogue check SKIPPED (no FF7PSF fixture at $FF7_FIXTURE)"
fi

echo "=== archive ==="
ZIP="8Cetra-$VER-macos-x86_64.zip"
cd "$BUILD_DIR"
rm -f "$ZIP" "$ZIP.sha256"
ditto -c -k --sequesterRsrc --keepParent ui/8Cetra.app "$ZIP"
shasum -a 256 "$ZIP" > "$ZIP.sha256"
ls -l "$ZIP"
cat "$ZIP.sha256"
unzip -t "$ZIP" | tail -n 1
echo "package_mac_release: OK - $BUILD_DIR/$ZIP"
