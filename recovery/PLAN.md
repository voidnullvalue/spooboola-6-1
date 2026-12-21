# Recovery and replacement firmware plan

## Linux flash toolchain

The official HED MDK pack is retained under `../vendor/mdk/`. Its PDSC describes Cortex-M0+ and an application flash range of `0x08000000–0x0800ffff`. pyOCD 0.47.0 recognized `ciu32l030x8` and loaded the FLM metadata. The FLM describes 128 sectors of 512 bytes, with a 512-byte page and minimum program length. The algorithm, both buffers and stack fit the 6 KiB SRAM layout supplied to pyOCD. `check-pack.py` reproduces the metadata and relocation check without opening a target.

```bash
python -m venv /path/to/pyocd-env
/path/to/pyocd-env/bin/pip install pyocd==0.47.0
pack=$(find vendor/mdk -name '*.pack' -print -quit)
/path/to/pyocd-env/bin/pyocd list --targets --pack "$pack"
/path/to/pyocd-env/bin/python recovery/check-pack.py
```

The existing ESP32-C3 is the selected programmer. `app-flash.py` uses OpenOCD over TCP and relocates the HED FLM with pyOCD offline. No USB debug probe or spare target is required to run the qualified read-only workflow. See [Phase 3 qualification](PHASE3.md) for the on-target SRAM and FLM results, application bounds, and readiness conditions. The first later write requires explicit authorization for the exact application image hash.

## Recovery after PA13 and PA14 become UART

Use two independently testable recovery paths before changing pin mux in persistent firmware.

- **SWD under reset.** Preserve access to pads C, D and N. Use a USB probe with working nRESET or qualify a separate ESP32-C3 build with GPIO10 nRESET enabled and matching OpenOCD reset configuration. Verify nRESET at the target with a scope, and verify that the probe can catch the CPU before pin mux or watchdog initialization. During recovery, set the UART bridge TX to high impedance before applying SWD. The Phase 3 probe enables GPIO10 and has validated attach-first reset-vector catch on the factory image. The MEM-AP does not enumerate while nRESET is held.
- **ROM UART.** The saved first two option words have valid complements. RM1008 decodes RDP `0xaa` as level 0 and bit 14 of the second option word as `BOOT_SEL=0`, selecting the physical BOOT0 input. PF4 is BOOT0 on QFN32 pin 31. High at reset selects ROM. HED's UM1000 §9 specifies UART2 on PA4 TX and PA5 RX for ROM v1.0.2, at 115200 8N1. Earlier ROM versions changed pin assignments. Keep BOOT0 released after the reset sampling window because the factory application configures PF4 as an output. Use board-compatible levels and weak or isolated strap control to avoid contention. Route the ROM UART through a separate voltage-compatible adapter. With laser modules disconnected, prove ROM entry by sending the documented `0x7f` synchronization byte and expecting `0xb3`. Query the ROM version using its documented read-only command, then release BOOT0 and confirm normal boot. Leave factory option bytes intact.

This path does not rely on application code. It requires physically locating PF4, PA4 and PA5 and verifying the actual ROM revision. No boot strap or reset changes were made in Phase 2. A startup grace period with SWD left enabled is useful for normal debugging but cannot substitute for these independently accessible recovery routes.

## SRAM-only test

`build-sram-test.sh` builds a Cortex-M0+ ELF and raw binary mapped entirely into `0x20000000–0x200017ff`. The code sets SP, XORs two constants, writes one word to SRAM and waits. It does not use a vector table, interrupts, or any MCU peripheral. GNU Arm GCC 9.3 produced the image and QEMU 11.1.2's Cortex-M0 micro:bit model returned `0x51435150` at `0x20000024`. Run `test-sram-qemu.sh` to reproduce. This confirms the build and execution in emulation. The test was not loaded into the factory MCU's live SRAM.

For later silicon qualification, use a spare target or a board held in the independently verified recovery state with loads disconnected. Read ELF symbols each time, halt, mask interrupts, load only into SRAM, set Thumb state and the entry PC, run to a hardware breakpoint at `done`, and read `__result`. Verify the sentinel and reset back into the verified recovery state. Keep active flash algorithms and this test in separate debug sessions because they share SRAM.

## Replacement implementation

| Stage | Implement | Exit evidence |
| --- | --- | --- |
| 1. Confirm board | Photograph both sides and chip marking. Trace C/D/N, PF4, PA4/PA5, PA0–PA3, PB1, PB0, PA11 and the switched GPIO set to their test pads and device connectors using continuity with power removed. Record measured logic polarities on isolated loads or at driver inputs. | Annotated board photos and verified GPIO / component / polarity table |
| 2. Establish recovery | Qualify reset catch and ROM handshake. Use the official FLM and SRAM smoke test on a spare. Record verified factory restore and repeat the recovery sequence with a test app that repurposes SWD pins. | Recovery independent of replacement firmware and a byte-verified restore |
| 3. Bring up board support | Use vendor CMSIS definitions, a Cortex-M0+ linker script for 64 KiB flash and 6 KiB SRAM, startup zero/copy, and explicit safe pin states. Load inactive output values before switching pin directions. Capture reset cause early. Keep SWD at reset until an explicit mode transition. | Interrupt vector audit, linker size report, oscilloscope capture of startup pin levels |
| 4. Bring up lights and motion | Start with independent TIM1 PWM values and map all four channels to observed loads. Expose RGB and RGBW profiles after hardware identification, apply duty limits and optional gamma in the effect layer. Separate motor and fan drivers with confirmed timings, off polarity, and any minimum duty or cool-down requirements. Start each output in isolation. | Four individually identified PWM channels, measured motion/fan response, and documented boot behavior |
| 5. Add control and effects | Use a bounded UART1 parser for PA13 RX / PA14 TX. Begin at 115200 8N1 and validate signal integrity across the fixed translator wiring. Add version, health, set-channel, set-mode and stop commands with bounds checks and sequence tracking. Use a nonblocking effect scheduler with explicit pattern state, and a separately tested IR decoder built from measured traces and confirmed button codes. | Parser tests, malformed-frame recovery, fixed wiring verified, remote action table, and effect timing tests |
| 6. Fault handling and optical output | A single supervisor services the independent watchdog only after input, output, and scheduler health checks have completed. Define fail-off on reset, communication timeout, state corruption, and watchdog failure. Keep laser outputs unavailable while driver identity, off level, hardware interlocks, and factory timing remain unverified. Preserve any hardware safety path and verify it independently of software with optical emitters electrically disconnected. | Fault injection demonstrates de-energized outputs, including pre-main and reset intervals. Any later laser enable requires separate review and validation of the original safeguards. |

Use static buffers and no dynamic allocation in normal operation. Keep requested, validated and applied output states distinct, commit PWM updates on timer boundaries, and expose fault/reset status over UART. The application serial bus uses the specified ESP32 GPIO3 TX and GPIO4 RX, while ROM recovery uses a different physical UART. Preserve the complete factory image, option bytes, and calibration artifacts as restore references.

## Phase 3 scheduler and interlocks

Keep PA0–PA3 on TIM1 and commit preloaded CCRs together. Assign timer-driven software PWM only to physically confirmed LED lanes. TIM3 can schedule the rising edge and sorted falling edges within each frame, using one GPIO set/reset mask per port at each event. This keeps a common frame without sharing duty values and avoids a high fixed interrupt rate. Keep PA8 separate until its driver is identified. Separate motor and fan service routines use timestamped states and independent duty or enable commands. If the board requires fan run-on, enforce it in the supervisor when proven by hardware or factory behavior.

Initialize verified inactive latch values before changing pin modes. Leave the remaining pins in their reset or characterized input state. On boot, keep PA13/PA14 in SWD mode while a servicing window runs. Only enter UART mode after an explicit enabling condition, and give a board-level recovery strap priority. Reserve PF4 as BOOT0 on the first replacement and retain PA4/PA5 access for ROM recovery. Use decimal timeouts with wrap-safe monotonic tick differences, a bounded UART frame with sequence and integrity check, and default to inactive outputs after timeout or invalid control state. Re-arm after a fresh explicit request. The IWDG supervisor feeds only when the scheduler and safety state have made progress. A UART timeout cannot maintain optical output, and no generic pin or raw-write command may enable optical drivers.

The Phase 3 trace is linked in `../analysis/PHASE3-GPIO.md`. Factory optical safeguards remain a qualification gate. Preserve and measure any independent enable, rotation or cooling interlock before adding an optical command.
