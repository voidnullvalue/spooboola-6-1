#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"
sdk=../vendor/sdk/CIU32L030_STDLib_V1.0.1/Drivers/CMSIS
arm-none-eabi-gcc -mcpu=cortex-m0plus -mthumb -Os -std=gnu11 \
    -Wall -Wextra -Werror -ffreestanding -fno-unwind-tables -fno-asynchronous-unwind-tables \
    -fno-builtin -nostdlib -I "$sdk/Core" -I "$sdk/Device" \
    -Wl,--build-id=none,-T,link.ld,-Map,diagnostic.map -o diagnostic.elf diagnostic.c
arm-none-eabi-objcopy -O binary --only-section=.vectors diagnostic.elf vectors.bin
arm-none-eabi-objcopy -O binary --only-section=.text diagnostic.elf text.bin
python3 compose-image.py
arm-none-eabi-objdump -h -d diagnostic.elf > diagnostic.lst
sha256sum diagnostic.bin > SHA256SUMS
cat SHA256SUMS
