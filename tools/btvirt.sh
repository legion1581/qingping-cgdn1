#!/usr/bin/env bash
# Virtual Bluetooth for the simulator: BlueZ's btvirt with
#   - server sockets (/tmp/bt-server-*), one of which the simulated ESP32 connects to, and
#   - one virtual controller registered in this computer's kernel, so BlueZ tools
#     (bluetoothctl, bleak, bitrate16/qingping, ...) see the simulated device on its
#     virtual radio. Real adapters are never touched.
#
#   tools/btvirt.sh start    start btvirt (needs sudo for /dev/vhci), power the virtual controller
#   tools/btvirt.sh stop
#   tools/btvirt.sh status
#
# The local controller is LE-only (-L): a pre-5.0 controller, so BlueZ scans with legacy
# scanning, which btvirt delivers the ESP32's legacy advertising to (it does not hand
# legacy advertising to an extended scanner). btvirt comes from Ubuntu's bluez-test-tools,
# extracted into the cache (no system install). Set BTVIRT_DEBUG=1 for its debug log.
set -euo pipefail

CACHE="${CGDN1_CACHE:-$HOME/.cache/qingping_cgdn1}"
BIN="$CACHE/bluez/usr/bin/btvirt"
LOG="$CACHE/btvirt.log"
SOCKS=(/tmp/bt-server-bredrle /tmp/bt-server-le)

fetch() {
  [ -x "$BIN" ] && return
  mkdir -p "$CACHE/bluez" && cd "$CACHE/bluez"
  apt-get download bluez-test-tools >/dev/null
  dpkg-deb -x bluez-test-tools_*.deb .
}

virtual_hci() {  # name of the virtual (btvirt) controller, e.g. hci2
  hciconfig 2>/dev/null | awk '/^hci/{h=$1} /Bus: Virtual/{sub(":", "", h); print h}' | head -1
}

virtual_addr() {
  hciconfig "$1" 2>/dev/null | awk '/BD Address/{print $3}'
}

case "${1:-}" in
  start)
    fetch
    sudo pkill -x btvirt 2>/dev/null || true
    sudo rm -f /tmp/bt-server-*
    flags=(-s -l1 -L)
    [ "${BTVIRT_DEBUG:-0}" = 1 ] && flags=(-d "${flags[@]}")
    sudo bash -c "nohup '$BIN' ${flags[*]} > '$LOG' 2>&1 &"
    for _ in $(seq 20); do [ -S "${SOCKS[0]}" ] && break; sleep 0.2; done
    sudo chmod 666 "${SOCKS[@]}"
    hci=""
    for _ in $(seq 20); do hci=$(virtual_hci); [ -n "$hci" ] && break; sleep 0.2; done
    [ -n "$hci" ] || { echo "no virtual controller appeared"; exit 1; }
    id=$(rfkill list | awk -F: -v h=" $hci" '$2 == h {print $1}')
    [ -n "$id" ] && sudo rfkill unblock "$id"
    sudo hciconfig "$hci" up
    addr=$(virtual_addr "$hci")
    printf 'select %s\npower on\n' "$addr" | bluetoothctl >/dev/null 2>&1 || true
    echo "btvirt: virtual controller $hci ($addr), sockets ${SOCKS[*]}"
    ;;
  stop)
    sudo pkill -x btvirt 2>/dev/null || true
    sudo rm -f /tmp/bt-server-*
    echo "btvirt stopped"
    ;;
  status)
    pgrep -a btvirt || echo "btvirt not running"
    hci=$(virtual_hci); [ -n "$hci" ] && echo "virtual controller $hci $(virtual_addr "$hci")"
    ;;
  *)
    sed -n '2,15p' "$0"; exit 1 ;;
esac
