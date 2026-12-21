# Diagnostic startup and loss of SWD

## What the logs establish

- SWD loss predates the diagnostic firmware. During Phase 3, the factory application was still in flash when a session ended while the CPU was halted. The next attach attempts returned invalid SWD ACK and no DPIDR. A target power cycle recovered the connection. See `../recovery/reset-pin-retry.log` and `../recovery/live-sram-reboot.log`.
- During the diagnostic write, the last FLM call returned at the SRAM software breakpoint at `0x200014f8`. The old writer removed the breakpoint and shut down without resetting to the application. The separate readback session initially obtained DPIDR and read 20,480 matching bytes before losing SWD. No diagnostic instruction, boot, heartbeat, or reset-vector catch was observed in that interval.
- With the BOOT0 procedure, SWD returned while the diagnostic image was still installed and later matched every byte. This proves that application flash contents alone did not prevent SWD communication in ROM boot. It does not establish that the diagnostic booted during an earlier power cycle, or that the diagnostic startup could not contribute to later symptoms.
- ROM was directly confirmed by a halted PC of `0x1ffd0518` during the no-reset restoration preflight. The exact hardware cause of target nonresponse after the programming-session handoff remains unmeasured.

## Factory versus diagnostic startup

| Aspect | Factory | Diagnostic |
| --- | --- | --- |
| Reset vector | `0x080000d9` | `0x0800fa63` |
| Initial stack | `0x20000510` | `0x20001800` |
| Vector base | Early reset helper writes VTOR `0x08000000` | Reset C entry writes the same VTOR after setting PRIMASK |
| Clock | Starts at the reset clock, initializes flash timing, selects RCH 48 MHz and checks ready in `0x08008064` | Uses the documented 4 MHz reset clock, with no RCC write on mailbox-only startup |
| SRAM and timers | Scatter-loads runtime data and initializes board timers and GPIO | Clears a 44-byte mailbox, polls SysTick, and keeps GPIO and TIM1 idle until a valid command |
| Watchdog | Configures 128 ms and feeds from the foreground loop | Uses the same nominal interval and key sequence but feeds only after observing a SysTick COUNTFLAG |
| SWD pins | Factory running GPIOA snapshot shows PA13/PA14 in AF0 | No startup writes to GPIOA mode or alternate-function registers. Later output commands mask only eligible pins and exclude PA13/PA14 |

RM1008's GPIO reset-state section identifies PA13 and PA14 as SWDIO and SWCLK both before and after reset. The diagnostic listing shows accesses to VTOR, SRAM, SysTick, and IWDG before the command loop. Its PRIMASK write masks normal interrupts, not debug-port access. The code does not enter Stop mode. No static evidence identifies an instruction that disables SWD.

A diagnostic-specific difference worth testing is the watchdog dependency on a healthy polled SysTick. If the loop stalls or COUNTFLAG never arrives, IWDG can reset the MCU repeatedly. Such a loop has not been observed and cannot explain the first link loss, which occurred before any diagnostic boot was commanded. The stronger explanation for that initial event is the observed halt/disconnect handoff failure, with physical/electrical versus debug-state cause still unresolved. The restored firmware provides a control with the same probe and wiring. If its normal boot exhibits the same fault, the case for a diagnostic-specific startup cause weakens further.

## Evidence retained

- `../backups/application-_krdflf0/program.log` and `readback.log` record the diagnostic write and interrupted readback.
- `../backups/rom-attach-mdDUfMJg/` contains the ROM boot probe and full diagnostic readback.
- `../backups/application-_eck93w0/` contains the factory restore transcript and same-session readbacks.
- `diagnostic.lst` and `../analysis/factory-thumb.asm` show the compiled startup paths.

No new diagnostic image was produced or flashed for this investigation. Future isolation can use a halted ROM or factory launch with an SRAM-only startup surrogate, checking documented reset flags and the clock/watchdog sequence before making another persistent change.

After restoration and ROM resume, SWD remained available. A read-only check showed the ROM vectors still mapped at zero, the restored factory vectors at 0x08000000, and the 48 MHz RCH selection in RCC_CSR1 (0x00001500). This checks that the restore ended in the original ROM session. A BOOT0-released power cycle and post-cycle sample are required to confirm factory application execution.
