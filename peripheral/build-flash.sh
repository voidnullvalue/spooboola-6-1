#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"

sdk=../vendor/sdk/CIU32L030_STDLib_V1.0.1/Drivers/CMSIS
arm-none-eabi-gcc -mcpu=cortex-m0plus -mthumb -Os -std=gnu11 -Wall -Wextra -Werror \
    -ffreestanding -fno-unwind-tables -fno-asynchronous-unwind-tables \
    -fno-builtin -fno-jump-tables -nostdlib -I "$sdk/Core" -I "$sdk/Device" \
    -I . -I ../components/light_protocol -DPERIPHERAL_PERSISTENT=1 \
    -DPERIPHERAL_ALLOW_UART=1 -Wl,--build-id=none,-T,flash-link.ld \
    -o peripheral-flash.elf peripheral.c channels.c ../components/light_protocol/protocol.c
arm-none-eabi-objcopy -O binary --gap-fill 0xff --pad-to 0x08010000 \
    peripheral-flash.elf peripheral-flash.bin
test "$(wc -c < peripheral-flash.bin)" -eq 65536
sha256sum peripheral-flash.bin
