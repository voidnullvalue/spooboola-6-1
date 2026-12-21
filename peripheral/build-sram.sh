#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"
sdk=../vendor/sdk/CIU32L030_STDLib_V1.0.1/Drivers/CMSIS
flags=(-mcpu=cortex-m0plus -mthumb -Os -std=gnu11 -Wall -Wextra -Werror
       -ffreestanding -fno-unwind-tables -fno-asynchronous-unwind-tables
       -fno-builtin -fno-jump-tables -nostdlib -I "$sdk/Core" -I "$sdk/Device" -I . -I ../components/light_protocol)
arm-none-eabi-gcc "${flags[@]}" -DPERIPHERAL_PERSISTENT=1 \
    -DPERIPHERAL_ALLOW_UART=1 -fsyntax-only peripheral.c channels.c ../components/light_protocol/protocol.c
case "${1:-}" in
    "") image=peripheral-sram; mode=() ;;
    --live) image=peripheral-live; mode=(-DPERIPHERAL_ALLOW_UART=1 -DPERIPHERAL_LIVE_SRAM=1
         -Wl,--defsym=__sram_image_base=0x20000400) ;;
    *) echo "Usage: $0 [--live]" >&2; exit 2 ;;
esac
arm-none-eabi-gcc "${flags[@]}" "${mode[@]}" \
    "-Wl,--build-id=none,-T,sram-link.ld,-Map,$image.map" \
    -o "$image.elf" peripheral.c channels.c ../components/light_protocol/protocol.c
arm-none-eabi-objcopy -O binary "$image.elf" "$image.bin"
arm-none-eabi-objdump -h -d "$image.elf" > "$image.lst"
sha256sum "$image.bin" > "$image.sha256"
arm-none-eabi-size "$image.elf"
