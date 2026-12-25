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
# The repository units update from (main/Kconfig.projbuild CGDN1_UPDATE_REPO's default)
REPO="${CGDN1_REPO:-$(sed -n '/config CGDN1_UPDATE_REPO/,/default/s/.*default "\(.*\)"/\1/p' "$ROOT/firmware/main/Kconfig.projbuild")}"
[ -n "$REPO" ] || { echo "repository not found in Kconfig.projbuild"; exit 1; }
if [ "${DRY_RUN:-0}" != 1 ] && gh release view "$TAG" -R "$REPO" >/dev/null 2>&1; then
  echo "release $TAG exists already: bump PROJECT_VER"; exit 1
fi

RELEASE=1 "$ROOT/tools/dev.sh" fw
BIN="$CACHE/cgdn1-release.bin"
OTA="$CACHE/cgdn1-release.ota.bin"
SDK="$CACHE/fw-release-build/sdkconfig"

# Never publish a simulator build.
grep -q '^# CONFIG_CGDN1_BT_PVHCI is not set' "$SDK" || { echo "PVHCI is on: not a release build"; exit 1; }
grep -q '^CONFIG_CGDN1_WIFI_SSID=""' "$SDK" || { echo "development Wi-Fi is built in: not a release build"; exit 1; }
# ESP32 image (magic 0xE9) whose app descriptor (offset 32) names project cgdn1, version $VER
python3 - "$BIN" "$VER" <<'PY' || exit 1
import struct, sys
d = open(sys.argv[1], "rb").read(32 + 256)
magic, = struct.unpack_from("<I", d, 32)
ver = d[48:80].split(b"\0")[0].decode()
proj = d[80:112].split(b"\0")[0].decode()
ok = d[0] == 0xE9 and magic == 0xABCD5432 and proj == "cgdn1" and ver == sys.argv[2]
print(f"image: project {proj}, version {ver}" + ("" if ok else "  <- not the expected release image"))
sys.exit(0 if ok else 1)
PY

OUT="$CACHE/release/$TAG"
rm -rf "$OUT" && mkdir -p "$OUT"
cp "$BIN" "$OUT/cgdn1-$VER.bin"
cp "$OTA" "$OUT/cgdn1-$VER.ota.bin"
# The same image gzipped: units since 0.3.1 download this one (about a third smaller)
# and unpack it while writing the slot; older ones take the plain .bin.
gzip -9nc "$BIN" > "$OUT/cgdn1-$VER.bin.gz"
(cd "$OUT" && sha256sum cgdn1-*.bin cgdn1-*.bin.gz > SHA256SUMS)
cat "$OUT/SHA256SUMS"
ls -l "$OUT"

if [ "${DRY_RUN:-0}" = 1 ]; then
  echo "dry run: not published ($OUT)"; exit 0
fi
gh release create "$TAG" -R "$REPO" --target main --title "$VER" --notes-file "$NOTES" \
  "$OUT/cgdn1-$VER.bin" "$OUT/cgdn1-$VER.bin.gz" "$OUT/cgdn1-$VER.ota.bin" "$OUT/SHA256SUMS"
echo "published $TAG"
