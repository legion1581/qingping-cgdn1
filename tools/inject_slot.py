#!/usr/bin/env python3
"""Write an app image into a flash image's inactive OTA slot and boot-select it.

This recreates, inside a flash image, exactly what the stock type-23 OTA leaves behind: the
downloaded app written into the slot that was NOT running, and otadata pointing the next boot
at it. It lets the simulator boot an OTA'd image under the real stock bootloader, so the whole
"stock writes the inactive slot and reboots into our code" step can be rehearsed before doing
it to a device. It is a simulator tool: it never talks to hardware.

    inject_slot.py FLASH.bin APP.bin [--slot N] [--keep-stock]

FLASH.bin  a 4 MB flash image (edited in place).
APP.bin    the app image to place (reader.bin / reader.ota.bin, or any ESP32 app).
--slot N   force slot 0 or 1; default is whichever is NOT currently selected.
--keep-stock  do not change otadata (just write the slot).
"""
import argparse
import struct
import zlib

OTADATA = 0xD000
SLOTS = {0: 0x10000, 1: 0x1F0000}
SLOT_SIZE = 0x1E0000


def otadata_entry(flash: bytes, off: int):
    seq, = struct.unpack_from("<I", flash, off)
    crc, = struct.unpack_from("<I", flash, off + 28)
    valid = seq not in (0, 0xFFFFFFFF) and crc == zlib.crc32(struct.pack("<I", seq), 0xFFFFFFFF)
    return seq, valid


def active_slot(flash: bytes) -> int:
    best = None
    for off in (OTADATA, OTADATA + 0x1000):
        seq, valid = otadata_entry(flash, off)
        if valid:
            best = seq if best is None else max(best, seq)
    return 0 if best is None else (best - 1) % 2


def write_otadata(flash: bytearray, slot: int):
    # Two one-sector entries at 0xD000 and 0xE000; the one with the larger valid seq wins.
    # boot slot = (seq - 1) % num_ota. Write a fresh winning seq into both sectors.
    maxseq = 0
    for off in (OTADATA, OTADATA + 0x1000):
        seq, valid = otadata_entry(flash, off)
        if valid:
            maxseq = max(maxseq, seq)
    seq = maxseq + 1
    while (seq - 1) % 2 != slot:
        seq += 1
    entry = bytearray(b"\xff" * 32)
    struct.pack_into("<I", entry, 0, seq)
    struct.pack_into("<I", entry, 28, zlib.crc32(struct.pack("<I", seq), 0xFFFFFFFF))
    flash[OTADATA:OTADATA + 32] = entry
    flash[OTADATA + 0x1000:OTADATA + 0x1000 + 32] = entry
    return seq


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("flash")
    ap.add_argument("app")
    ap.add_argument("--slot", type=int, choices=(0, 1))
    ap.add_argument("--keep-stock", action="store_true")
    a = ap.parse_args()

    flash = bytearray(open(a.flash, "rb").read())
    if len(flash) != 0x400000:
        raise SystemExit(f"{a.flash}: not a 4 MB flash image")
    app = open(a.app, "rb").read()
    if not app or app[0] != 0xE9:
        raise SystemExit(f"{a.app}: not an ESP32 app image (first byte must be 0xE9)")
    if len(app) > SLOT_SIZE:
        raise SystemExit(f"{a.app}: {len(app)} bytes does not fit a {SLOT_SIZE:#x} slot")

    cur = active_slot(flash)
    slot = a.slot if a.slot is not None else 1 - cur
    off = SLOTS[slot]
    flash[off:off + SLOT_SIZE] = app + b"\xff" * (SLOT_SIZE - len(app))
    note = f"wrote {len(app)} bytes into slot {slot} (0x{off:06x}); active was slot {cur}"
    if not a.keep_stock:
        seq = write_otadata(flash, slot)
        note += f"; otadata -> boot slot {slot} (seq {seq})"
    open(a.flash, "wb").write(flash)
    print(note)


if __name__ == "__main__":
    main()
