#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"
sdk=../vendor/sdk/CIU32L030_STDLib_V1.0.1/Drivers/CMSIS
arm-none-eabi-gcc -mcpu=cortex-m0plus -mthumb -Os -std=gnu11 \
    -DDIAGNOSTIC_SRAM -Wall -Wextra -Werror -ffreestanding -fno-unwind-tables \
    -fno-asynchronous-unwind-tables -fno-builtin -nostdlib -I "$sdk/Core" -I "$sdk/Device" \
    -Wl,--build-id=none,-T,sram-link.ld,-Map,diagnostic-sram.map -o diagnostic-sram.elf diagnostic.c
arm-none-eabi-objcopy -O binary diagnostic-sram.elf diagnostic-sram.bin
arm-none-eabi-objdump -h -d diagnostic-sram.elf > diagnostic-sram.lst
sha256sum diagnostic-sram.bin > SRAM-SHA256SUMS
arm-none-eabi-size diagnostic-sram.elf
