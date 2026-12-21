# Phase 3 qualification status

## Probe and reset

ESP-IDF v6.0.2 rebuilt the SuperMini firmware with GPIO10 nRESET enabled. The USB flash verified. Existing Wi-Fi settings survived and OpenOCD still connects to `192.168.88.99:4441`. GPIO4 remains SWCLK and GPIO3 remains SWDIO. The probe releases reset to high impedance. The bench left optical emitters disconnected.

The target presented DPIDR `0x0bc11477` with reset asserted, but its MEM-AP did not enumerate while reset was held. OpenOCD found the AHB MEM-AP, IDR `0x04770031`, after releasing reset. This is why direct atomic connect-under-reset did not halt at the vector. The alternate sequence attached first, set `cortex_m vector_catch reset`, then pulsed GPIO10 using a gated-SRST configuration. That run halted the CPU at `0x080000d8` with MSP `0x20000510`, before the first factory instruction. RCC_CSR2 contained the NRST reset flag as well as the previously observed IWDG and POR/BOR flags. The log is `reset-pin-retry.log`.

Early attempts lost SWD after sessions ended while the core was halted. A target-only power cycle restored DPIDR. After correcting the SRAM breakpoint method and explicitly clearing vector catch before resetting to run, fresh OpenOCD processes could reconnect. The final state inspection showed the factory core running. RCC_CSR2 was `0x0c000003` at that point, with POR/BOR and pin-reset flags set and the IWDG flag clear.

The reset-vector catch is the chosen way around the factory watchdog. The core stayed at `0x080000d8` for at least 220 ms, beyond the 128 ms watchdog period, before executing the SRAM code. The CIU32L030's Flash Patch Breakpoint revision cannot place a hardware breakpoint in SRAM, so the test single-stepped seven instructions and read `0x51435150` at `0x20000024` with PC `0x2000000e`. The script then cleared vector catch and reset to run. The SRAM test and follow-up application readback are in `live-sram-stepped-after-cycle.log` and `../backups/application-2n1gwp9h/`. No IWDG freeze or persistent register change was needed.

## Existing network programmer and the official FLM

PyOCD's probe-server transport is distinct from the ESP32's native CMSIS-DAP TCP framing. Adapting it would add a transport integration and probe discovery dependency. The implemented path instead uses pyOCD only offline to parse and relocate the official HED FLM, then uses the existing OpenOCD link for SRAM writes, registers and breakpoint handling. The original CIU32L030 flash bank is not registered with an unrelated flash controller driver.

`app-flash.py` accepts exact 64 KiB bootable application images. `verify` performs a standalone readback. `qualify` checks the FLM relocation by running the vendor's descriptor lookup only. The lookup writes a temporary descriptor in SRAM and never calls flash Init, EraseSector or ProgramPage. The exact relocated lookup returned `0x200017b4` in the Thumb emulator. The relocated lookup also returned `0x200017b4` on the real target, stopping at an SRAM software breakpoint at `0x200014f8`. No erase, program or flash-controller initialization routine ran on hardware. The live descriptor test is in `../backups/application-xsljcbrg/qualify.log`.

Future `program` and `restore` modes require the exact image hash as explicit authorization, save original application data in a fresh run directory, and plan only changed 512-byte sectors. Each changed sector is erased and programmed before the next, with the reset-vector sector placed last. The Tcl allowlist enforces aligned addresses between `0x08000000` and `0x0800fe00` inclusive and a full 512-byte page. Option bytes and the Engineer region are outside every operation. The utility has no mass erase path. A fresh OpenOCD process reads the entire application and compares it byte-for-byte before the utility boots a successfully written image. Errors preserve the artifacts and skip the boot step. Offline mock tests exercised independent readback, the wrong-authorization gate, and two-sector replacement and restoration. Tcl tests accepted exactly the 128 application-sector starts and rejected option/calibration addresses.

## Reproduce the live qualification

From the project root with the existing SWD wiring and optical outputs disconnected:

```bash
export PROBE_HOST=192.168.88.99
export OPENOCD="$HOME/.espressif/tools/openocd-esp32/v0.12.0-esp32-20260424/openocd-esp32/bin/openocd"
"$OPENOCD" -f ciu32l030.cfg -c init -c poll -c targets -c shutdown
"$OPENOCD" -f ciu32l030.cfg -f recovery/connect-under-reset.cfg -f recovery/qualify-sram.tcl
# Use an environment with pyocd==0.47.0 for FLM relocation.
python recovery/app-flash.py qualify --host "$PROBE_HOST"
python recovery/app-flash.py verify --host "$PROBE_HOST"
```

The final independent 65,536-byte read in `../backups/application-rjnc9b14/` is byte-identical to both factory images and has the same verified SHA-256. The final fresh target-state inspection in `phase3-final-link.log` showed the core running. These checks were performed after the live FLM descriptor call.

The bench is ready to review a first **SWD-retaining** replacement image for a later, explicitly authorized application-flash operation with optical outputs disabled. That first image must retain SWD and verified safe outputs throughout boot. Erase/ProgramPage remain intentionally untested on silicon. For recovery after repurposing PA13/PA14, the attach-first sequence requires SWD at the moment of attachment. Before a persistent image switches those pins to UART, qualify the independent BOOT0/ROM UART path or demonstrate a repeatable pre-initialization attach from a build that actually remuxes them. The BOOT0 and ROM UART procedure is in `PLAN.md`.

Factory restoration evidence includes the independently matching full-size image and valid vectors, repeated hardware reset-vector catches, real SRAM execution and return from the official target FLM through the existing probe, exact official flash geometry, and tested host-sector bounds and independent readback. Phase 3 did not issue an erase/program operation.
