#!/usr/bin/env python3
"""Write the eFuse image QEMU uses for the ESP32.

    efuse_image.py OUT.bin [--profile cgdn1|generic] [--bad-mac-crc]

cgdn1 (default): BLOCK0 as read from a real CGDN1 unit (espefuse, 2026-12-21): package ID 3
(an ID Espressif never assigned; stock IDF 5.5 PSRAM start-up aborts on it, see
firmware/components/esp_psram/README.md), silicon v1.0, 3/4 coding scheme, VDDSDIO forced to
3.3 V. Two fields are left blank on purpose: the factory MAC (the emulated access point only
delivers unicast frames to a station whose MAC is all zeros) and ADC_VREF (the simulator's
battery model assumes no eFuse ADC calibration). IDF reports the chip as v0.0 in the simulator,
not v1.0: QEMU's APB_CTRL_DATE has the rev-3 bit set, and the rev1 + rev3 bits without rev2
make no valid revision.

generic: the image `idf.py qemu` generates (package 0, chip revision 3, everything else blank).

--bad-mac-crc writes a placeholder factory MAC whose CRC byte does not match, as on every CGDN1
unit seen so far (the firmware copes: CONFIG_ESP_MAC_IGNORE_MAC_CRC_ERROR). With it the
simulated unit joins the access point but gets no IP address (see above).
"""
import argparse
import binascii
import struct

# From ESP-IDF v5.5 tools/idf_py_actions/qemu_ext.py ('esp32' target).
DEFAULT_EFUSE = binascii.unhexlify(
    "00000000000000000000000000800000000000000000100000000000000000000000000000000000"
    "00000000000000000000000000000000000000000000000000000000000000000000000000000000"
    "00000000000000000000000000000000000000000000000000000000000000000000000000000000"
    "00000000"
)

# BLOCK0 words 3-6 of the real unit (EFUSE_BLK0_RDATA3..6):
#   3 = 0xa600: CHIP_PACKAGE 3 (bits 9-11), CPU_FREQ_RATED, CHIP_VER_REV1
#   4 = 0x0001c035: CLK8M_FREQ, XPD_SDIO_REG + SDIO_TIEH (3.3 V) + SDIO_FORCE
#       (the unit's ADC_VREF, bits 8-12 = 1, is left out: see above)
#   5 = 0: no CHIP_VER_REV2 (with REV1 set: silicon v1.0)
#   6 = 5: CODING_SCHEME 3/4, CONSOLE_DEBUG_DISABLE
CGDN1_BLK0_W3_6 = (0x0000A600, 0x0001C035, 0x00000000, 0x00000005)

PLACEHOLDER_MAC = bytes.fromhex("ccb5d1000001")


def bad_crc_mac(data: bytearray) -> None:
    # BLOCK0 words 1-2: factory MAC (6 bytes, reversed) and its CRC8 in the next byte.
    data[4:10] = PLACEHOLDER_MAC[::-1]
    data[10] = 0x40  # deliberately wrong CRC


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--profile", choices=("cgdn1", "generic"), default="cgdn1")
    ap.add_argument("--bad-mac-crc", action="store_true")
    a = ap.parse_args()
    data = bytearray(DEFAULT_EFUSE)
    if a.profile == "cgdn1":
        data[12:28] = struct.pack("<4I", *CGDN1_BLK0_W3_6)
    if a.bad_mac_crc:
        bad_crc_mac(data)
    with open(a.out, "wb") as f:
        f.write(data)


if __name__ == "__main__":
    main()
