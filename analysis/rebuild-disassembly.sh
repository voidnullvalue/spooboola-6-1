#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"
backup=../backups/dump-5lt2EX0C
(cd "$backup" && sha256sum -c SHA256SUMS)
cmp "$backup/factory-1.bin" "$backup/factory-2.bin"
arm-none-eabi-objdump -D -b binary -m arm -M force-thumb \
    --adjust-vma=0x08000000 "$backup/factory-1.bin" > factory-thumb.asm
