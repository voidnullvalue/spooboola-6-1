#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"
./build-sram-test.sh > sram-layout.txt
result_address="$(arm-none-eabi-nm sram-test.elf | awk '$3=="__result" {print $1}')"
output="$(
    { sleep 1; printf 'xp /1wx 0x%s\nquit\n' "$result_address"; } |
        timeout 8 qemu-system-arm -M microbit -display none -serial none \
            -monitor stdio -device loader,file=sram-test.elf,cpu-num=0
)"
printf '%s\n' "$output" | tr '\r' '\n' | grep -Fx "$result_address: 0x51435150"
