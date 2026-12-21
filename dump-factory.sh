#!/usr/bin/env bash
set -euo pipefail
umask 077
export PROBE_HOST="${1:?Usage: dump-factory.sh PROBE_HOST}"
script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
mkdir -p "$script_dir/backups"
out="$(mktemp -d "$script_dir/backups/dump-XXXXXXXX")"
cd "$out"
for pass in 1 2; do
    "${OPENOCD:-openocd}" -f "$script_dir/ciu32l030.cfg" \
        -c 'init' -c 'halt 2000' -c 'mdw 0xe000ed00 1' \
        -c "dump_image factory-$pass.bin 0x08000000 0x10000" \
        -c shutdown 2>&1 | tee "read-$pass.log"
done
sha256sum factory-1.bin factory-2.bin | tee SHA256SUMS
cmp factory-1.bin factory-2.bin
python3 - <<'PY' | tee vectors.txt
from pathlib import Path
from struct import unpack_from

data = Path("factory-1.bin").read_bytes()
if len(data) != 0x10000 or len(set(data)) == 1:
    raise SystemExit("Unexpected length or uniform flash contents")
stack, reset, nmi, hard_fault = unpack_from("<4I", data)
print(f"Initial SP: {stack:#010x}; Reset vector: {reset:#010x}")
print(f"NMI: {nmi:#010x}; HardFault: {hard_fault:#010x}")
if not (0x20000000 < stack <= 0x20001800 and stack % 4 == 0):
    raise SystemExit("Initial SP is outside the expected SRAM stack range")
entry = reset & ~1
in_flash = 0x08000000 <= entry < 0x08010000 or 0 < entry < 0x10000
if not (reset & 1 and in_flash):
    raise SystemExit("Reset vector is outside flash or has no Thumb bit")
PY
printf 'Backup directory: %s\n' "$out"
"${OPENOCD:-openocd}" -f "$script_dir/ciu32l030.cfg" \
    -c 'init' -c 'halt 2000' \
    -c 'dump_image option-bytes.bin 0x1fff0000 0x200' \
    -c 'dump_image factory-calibration.bin 0x1fff0200 0x80' \
    -c shutdown 2>&1 | tee configuration-read.log
test "$(stat -c %s option-bytes.bin)" = 512
test "$(stat -c %s factory-calibration.bin)" = 128
sha256sum option-bytes.bin factory-calibration.bin > configuration-SHA256SUMS
