#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"
arm-none-eabi-gcc -mcpu=cortex-m0plus -mthumb -nostdlib -Wl,--build-id=none \
    -Wl,-T,sram-test.ld -o sram-test.elf sram-test.S
arm-none-eabi-objcopy -O binary sram-test.elf sram-test.bin
arm-none-eabi-readelf -l -s sram-test.elf
