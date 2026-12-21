# SPOOBOOLA firmware analysis

The factory image is preserved in the original project directory and in `~/SPOOBOOLA-factory-backup-xJPliK4i`. Both application images and both configuration images passed checksum verification after copying. The second copy is on the same host filesystem. All live Phase 2 operations were reads via the existing SWD probe. Factory flash and option bytes were left untouched.

## Vendor material and tools

`vendor/` contains the complete HED Standard Peripheral Library SDK v1.0.1, the Eclipse example project, the official CMSIS device header and SVD, DFPs for MDK, Eclipse and J-Link, the DS1010 Rev 1.4 datasheet, English RM1008 Rev 1.3 reference manual, UM1000 Rev 1.5, and AN1000 Rev 1.3. The Chinese RM1008 is retained in `docs/`. The DFP contains `CIU32L030x8.FLM`. Downloaded files and the FLM are listed in `vendor/SHA256SUMS`. HED's product page was retrieved through a certificate-chain error for link discovery. The artifact downloads from HED's linked storage host passed normal TLS validation; the hash manifest fingerprints the local copies. [HED CIU32L030 product and downloads](https://www.hed.com.cn/product/587.html)

`factory-thumb.asm` is an ARM GNU objdump listing of the verified raw binary at `0x08000000`, using little-endian Thumb. The device and actual executed instruction set are Cortex-M0+. Linear sweep also renders literal pools and tables as instructions, so instructions outside a traced function require validation. `rebuild-disassembly.sh` verifies the image before regenerating the listing.

## Reset and interrupt map

All addresses below are instruction addresses with the Thumb entry bit stripped. The reset vector reaches `0x080000d8`; it calls `0x0800760c`, which sets VTOR to `0x08000000` and initializes the clock-frequency variable. Next, `0x080000c0` sets SP to `0x20000510`, invokes the scatter-load table walker at `0x08000168`, and transfers through `0x080000c8` to the application at `0x08007b74`. The application calls board initialization at `0x08007fe8`, initializes mode state via `0x08007560 → 0x080078c0`, then runs a flag-driven dispatch loop beginning at `0x08007b80`.

| Interrupt | Entry | Observed work |
| --- | --- | --- |
| NMI, HardFault, SVC, PendSV | `0x080000e0`, `0x080000e2`, `0x080000e4`, `0x080000e6` | Each loops in place |
| SysTick | `0x0800754c` | Sets a foreground service flag in SRAM at `0x20000020` |
| IRQ13 TIM1 BRK/UP/TRG/COM | `0x0800762c` | Clears update status and configures/enables PWM mode on four channels |
| IRQ15 TIM3 | `0x080076bc` | Clears update status and calls IR sampling `0x08002a50`, software output scheduling `0x08001b78`, PA11 sampling `0x08002fe4`, and GPIO update `0x080017fc` |
| IRQ18 TIM8 | `0x080076f4` | Clears update status and sets a foreground service flag used by `0x08007ba0`–`0x08007ba4` |
| IRQ20 LPTIM1 | `0x08002ebc` | Tests interrupt enable/status bit 1 and clears that flag. Runtime enable and connected function are unverified |
| Other populated peripheral entries | `0x080000ea` | Default spin loop |

## GPIO, timers and effects

The GPIO table gives the manufacturer's pin numbers for each package and the evidence for board use. The full set of configured signals is consistent with QFN32. A chip-marking photo or pad count is still needed to confirm the package. Physical pad assignments currently come from the known programming harness: C is PA14, D is PA13, N is the reset signal, G is ground and V is the measured target supply. No identifiable factory-board photograph was found in the project or in the filename search under Projects, Pictures, and Downloads. Color, motor, fan, and laser net identification requires PCB photos or continuity traces. The table deliberately leaves these loads unassigned.

The factory runs RCH at nominal 48 MHz according to RCC_CSR1 bits 12:11 and RCC_CFG divisors. The SDK header's inline comment for the RCH48 encoding differs from the numeric expression; the expression agrees with RM1008. The values below are effective timer settings from documented registers. Wall-clock rates are nominal calculations assuming the timer clock follows the unprescaled 48 MHz APB clock.

| Timer | PSC / ARR | Function |
| --- | --- | --- |
| TIM1 | 3 / 255 | Four push-pull AF3 outputs on PA0–PA3 with channel order 4, 3, 2, 1. Live CCMR values are `0x6060` twice and CCER is `0x1111` with all four channels enabled and MCU output polarity high. Initial compare values are zero. Edge-aligned base rate is about 46.875 kHz. |
| TIM3 | 5 / 150 | Periodic IRQ for input polling and software modulation. Nominal tick about 18.875 µs. |
| TIM8 | 7 / 375 | Periodic IRQ drives foreground input and effect processing. Nominal tick 62.67 µs. |
| SysTick | computed from clock variable divided by 200, minus one | Nominal foreground tick 5 ms. |

The four-channel compare writer at `0x08007684` is called from the effect path at `0x080030fa` with all zeros, or from `0x080031c0` with independently computed channel values. The zero path is software state gating. `0x080017fc` drives additional output bits with per-output counters and threshold checks, including PB8 at `0x0800197a`–`0x0800199a`. `0x080078c0` initializes eight 19-byte records at SRAM `0x20000078` through `0x0800018c`. The `0x08002ef8` loop walks those records and updates effects. `0x08002e28` wraps an effect index across eight values. `0x08002e0c` toggles a state bit. `0x080047b8` clears the grouped GPIO output masks and related state. These are useful anchors for reconstructing effect tables and output sequencing. A grouped clear or PWM zero does not establish a physical laser interlock. No evidence yet identifies an individual motor, fan, or laser-enable signal or proves its load polarity.

## IR and auxiliary input

TIM3 samples PB1 at `0x08002a64`–`0x08002a78`. The code separates levels, measures pulse widths, collects 32 bits and extracts a command byte at `0x08002bf2`–`0x08002bf8`. The decoder checks that two high bytes have a zero bitwise intersection at `0x08002bce`–`0x08002bdc`. That check alone does not prove full complement validation. At `0x08002bc6` it requires a 32-bit count. The shape is consistent with a pulse-distance remote protocol. Exact protocol, repeat behavior, command labels, and the remote's observed timings remain unverified. PB0 is independently sampled in `0x08002cfc`, with a 50-sample threshold and branches into a state toggle and the eight-entry effect selection. PA11 is a separate sampled input at `0x08003028` and `0x0800307e` with counters. Its physical sensor remains unknown.

## Watchdog and SWD resets

`0x08007a74`–`0x08007a8e` writes IWDG keys `0x5555`, `0xaaaa`, and `0xcccc` and sets IWDG_CFG to zero. RM1008 table 19-1 identifies zero as the nominal 128 ms setting. The foreground loop feeds IWDG at `0x08007b80`–`0x08007b84`. Read-only SWD captured RCC_CSR2 `0x28000003`, which has both the sticky IWDG and POR/BOR flags set and the NRST-pin flag clear. DBG_APB_FZ1 was zero, including the IWDG freeze bit. The watchdog therefore explains reset during a debugger halt much longer than 128 ms, and the sticky flag confirms a watchdog reset has occurred. It does not timestamp either original event. The live reads issued no halt, reset, or register writes. Raw SWD logs are retained in this directory.
