#!/bin/bash
# Assemble the shim and write stock-4.8.5.json ({vaddr: hex}). Run inside espressif/idf.
set -euo pipefail
cd "$(dirname "$0")"
OUT=${1:-.}
xtensa-esp32-elf-as --text-section-literals -o "$OUT/shim.o" shim.S
xtensa-esp32-elf-ld -T link.ld -o "$OUT/shim.elf" "$OUT/shim.o"
python3 - "$OUT/shim.elf" "$OUT/stock-4.8.5.json" <<'PY'
import json, subprocess, sys
elf, out = sys.argv[1], sys.argv[2]
secs = subprocess.run(["xtensa-esp32-elf-objdump", "-h", elf], capture_output=True, text=True).stdout
patches = {}
for line in secs.splitlines():
    f = line.split()
    if len(f) >= 4 and f[1].startswith(".t_") or (len(f) >= 4 and f[1] == ".blob"):
        name, addr = f[1], int(f[3], 16)
        raw = subprocess.run(["xtensa-esp32-elf-objcopy", "-O", "binary", "-j", name, elf, "/dev/stdout"],
                             capture_output=True).stdout
        patches[f"0x{addr:08X}"] = raw.hex()
json.dump(patches, open(out, "w"), indent=1, sort_keys=True)
print({k: len(v) // 2 for k, v in patches.items()})
PY
