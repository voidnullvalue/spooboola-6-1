# LedFx on SPOOBOOLA

Open the device's **LEDFx / DDP** panel. Enable DDP and save. In LedFx, add a
**DDP Device** using the address and settings shown in the panel. The bench
defaults are IP `192.168.88.99`, UDP port `4048`, **11 RGB pixels**, and
destination ID `1`. If you change the port, pixel count, or ID, apply the
same change in LedFx. The address follows the ESP32 Wi-Fi configuration.

The receiver supports DDP v1 UDP RGB888 writes, undefined type for RGB
compatibility, byte offsets, segmented or partial writes, PUSH including a
zero-data synchronization packet, and status discovery. It does not schedule
timecodes, serve frame readback, or interpret storage, DMX, or JSON control
packets. The first source to send data owns the receiver until timeout.
Completed frames are coalesced at the configured rate and only changed
outputs are sent in a single UART transaction.

## Default pixel order

| Zero-based pixel | LedFx fixture | Mapping |
| --- | --- | --- |
| 0 | SPOOBOOLA BeeEye | RGB input with saved amber extraction |
| 1 | SPOOBOOLA Derby | RGB |
| 2 | SPOOBOOLA Wash | RGB |
| 3 | SPOOBOOLA RGBW | RGB with white extraction |
| 4 | SPOOBOOLA Red Laser | Red component |
| 5 | SPOOBOOLA Green Laser | Green component |
| 6 | SPOOBOOLA Water Motor | Luminance |
| 7 | SPOOBOOLA BeeEye Motor | Luminance |
| 8 | SPOOBOOLA Laser Motor | Luminance |
| 9 | SPOOBOOLA Derby Motor | Luminance |
| 10 | SPOOBOOLA Green Star Laser | Green component |

Defaults use the saved names and are saved independently of the existing
light configuration. The controller restricts automated assignments to the
established lighting and emitter roles. Unidentified outputs, motors, and the
fan are excluded from the pixel selector. Multiple mapping rows can
read the same virtual pixel. A physical output can have one mapping writer.
Pixel indices in the web editor are one-based.

LedFx can retain a deactivated virtual's last color while other virtuals
on the same device keep streaming. If LedFx's global flush on deactivate
setting is disabled, send black on that virtual before deactivating it.
SPOOBOOLA cannot infer virtual activation from an RGB frame.

White extraction transfers a configurable fraction of the shared RGB
component to white. Amber extraction transfers the portion approximated by
RGB(255,128,0). RGBWA extracts white first. Mono and individual mappings
select luminance or one RGB component. Master brightness, per-component
limits, correction, gamma and inversion apply independently to each row.
The test control briefly applies one virtual pixel when no stream is active.
The export and import buttons save and restore the DDP configuration only.

## Arbitration and automation

DDP owns only its assigned lighting outputs and configured automatic motors.
Manual web and MQTT commands, groups, presets, and local effects—including
the three laser channels—continue on other outputs. With **Manual override**
enabled, a manual command takes over the affected DDP outputs until stream
timeout or release. Otherwise DDP wins on those outputs. Timeout can clear, hold, or restore light
levels. Automatic motors decelerate to off after demand and their stop
delay expire. **Release DDP** clears outputs it owns and blocks incoming
control until **Allow DDP** is pressed. Web and MQTT **All Off** also
release DDP immediately. Manual lighting controls remain available.

**Emergency Stop** clears light and motor outputs and persists across reboot.
Incoming DDP, manual commands, presets, and effects cannot clear the latch.
Use **Clear Stop** explicitly. The fan remains on through emergency stop,
stream loss, and target-link loss. The current CIU32L030 firmware drives
the confirmed fan at 100% and does not accept commands for it. The web
panel therefore shows the effective always-on policy. ESP32-only changes
cannot enable duty control, stream-dependent fan modes, or cooldown.

Motors have disabled, manual, fixed streaming, fixed associated-light,
associated pixel, and overall-intensity modes. Motor settings include
running limits, smoothing, ramp times, startup boost, and stop delay.
The manual sliders and API continue to use raw duty from 0 to 1000.
A nonzero manual motor request is clamped to the configured running range.
A stop-to-run transition uses the configured boost before settling.
Bench defaults are a 400 minimum and a 750 startup boost for 300 ms.
These are starting values, not measured RPM thresholds. Adjust minimum
and boost per motor while observing actual rotation.

## Laser integration and physical acceptance

| Evidence | Finding |
| --- | --- |
| [Factory GPIO trace](../analysis/PHASE3-GPIO.md) and [factory PWM analysis](../analysis/PHASE2.md) | The factory binary has PWM state gating and grouped shutdown paths. The traces do not establish which loads are emitters, their off polarity, or whether a hardware interlock independently removes emitter power. |
| [Recovery plan](../recovery/PLAN.md) and [bench history](../WORKLOG.md) | Emitter disconnection and exclusion were reverse-engineering precautions while driver identity, operating limits, and factory safeguards were being investigated. |
| [Replacement controller](../main/controller.c) and [DDP validator](../main/ddp_model.c) | The emitter routes use the same DDP component renderer as the other fixtures. The separate manual pulse control remains bounded, but is no longer needed for LedFx operation. |
| [DDP receiver](../main/ddp_service.c) and [replacement target](../peripheral/peripheral.c) | DDP ownership release, emergency stop, target communication timeout, and watchdog remain active. Emitter duties are explicitly cleared when DDP ownership ends, even when the selected lighting fallback is hold or restore. |

Pixels 4, 5 and 10 drive the restored red, green, and green-star emitter
routes. Config version 1 is upgraded in place when those saved reservation
names are present; every other setting and mapping is retained. The remaining
hardware constraint is specific: the laser modules are electrically
disconnected, and no connected-emitter measurement has established permitted
continuous duty/on-time or independently verified fail-off. Reconnect only
for a supervised acceptance run that measures PWM, black-frame, stream-loss,
emergency-stop, and reset behavior at the three driver outputs.

## Test tools

```bash
cc -std=c11 -Wall -Wextra -Werror -Imain -Icomponents/light_protocol \
    host/ddp-test.c main/ddp_model.c -lm -o /tmp/spoo-ddp-test
/tmp/spoo-ddp-test
host/ddp-send.py 192.168.88.99 --mode chase --pixels 11 --color 300000
host/ddp-send.py 192.168.88.99 --mode random --fps 100 --seconds 5
host/ddp-bench.py 192.168.88.99
```

The bench integration test temporarily changes DDP settings, applies brief
test levels, and restores the configuration. Keep emitters disconnected
during testing. Use `--chunk` to force packet segmentation even on short
virtual strips.

