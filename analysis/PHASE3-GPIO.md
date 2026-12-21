# Phase 3 output and remote analysis

A controlled Cortex-M Thumb emulation of the factory routines independently varied one duty byte at a time at phase zero, and captured GPIO set/clear writes. The emulation uses synthetic SRAM state and modeled register storage. It does not simulate board wiring, clocks, optical output or analog components. The trace can be regenerated with `unicorn==2.1.4` using `trace-effects.py`.

## Outputs

The hardware block provides four compare values on TIM1 CH1–4, mapped to PA3, PA2, PA1 and PA0 respectively. The factory ISR at `0x080017fc` independently compares each of the following 17 duty bytes with the common phase byte at `0x2000005c`. Phase advances modulo 50. The set path drives the MCU output high and is gated by bit 0 of the associated record's byte 1. The factory also applies global state gates, and several outputs are written by other modes.

| Record | Duty byte and pin | Factory relationship |
| --- | --- | --- |
| 0 | `0x20000088` PA10, `0x20000089` PA15, `0x2000008a` PA9 | Three lanes share one record enable and effect state |
| 1 | `0x2000009b` PA12 | Single lane |
| 2 | `0x200000ae` PB5, `0x200000af` PB4, `0x200000b0` PB3 | Three lanes share one record enable and effect state |
| 3 | `0x200000c1` PB8, `0x200000c2` PF2 | Two lanes |
| 4 | `0x200000d6` PF1 | Uses the third slot only |
| 5 | `0x200000e7` PF4, `0x200000e8` PB7, `0x200000e9` PB6 | Three lanes. PF4 has the BOOT0 role before application startup |
| 6 | `0x200000fa` PA6, `0x200000fb` PA5, `0x200000fc` PA4 | Three lanes. PA4/PA5 are also documented ROM UART pins |
| 7 | `0x2000010d` PA7 | Single lane |

PA8 has a separate fixed-duty PWM path at `0x08001b78` when enabled by state bits in `0x20000052`. The counter at `0x20000002` cycles through 250 steps and the high window is 150 steps. It also has an alternate slow timed path at `0x08001bec`; these two paths share a physical MCU pin. No adjustable duty byte was found for PA8 in the 50-step scheduler.

The four hardware outputs plus 17 variable software outputs plus PA8 provide 22 separately addressable MCU output pins. The common phase and shared per-record enable do not make the lanes within a record share a duty byte. Hardware continuity is required to identify strings that share a driver, common loads, RGB ordering, and the count of physically independent loads. Three-lane records are candidate color groups. They do not identify a specific optical source.

The master-off transition at `0x080047b8` clears GPIOA `0x96f0`, GPIOB `0x01f8`, and GPIOF `0x0016`. PA8 and TIM1 have separate shutdown paths. An alternate effect path around `0x08006cee` drives PF2, PF1, PA5, PB7, PB4 and PA15 together under a software flag, or clears the group masks. These same pins can be driven independently in the PWM path. The grouping does not establish physical load type or prove laser gating.

## Remote commands

The factory initializes a 17-byte allowlist at `0x20000007` from flash `0x080085cb`. The decoder reports a command through `0x2000004a` and sets a pending flag. The foreground dispatcher at `0x08004914` checks the allowlist and updates state and record selection. Addresses below describe effects tested against synthetic initialized firmware state. Physical button captions remain unverified.

| Code | Verified dispatch behavior |
| --- | --- |
| `0x45` | Master toggle. Starting enabled, clears the global enable and writes the grouped GPIO outputs low. Alternate branch restarts application state. |
| `0x16`, `0x0c`, `0x19`, `0x47`, `0x07` | Selectively update the mode flag for records 0, 2, 3, 5 and 6 respectively, along with the shared selection at `0x20000052`. The affected output groups are those in the table above. |
| `0x46` | Switches the selection field at `0x20000052` to state 2 from the tested baseline. |
| `0x52` | Updates the pending command and mode fields including `0x20000025` and `0x2000002c`. |
| `0x44`, `0x0d`, `0x42` | Change the paired selector bytes at `0x2000002f` and `0x20000030`; `0x0d` and `0x42` set mode byte `0x2000002c` to 2. |
| `0x08`, `0x09`, `0x15`, `0x40`, `0x43` | Update the pending command byte in the tested state. Complete effect behavior requires other scheduler states. |
| `0x5e` | Allowlisted. No further state change in the tested baseline. |

The bounded synthetic scheduler trace recorded no light output for the default test state. It validates the direct command dispatch and the separate PWM write relationships. It does not establish the full time-dependent effect sequence on hardware.

## Minimal physical measurements

1. With the board unpowered and optical modules still disconnected, capture both PCB sides, the MCU marking/orientation, and connector labels. If pads are unclear, locate PF4/BOOT0 and the PA4/PA5 ROM UART pins at safe accessible nodes. The working SWD pads C, D and N already have functional evidence.
2. From the **driver input** or series gate/base resistor for each distinct load, find which candidate MCU pin it reaches. Start with the fan, each motor and each disconnected laser driver. For LED boards, trace each channel connector label through its driver to the four TIM1 or 17 software pins. Trace from the load side to avoid 22 redundant exploratory measurements. If PA8 routes to a driver, capture that connection separately because its timing is distinct.
3. Only where the circuit does not reveal inversion, measure idle and on-window logic levels at the identified driver input using isolated emitter connectors or a non-optical dummy load. Record shared nets and any independent hardware enable/feedback line. The first replacement can leave unknown outputs unavailable.
