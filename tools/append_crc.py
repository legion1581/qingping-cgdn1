#!/usr/bin/env python3
"""Append the stock OTA CRC-32 trailer to an ESP32 app image.

The stock firmware's type-23 OTA checks only `arch_ota_check_crc`: the last 4 bytes (LE) must
equal the reflected CRC-32 (init 0xFFFFFFFF, no final xor negate beyond the standard) of
everything before them. This is exactly what tools/cgdn1_ota_push.py --append-crc computes, so
the output here is byte-for-byte what would be pushed to a real unit.

    append_crc.py IN.bin OUT.bin
"""
import struct
import sys
import zlib


def crc32_qp(data: bytes) -> int:
    return ~zlib.crc32(data, 0xFFFFFFFF) & 0xFFFFFFFF


def main() -> None:
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    data = open(sys.argv[1], "rb").read()
    out = data + struct.pack("<I", crc32_qp(data))
    open(sys.argv[2], "wb").write(out)
    print(f"{sys.argv[2]}: {len(out)} bytes (image {len(data)} + 4-byte CRC {crc32_qp(data):08x})")


if __name__ == "__main__":
    main()
