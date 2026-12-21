# CIU32L030 bench diagnostic

The diagnostic builds with the retained HED v1.0.1 CMSIS device headers and GNU Arm Embedded GCC. `./build.sh` creates an ELF, listing, map, checksum and 64 KiB application image. The build copies the hash-pinned factory image and overlays a 192-byte vector table and a 642-byte diagnostic text section in the erased tail. Only sectors `0x08000000`, `0x0800fa00`, and `0x0800fc00` differ. The stack starts at `0x20001800`; the mailbox occupies 44 bytes at `0x20000000` with no initialized data or BSS dependency. The diagnostic does not reconfigure PA13/PA14 and uses no option byte, OTP, security, or calibration register.

The program touches no GPIO at startup. The 1 ms heartbeat uses polled SysTick with the documented 4 MHz reset oscillator. The independent watchdog resets the MCU if the foreground loop stops. Commands require a new sequence and an explicit verification marker. Only one output can be active and every activation expires after 500 ms without automatic renewal. For deactivation, the code sets the selected pin low before disabling its PWM channel, if any. The diagnostic admits only confirmed active-high loads with safe external bias in reset. The compiled GPIO eligibility mask is an electrical-mode filter. It is not a physical load identification. The host requires operator registration with continuity and active-high evidence before it sends any activation. Keep optical emitters electrically disconnected.

| Word offset | Name | Semantics |
| --- | --- | --- |
| 0 | ID | `0x34414944` |
| 1 | Version | ABI 1 |
| 2 | Heartbeat | Incrementing approximate milliseconds |
| 3 | Sequence | Host writes last |
| 4 | Acknowledgement | Firmware publishes last |
| 5 | Command | 1 all off, 2 digital pulse, 3 TIM1 PWM |
| 6 | Pin | PA 0–15, PB 16–31, PF 32–47 |
| 7 | Duty | Percent, PWM limited to 1–50 |
| 8 | Verification | Host marker `0x56455231` |
| 9 | Status | 0 accepted, 1 invalid, 2 expired |
| 10 | Active pin | Encoded pin, or `0xffffffff` inactive |

The unit test drives the compiled ARM image in Unicorn against modeled SRAM and registers. It checks heartbeat, acknowledgement, pin restrictions, individual PWM, timer shutdown, inactivity expiry, and rejection of a missing verification marker. The emulator does not verify driver polarity, output waveforms, or optical safety.

## Interactive console

Run `./console.py --host 192.168.88.99` while the diagnostic image is booted and with the known OpenOCD binary in PATH or specified via `--openocd`. Use `status` and `off` before registering a pin. Registration requires component name, load role, and the physical evidence that it is a non-optical, active-high output with safe inactive bias. Use `pulse` for a traced motor or fan and `pwm` for a traced LED on PA0–PA3. The latter range maps to TIM1 channels 4, 3, 2 and 1. Use `observe` to add notes and `export` to create a mapping CSV. No firmware rebuild is needed when registering an eligible pin or editing the observed board mapping in the JSON file.

Board-level labels are pending physical continuity and observations. For now use the evidence in `../analysis/gpio-map.csv` and `../analysis/PHASE3-GPIO.md`. Identify a component at the driver side first and trace back to the MCU. Confirm off polarity and idle bias before registering it. No optical driver belongs in this console.

## SRAM development workflow

Use `build-sram.sh` for development. It builds `diagnostic-sram.bin` and an ELF without rebuilding or changing the saved persistent image. The SRAM layout is a 44-byte mailbox at `0x20000000`, a 256-byte-aligned vector table at `0x20000100`, diagnostic code beginning at `0x200001c0`, and stack top at `0x20001800`. Link-time checks reserve at least 1 KiB for stack. The watchdog is omitted. The launcher checks the ROM alias and 48 MHz ROM clock with undivided buses, halts once, verifies the payload in SRAM, and starts execution before closing the same OpenOCD session. Subsequent console connections attach while it runs.

```bash
# Run from the project root after entering ROM using the released BOOT0 strap.
export OPENOCD="$HOME/.espressif/tools/openocd-esp32/v0.12.0-esp32-20260424/openocd-esp32/bin/openocd"
export PROBE_HOST=192.168.88.99
diagnostic/build-sram.sh
"$OPENOCD" -f ciu32l030.cfg -f diagnostic/launch-sram.tcl
diagnostic/console.py
```

The SRAM mailbox identifies as version 2. Software inactivity timeout remains 500 ms while the CPU runs. Keep SWD sessions nonhalting during output tests because halting the CPU stops enforcement of the timeout. Keep optical emitters electrically disconnected throughout mapping. Only register a pin with a traced active-high, non-optical load and documented inactive bias. Use `off` before ending a bench session. Once mapping is complete, power-cycle the mainboard with BOOT0 released to discard the SRAM image and start factory flash.

For future persistent programming, require factory ROM boot first. Keep the programming, full-image verification, protected-region comparisons, and ROM context restoration in one OpenOCD session. After that session returns to ROM cleanly, manually power-cycle with BOOT0 released. The old reset-driven application-programming path is superseded for this board. The ROM-specific restoration implementation currently supports the known factory overlay restore. Extend and qualify it for any future replacement image before authorization to flash.
