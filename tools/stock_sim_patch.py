#!/usr/bin/env python3
"""Patch a stock CGDN1 flash dump so it runs in the simulator. SIMULATOR ONLY: never flash
the result to a device.

QEMU emulates no Bluetooth hardware. The stock firmware's Bluetooth bring-up
(`arch_stack_enable`: release BT RAM, esp_bt_controller_init, enable, bluedroid init,
enable) blocks for good inside esp_bt_controller_init; the Wi-Fi start queued behind it
never happens and the HomeKit task aborts at "Enabling Wi-Fi" about 20 s later, so the
unit reboots in a loop. The patch makes `arch_stack_enable` return -1 at once, the path the
stock code already has for a Bluetooth init failure: it logs the error and carries on
without BLE.

Two ways to deal with that (--bt):
  pvhci (default)  replace the controller entry points with a paravirtual controller that
                   carries HCI to the simulator's cgdn1.pvhci device and on to BlueZ btvirt
                   (tools/pvhci/): Bluetooth works, the stock Bluedroid stack runs as is.
  off              make `arch_stack_enable` return -1 at once, the path stock already has
                   for a Bluetooth init failure: no BLE, everything else runs.

Only known builds are patched: the app's ELF SHA-256 and the original bytes at the patch
sites must match. The image checksum, the appended SHA-256 and Qingping's CRC-32 trailer
are recomputed, so the bootloader accepts the slot.

    stock_sim_patch.py FLASH.bin [--bt pvhci|off]   (patched in place; work on a copy)
"""
import argparse
import hashlib
import json
import struct
import sys
import zlib
from pathlib import Path

# Stock app builds this patch knows: ELF SHA-256 prefix -> patches (vaddr, original, new).
# Sparrow_v1.0.2-264-g6c0ce49 = stock 4.8.5.
#   0x4017c668 arch_stack_enable: entry a1, 80 ; (body)
#   new body start: movi.n a2, -1 ; retw.n   (both encodings copied from the same image)
KNOWN = {
    "02be8387f29662be": [
        (0x4017C66B, bytes.fromhex("b18ce0"), None),  # filled below from the image itself
    ],
}
PVHCI = {"02be8387f29662be": Path(__file__).parent / "pvhci" / "stock-4.8.5.json"}
# First bytes at each pvhci patch site in the known build (function entries).
PVHCI_ORIGINAL = {
    0x401C26D8: "364100e5bf42", 0x401C26E4: "364100", 0x401C2708: "364100ad02a5cf42",
    0x401C27BC: "364100", 0x401C298C: "364100", 0x401C2B34: "364100",
}
MOVI_A2_M1_AT = 0x4017C64A   # an existing `movi.n a2, -1` in this build
RETW_N_AT = 0x4017C666       # an existing `retw.n` in this build

OTADATA = 0xD000
SLOTS = {0: 0x10000, 1: 0x1F0000}
SLOT_SIZE = 0x1E0000


def active_slot(flash: bytes) -> int:
    best = None
    for off in (OTADATA, OTADATA + 0x1000):
        seq, = struct.unpack_from("<I", flash, off)
        crc, = struct.unpack_from("<I", flash, off + 28)
        if seq in (0, 0xFFFFFFFF) or crc != zlib.crc32(struct.pack("<I", seq), 0xFFFFFFFF):
            continue
        best = seq if best is None else max(best, seq)
    return 0 if best is None else (best - 1) % 2


def segments(img: bytes):
    n = img[1]
    pos = 24
    out = []
    for _ in range(n):
        load, size = struct.unpack_from("<II", img, pos)
        out.append((load, pos + 8, size))
        pos += 8 + size
    return out, pos


def file_offset(segs, vaddr):
    for load, off, size in segs:
        if load <= vaddr < load + size:
            return off + (vaddr - load)
    raise SystemExit(f"0x{vaddr:08x} is in no segment")


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("flash")
    ap.add_argument("--bt", choices=("pvhci", "off"), default="pvhci")
    a = ap.parse_args()
    path = a.flash
    flash = bytearray(open(path, "rb").read())
    slot = active_slot(flash)
    base = SLOTS[slot]
    img = flash[base:base + SLOT_SIZE]
    segs, end = segments(img)
    elf_sha = img[24 + 8 + 0x90:24 + 8 + 0x90 + 32].hex()[:16]  # esp_app_desc_t.app_elf_sha256
    if elf_sha not in KNOWN:
        raise SystemExit(f"unknown stock build (ELF SHA-256 {elf_sha}...): not patching")

    if a.bt == "off":
        movi = bytes(img[file_offset(segs, MOVI_A2_M1_AT):][:2])
        retw = bytes(img[file_offset(segs, RETW_N_AT):][:2])
        for vaddr, original, _ in KNOWN[elf_sha]:
            off = file_offset(segs, vaddr)
            if bytes(img[off:off + len(original)]) != original:
                raise SystemExit(f"bytes at 0x{vaddr:08x} differ from the known build: not patching")
            img[off:off + 4] = movi + retw
    else:
        for vaddr, original in PVHCI_ORIGINAL.items():
            off = file_offset(segs, vaddr)
            if bytes(img[off:off + len(original) // 2]).hex() != original:
                raise SystemExit(f"bytes at 0x{vaddr:08x} differ from the known build: not patching")
        for vaddr, code in json.load(open(PVHCI[elf_sha])).items():
            off = file_offset(segs, int(vaddr, 16))
            raw = bytes.fromhex(code)
            img[off:off + len(raw)] = raw

    # Checksum: XOR of all segment data, seeded 0xEF, in the last byte of the 16-byte block.
    chk = 0xEF
    for _, off, size in segs:
        for b in img[off:off + size]:
            chk ^= b
    pos = end + (15 - (end % 16))
    img[pos] = chk
    end = pos + 1
    if img[23]:  # hash appended
        img[end:end + 32] = hashlib.sha256(bytes(img[:end])).digest()
        end += 32
    # Qingping OTA trailer: reflected CRC-32 (init 0, no final xor) over the image.
    trailer = (~zlib.crc32(bytes(img[:end]), 0xFFFFFFFF)) & 0xFFFFFFFF
    img[end:end + 4] = struct.pack("<I", trailer)

    flash[base:base + SLOT_SIZE] = img
    open(path, "wb").write(flash)
    what = "Bluetooth bring-up skipped" if a.bt == "off" else "paravirtual Bluetooth controller"
    print(f"{path}: slot {slot} patched for the simulator ({what})")


if __name__ == "__main__":
    main()
