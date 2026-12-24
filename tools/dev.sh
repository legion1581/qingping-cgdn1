#!/usr/bin/env bash
# Developer entry point. The project lives on the SFTP share; Docker cannot bind-mount
# that (GVFS/FUSE), so every build first mirrors the sources to a local cache.
#
#   tools/dev.sh qemu      build (or incrementally rebuild) QEMU with the CGDN1 board models
#   tools/dev.sh fw        build the firmware (ESP-IDF in Docker); RELEASE=1 for a real unit
#   tools/dev.sh reader    build the flash-reader app + reader.ota.bin (for a no-open backup)
#   tools/dev.sh image     assemble the 4 MB flash image the simulator boots
#   tools/dev.sh sim       start the bridge + QEMU, open http://localhost:8080
#   tools/dev.sh dumptest [BASE]  rehearse the backup: boot the reader from a stock image's
#                          inactive slot and check its flash dump byte-for-byte
#   tools/dev.sh stock DUMP  run a 4 MB stock flash dump in the simulator instead (a copy;
#                          a factory record is added only where the dump has none;
#                          STOCK_PATCH=0 skips tools/stock_sim_patch.py, see there)
#   tools/dev.sh all       qemu + fw + image
#
# Environment: CGDN1_CACHE (default ~/.cache/qingping_cgdn1), IDF_IMAGE, LCD_ID (1 = 4-bit
# grey panel, the one seen on hardware so far; 0 = the 1-bit panel variant).
# EFUSE (cgdn1 = a real unit's eFuse, package ID 3, the default; generic = idf.py qemu's).
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
CACHE="${CGDN1_CACHE:-$HOME/.cache/qingping_cgdn1}"
SRC="$CACHE/src"
IDF_IMAGE="${IDF_IMAGE:-espressif/idf:v5.5.7}"
QEMU_TAG="esp-develop-9.2.2-20261109"
HOMEKIT_SDK_COMMIT="3b1229f"   # github.com/espressif/esp-homekit-sdk master, 2026-11-20
QEMU_BUILDER="cgdn1-qemu-builder"
LCD_ID="${LCD_ID:-1}"

mkdir -p "$CACHE"

sync_src() {
  mkdir -p "$SRC"
  rsync -a --delete --exclude .git --exclude 'build/' --exclude node_modules \
    --exclude managed_components --exclude dependencies.lock "$ROOT/" "$SRC/"
}

docker_run() {  # docker run as the calling user, cache mounted at /cache
  docker run --rm -u "$(id -u):$(id -g)" -e HOME=/tmp -v "$CACHE:/cache" "$@"
}

cmd_qemu() {
  sync_src
  docker build -q -t "$QEMU_BUILDER" "$SRC/sim/qemu" >/dev/null
  if [ ! -d "$CACHE/qemu-src/.git" ]; then
    git clone -q --depth 1 --branch "$QEMU_TAG" https://github.com/espressif/qemu.git "$CACHE/qemu-src"
  fi
  # Overlay: our board models and the modified upstream files, copied over the pinned tree.
  rsync -a "$SRC/sim/qemu/overlay/" "$CACHE/qemu-src/"
  if [ ! -f "$CACHE/qemu-build/build.ninja" ]; then
    mkdir -p "$CACHE/qemu-build"
    docker_run -w /cache/qemu-build "$QEMU_BUILDER" /cache/qemu-src/configure \
      --prefix=/cache/qemu-install --target-list=xtensa-softmmu \
      --enable-gcrypt --enable-slirp --disable-werror --disable-docs \
      --disable-gtk --disable-sdl --disable-vnc --disable-opengl --disable-capstone
  fi
  docker_run -w /cache/qemu-build "$QEMU_BUILDER" bash -c "ninja && ninja install >/dev/null"
  echo "qemu: $CACHE/qemu-install/bin/qemu-system-xtensa"
}

write_efuse() {
  # The eFuse image QEMU boots with, rewritten at every start: EFUSE=cgdn1 (default, a real
  # unit's BLOCK0: package ID 3, silicon v1.0, placeholder MAC) or generic (idf.py qemu's).
  python3 -I "$SRC/tools/efuse_image.py" "$CACHE/efuse.bin" --profile "${EFUSE:-cgdn1}"
}

cmd_fw() {
  sync_src
  # RELEASE=1: no development network (sdkconfig.release), for a real unit.
  local build=fw-build out=cgdn1 defaults="sdkconfig.defaults"
  if [ "${RELEASE:-0}" = 1 ]; then
    build=fw-release-build out=cgdn1-release defaults="sdkconfig.defaults;sdkconfig.release"
  fi
  # PROBE=sim|real: the trial build (firmware/main/probe.c), kept apart. "sim" joins the
  # simulator's network and logs to 10.0.2.2; "real" takes the network and the PC address from
  # reader-local.defaults (the flash reader's, made by you, chmod 600; never printed).
  # PROBE_RUN_S=N sets the trial length (default 600 s).
  local suffix=""
  if [ -n "${PROBE:-}" ]; then
    suffix="-probe"
    local pl="$CACHE/probe-local.defaults"
    : > "$pl"; chmod 600 "$pl"
    if [ "$PROBE" = real ]; then
      [ -f "$CACHE/reader-local.defaults" ] || { echo "PROBE=real needs $CACHE/reader-local.defaults (tools/dev.sh reader)"; exit 1; }
      sed -n -e 's/^CONFIG_CGDN1_READER_WIFI_SSID=/CONFIG_CGDN1_WIFI_SSID=/p' \
             -e 's/^CONFIG_CGDN1_READER_WIFI_PASSWORD=/CONFIG_CGDN1_WIFI_PASSWORD=/p' \
             -e 's/^CONFIG_CGDN1_READER_HOST=/CONFIG_CGDN1_PROBE_HOST=/p' "$CACHE/reader-local.defaults" >> "$pl"
      build=fw-probe-build out=cgdn1-probe defaults="sdkconfig.defaults;sdkconfig.release;sdkconfig.probe;/cache/probe-local.defaults"
    elif [ "$PROBE" = sim ]; then
      build=fw-probe-sim-build out=cgdn1-probe-sim defaults="sdkconfig.defaults;sdkconfig.probe;/cache/probe-local.defaults"
    else
      echo "PROBE must be real or sim"; exit 1
    fi
    [ -n "${PROBE_RUN_S:-}" ] && echo "CONFIG_CGDN1_PROBE_RUN_S=$PROBE_RUN_S" >> "$pl"
  fi
  # TEST_CRASH_S=N: a test build that crashes N s after boot (boot guard test), kept apart;
  # combines with PROBE (a trial build that crashes).
  if [ -n "${TEST_CRASH_S:-}" ]; then
    echo "CONFIG_CGDN1_TEST_CRASH_S=$TEST_CRASH_S" > "$CACHE/crash-test.defaults"
    build=${build/-build/-crash-build} out=$out-crashtest defaults="$defaults;/cache/crash-test.defaults"
  fi
  # TEST_HANG_S=N (with PROBE): a trial build that freezes its UI task N s after boot.
  if [ -n "${TEST_HANG_S:-}" ]; then
    echo "CONFIG_CGDN1_TEST_HANG_S=$TEST_HANG_S" > "$CACHE/hang-test.defaults"
    build=${build/-build/-hang-build} out=$out-hangtest defaults="$defaults;/cache/hang-test.defaults"
  fi
  # esp-homekit-sdk at a pinned commit.
  if [ ! -d "$CACHE/deps/esp-homekit-sdk/.git" ]; then
    git clone -q https://github.com/espressif/esp-homekit-sdk.git "$CACHE/deps/esp-homekit-sdk"
  fi
  git -C "$CACHE/deps/esp-homekit-sdk" checkout -q -f "$HOMEKIT_SDK_COMMIT"
  # Our patches on top (firmware/patches/esp-homekit-sdk-*.patch): the open SDK's MFi stub made
  # weak, so components/hk/mfi.c can answer pair setup with the board's Apple auth chip.
  for p in "$ROOT"/firmware/patches/esp-homekit-sdk-*.patch; do
    [ -f "$p" ] && git -C "$CACHE/deps/esp-homekit-sdk" apply "$p"
  done
  # Managed components (mdns, json_*, libsodium) from the IDF component registry, cached under
  # the cache mount (the default location in the image is not writable).
  # (/opt/esp/root_managed_components is where the manager keeps IDF's own; bind it writable.)
  mkdir -p "$CACHE/root_managed_components"
  rm -f "$CACHE/$build/sdkconfig"   # always from the defaults files, as with a fresh checkout
  docker_run -v "$CACHE/root_managed_components:/opt/esp/root_managed_components" \
    -e IDF_COMPONENT_CACHE_PATH=/cache/idf-components -e HOMEKIT_SDK=/cache/deps/esp-homekit-sdk \
    -e CGDN1_VER_SUFFIX="$suffix" -w /cache/src/firmware "$IDF_IMAGE" idf.py -B "/cache/$build" -D SDKCONFIG="/cache/$build/sdkconfig" \
    -D SDKCONFIG_DEFAULTS="$defaults" build
  # Keep the resolved versions with the sources.
  [ -f "$SRC/firmware/dependencies.lock" ] && cp "$SRC/firmware/dependencies.lock" "$ROOT/firmware/dependencies.lock"
  cp "$CACHE/$build/cgdn1.bin" "$CACHE/$out.bin"
  python3 -I "$SRC/tools/append_crc.py" "$CACHE/$out.bin" "$CACHE/$out.ota.bin"
  echo "fw: $CACHE/$out.bin (web update / slot image), $CACHE/$out.ota.bin (+CRC, stock type-23 push)"
}

cmd_reader() {
  # Default build: the simulator's network (CGDN1-Sim, open, receiver at 10.0.2.2) ->
  # reader.bin / reader.ota.bin. For a real unit set READER_SSID, READER_PASS and READER_HOST
  # (this PC's LAN IP) -> reader-real.bin / reader-real.ota.bin; the settings go into a defaults
  # file in the cache, never into the repo. READER_GIVE_UP_S overrides the 15 min fallback.
  sync_src
  local name=reader build=reader-build defaults="sdkconfig.defaults"
  if [ -n "${READER_SSID:-}${READER_HOST:-}${READER_GIVE_UP_S:-}" ]; then
    { [ -n "${READER_SSID:-}" ] && echo "CONFIG_CGDN1_READER_WIFI_SSID=\"$READER_SSID\""
      [ -n "${READER_SSID:-}" ] && echo "CONFIG_CGDN1_READER_WIFI_PASSWORD=\"${READER_PASS:-}\""
      [ -n "${READER_HOST:-}" ] && echo "CONFIG_CGDN1_READER_HOST=\"$READER_HOST\""
      [ -n "${READER_GIVE_UP_S:-}" ] && echo "CONFIG_CGDN1_READER_GIVE_UP_S=$READER_GIVE_UP_S"
      true; } > "$CACHE/reader-local.defaults"
    chmod 600 "$CACHE/reader-local.defaults"
    defaults="sdkconfig.defaults;/cache/reader-local.defaults"
    if [ -n "${READER_SSID:-}" ]; then name=reader-real; else name=reader-quick; fi
    build="$name-build"
  fi
  rm -f "$CACHE/$build/sdkconfig"   # re-read the defaults every time
  docker_run -e IDF_COMPONENT_MANAGER=0 -w /cache/src/reader "$IDF_IMAGE" \
    idf.py -B "/cache/$build" -DSDKCONFIG="/cache/$build/sdkconfig" -DSDKCONFIG_DEFAULTS="$defaults" build
  # The slot image is the app binary; append the CRC-32 trailer the stock OTA checks, giving the
  # exact bytes tools/cgdn1_ota_push.py would push.
  cp "$CACHE/$build/cgdn1_reader.bin" "$CACHE/$name.bin"
  python3 -I "$SRC/tools/append_crc.py" "$CACHE/$name.bin" "$CACHE/$name.ota.bin"
  echo "reader: $CACHE/$name.bin (slot image), $CACHE/$name.ota.bin (+CRC, for OTA push)"
}

cmd_image() {
  # bootloader + partition table + app in ota_0, then a factory record at 0x3D2000 like
  # the one Qingping writes (0x5A, MAC, 0xA5, serial length/serial at 0x4A, lcd_id at 0x5D).
  docker_run -w /cache/fw-build "$IDF_IMAGE" bash -c \
    "esptool.py --chip esp32 merge_bin --fill-flash-size 4MB -o /cache/flash.bin @flash_args >/dev/null"
  python3 -I "$SRC/tools/factory_record.py" "$CACHE/flash.bin" --lcd-id "$LCD_ID"
  rm -f "$CACHE/flash.bin.pristine"   # the simulator takes a new pristine copy at next boot
  echo "image: $CACHE/flash.bin (lcd_id $LCD_ID)"
}

cmd_stock() {
  local dump="$1"; shift
  [ "$(stat -c %s "$dump")" = 4194304 ] || { echo "$dump: not a 4 MB flash dump"; exit 1; }
  sync_src
  cp "$dump" "$CACHE/stock-flash.bin"
  rm -f "$CACHE/stock-flash.bin.pristine"
  if python3 -I -c "import sys; f=open(sys.argv[1],'rb'); f.seek(0x3D2000); sys.exit(f.read(1)!=b'\\xff')" "$CACHE/stock-flash.bin"; then
    python3 -I "$SRC/tools/factory_record.py" "$CACHE/stock-flash.bin" --lcd-id "$LCD_ID"
  fi
  # Redacted dumps have factory_nvs erased; stock's HomeKit init then crashes. Placeholder
  # setup info (tools/hap_factory_nvs.py), simulator only.
  if python3 -I -c "import sys; f=open(sys.argv[1],'rb'); f.seek(0x3F3000); sys.exit(f.read(0x4000)!=b'\xff'*0x4000)" "$CACHE/stock-flash.bin"; then
    python3 -I "$SRC/tools/hap_factory_nvs.py" "$CACHE/hap_setup.csv"
    docker_run -w /cache "$IDF_IMAGE" bash -c \
      "python -m esp_idf_nvs_partition_gen generate hap_setup.csv factory_nvs.bin 0x4000 >/dev/null"
    dd if="$CACHE/factory_nvs.bin" of="$CACHE/stock-flash.bin" bs=4096 seek=$((0x3F3)) conv=notrunc status=none
    echo "stock: placeholder HomeKit setup info written to factory_nvs (setup code 111-22-333)"
  fi
  if [ "${STOCK_PATCH:-1}" = 1 ]; then
    python3 -I "$SRC/tools/stock_sim_patch.py" "$CACHE/stock-flash.bin"
  fi
  cmd_sim --flash stock-flash.bin "$@"
}

cmd_dumptest() {
  # Rehearse the flash backup end to end: put the reader into a stock image's inactive slot
  # (what the type-23 OTA would leave), boot it under the real stock bootloader in the
  # simulator, and have it stream the whole flash to tools/dump_receiver.py, which checks the
  # dump is byte-for-byte the image we started from. Proves the reader image and the dump path
  # before anything is pushed to a device. Base image: $1 in the cache (default stock-flash.bin,
  # from `tools/dev.sh stock DUMP`). It must have stock active: the simulator writes its flash
  # file, so an image that went through an OTA test may already have a reader in the other slot
  # (stock-clean.bin.pristine is the untouched layout: 4.8.5 active, an older stock in slot 1).
  sync_src
  local base="${1:-stock-flash.bin}" port="${DUMP_PORT:-8071}"
  local rimg="${READER_IMG:-reader.bin}"
  [ -f "$CACHE/$rimg" ] || cmd_reader
  [ -f "$CACHE/$base" ] || { echo "$base not in $CACHE; run tools/dev.sh stock DUMP first"; exit 1; }
  cp "$CACHE/$base" "$CACHE/reader-test.bin"; rm -f "$CACHE/reader-test.bin.pristine"
  local slot_py="import sys; sys.path.insert(0, sys.argv[1]); from inject_slot import active_slot; print(active_slot(open(sys.argv[2], 'rb').read()))"
  local stock_slot; stock_slot=$(python3 -I -c "$slot_py" "$SRC/tools" "$CACHE/reader-test.bin")
  python3 -I "$SRC/tools/inject_slot.py" "$CACHE/reader-test.bin" "$CACHE/$rimg"
  cp "$CACHE/reader-test.bin" "$CACHE/reader-test.ref.bin"
  python3 -u "$SRC/tools/dump_receiver.py" --host 127.0.0.1 --port "$port" \
    --out "$CACHE/dump.bin" --expect "$CACHE/reader-test.ref.bin" > "$CACHE/dump_receiver.log" 2>&1 &
  local recv=$!
  (cd "$SRC/sim/bridge" && [ -d node_modules ] || npm install --silent --prefix "$SRC/sim/bridge")
  write_efuse
  node "$SRC/sim/bridge/server.mjs" --cache "$CACHE" --image "$QEMU_BUILDER" --lcd-id "$LCD_ID" \
    --flash reader-test.bin > "$CACHE/dump_sim.log" 2>&1 &
  local sim=$!
  for _ in $(seq "${DUMP_TIMEOUT:-120}"); do kill -0 "$recv" 2>/dev/null || break; sleep 1; done
  wait "$recv"; local rc=$?
  # Once confirmed, the reader must hand the unit back to stock: otadata selects the stock slot
  # again and stock boots (its "App version: Sparrow_..." banner; the stock bootloader is quiet).
  local back=no
  if [ "$rc" = 0 ]; then
    local mark; mark=$(wc -l < "$CACHE/dump_sim.log")
    for _ in $(seq 60); do
      if [ "$(python3 -I -c "$slot_py" "$SRC/tools" "$CACHE/reader-test.bin")" = "$stock_slot" ] &&
         tail -n +"$mark" "$CACHE/dump_sim.log" | grep -aq "App version: *Sparrow_"; then back=yes; break; fi
      sleep 1
    done
  fi
  kill "$sim" 2>/dev/null || true; docker rm -f cgdn1-sim >/dev/null 2>&1 || true
  cat "$CACHE/dump_receiver.log"
  echo "back to stock (slot $stock_slot booted again): $back"
  [ "$rc" = 0 ] && [ "$back" = yes ] && echo "dumptest: PASS" || { echo "dumptest: FAIL (rc $rc, back $back)"; return 1; }
}

cmd_sim() {
  sync_src
  write_efuse
  (cd "$SRC/sim/bridge" && [ -d node_modules ] || npm install --silent --prefix "$SRC/sim/bridge")
  exec node "$SRC/sim/bridge/server.mjs" --cache "$CACHE" --image "$QEMU_BUILDER" --lcd-id "$LCD_ID" "$@"
}

case "${1:-}" in
  qemu) cmd_qemu ;;
  fw) cmd_fw ;;
  reader) cmd_reader ;;
  dumptest) shift; cmd_dumptest "$@" ;;
  image) sync_src; cmd_image ;;
  sim) shift; cmd_sim "$@" ;;
  stock) shift; cmd_stock "$@" ;;
  all) cmd_qemu; cmd_fw; cmd_image ;;
  *) sed -n '2,15p' "$0"; exit 1 ;;
esac
