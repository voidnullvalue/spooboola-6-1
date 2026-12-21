#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")"
./build-sram.sh

sdk=../vendor/sdk/CIU32L030_STDLib_V1.0.1/Drivers/CMSIS
flags=(-mcpu=cortex-m0plus -mthumb -Os -std=gnu11 -Wall -Wextra -Werror
       -ffreestanding -fno-unwind-tables -fno-asynchronous-unwind-tables
       -fno-builtin -fno-jump-tables -nostdlib -I "$sdk/Core" -I "$sdk/Device" -I . -I ../components/light_protocol)
test_dir=$(mktemp -d "${TMPDIR:-/tmp}/ciu32l030-image-test.XXXXXX")
trap 'rm -rf "$test_dir"' EXIT
uart_elf="$test_dir/peripheral-sram-uart.elf"
arm-none-eabi-gcc "${flags[@]}" -DPERIPHERAL_ALLOW_UART=1 \
    -Wl,--build-id=none,-T,sram-link.ld -o "$uart_elf" \
    peripheral.c channels.c ../components/light_protocol/protocol.c
arm-none-eabi-objcopy -O binary "$uart_elf" "${uart_elf%.elf}.bin"

if [[ -n "${PYTHON:-}" ]]; then
    python=$PYTHON
elif [[ -x /tmp/opencode/venv/bin/python ]]; then
    python=/tmp/opencode/venv/bin/python
else
    python=python3
fi
"$python" test-image.py peripheral-sram.elf --uart-elf "$uart_elf"
