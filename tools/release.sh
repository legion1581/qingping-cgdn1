#!/usr/bin/env bash
# Build the release firmware and publish it as a GitHub release, which units then offer under
# Status -> Software Update (components/update reads the latest release of
# CONFIG_CGDN1_UPDATE_REPO).
#
#   tools/release.sh NOTES.md            build, check, then `gh release create v<version>`
#   DRY_RUN=1 tools/release.sh NOTES.md  build and check only
#
# Assets: cgdn1-<version>.bin (what units download; also for the web page's file upload) and
# cgdn1-<version>.ota.bin (with stock's CRC-32 trailer, for the first install from stock).
# The version is firmware/CMakeLists.txt's PROJECT_VER; the tag must not exist yet.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CACHE="${CGDN1_CACHE:-$HOME/.cache/qingping_cgdn1}"
NOTES="${1:?usage: tools/release.sh NOTES.md}"
[ -f "$NOTES" ] || { echo "no notes file $NOTES"; exit 1; }

VER=$(sed -n 's/^set(PROJECT_VER "\(.*\)")/\1/p' "$ROOT/firmware/CMakeLists.txt")
[ -n "$VER" ] || { echo "PROJECT_VER not found"; exit 1; }
TAG="v$VER"
if [ "${DRY_RUN:-0}" != 1 ] && gh release view "$TAG" >/dev/null 2>&1; then
  echo "release $TAG exists already: bump PROJECT_VER"; exit 1
fi

RELEASE=1 "$ROOT/tools/dev.sh" fw
BIN="$CACHE/cgdn1-release.bin"
OTA="$CACHE/cgdn1-release.ota.bin"
SDK="$CACHE/fw-release-build/sdkconfig"

# Never publish a simulator build.
grep -q '^# CONFIG_CGDN1_BT_PVHCI is not set' "$SDK" || { echo "PVHCI is on: not a release build"; exit 1; }
grep -q '^CONFIG_CGDN1_WIFI_SSID=""' "$SDK" || { echo "development Wi-Fi is built in: not a release build"; exit 1; }
strings "$BIN" | grep -qx "$VER" || { echo "$BIN does not carry version $VER"; exit 1; }
[ "$(head -c1 "$BIN" | od -An -tx1 | tr -d ' ')" = e9 ] || { echo "$BIN is not an ESP32 image"; exit 1; }

OUT="$CACHE/release/$TAG"
rm -rf "$OUT" && mkdir -p "$OUT"
cp "$BIN" "$OUT/cgdn1-$VER.bin"
cp "$OTA" "$OUT/cgdn1-$VER.ota.bin"
(cd "$OUT" && sha256sum cgdn1-*.bin > SHA256SUMS)
cat "$OUT/SHA256SUMS"
ls -l "$OUT"

if [ "${DRY_RUN:-0}" = 1 ]; then
  echo "dry run: not published ($OUT)"; exit 0
fi
gh release create "$TAG" --title "$VER" --notes-file "$NOTES" \
  "$OUT/cgdn1-$VER.bin" "$OUT/cgdn1-$VER.ota.bin" "$OUT/SHA256SUMS"
echo "published $TAG"
