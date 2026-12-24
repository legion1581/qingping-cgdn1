#!/usr/bin/env python3
"""Write a CGDN1-style factory record into a 4 MB flash image (for the simulator).

The stock firmware keeps a per-unit record at 0x3D2000 inside the `test` partition
(layout from noxend/qingping-cgdn1 docs/hardware.md, confirmed on two units):

    +0x00  0x5A            magic, the only thing stock checks
    +0x01  MAC (6 bytes)
    +0x07  0xA5
    +0x4A  serial length, then the serial (NUL terminated)
    +0x5C  0xFF
    +0x5D  lcd_id          1 = 4-bit grey panel, anything else = 1-bit panel

    factory_record.py FLASH.bin [--lcd-id N] [--serial S] [--mac HEX]
"""
import argparse

RECORD = 0x3D2000


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("flash")
    ap.add_argument("--lcd-id", type=int, default=1)
    ap.add_argument("--serial", default="S00SIMULATED0001")
    ap.add_argument("--mac", default="ccb5d1000001")
    a = ap.parse_args()

    with open(a.flash, "r+b") as f:
        f.seek(0, 2)
        if f.tell() < RECORD + 0x1000:
            raise SystemExit(f"{a.flash}: smaller than 4 MB")
        rec = bytearray(b"\xff" * 0x60)
        rec[0] = 0x5A
        rec[1:7] = bytes.fromhex(a.mac)
        rec[7] = 0xA5
        serial = a.serial.encode()[:16]
        rec[0x4A] = len(serial)
        rec[0x4B:0x4B + len(serial)] = serial
        rec[0x4B + len(serial)] = 0
        rec[0x5C] = 0xFF
        rec[0x5D] = a.lcd_id & 0xFF
        f.seek(RECORD)
        f.write(rec)


if __name__ == "__main__":
    main()
