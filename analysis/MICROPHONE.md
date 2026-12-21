# Factory microphone path

## Conclusion

The original firmware's sound-reactive input is **PA11**, configured as a
plain GPIO input with no internal pull.  It is a one-bit, thresholded sound
signal; it is not a raw ADC audio stream.  The most likely board arrangement
is an electret microphone/front end followed by a comparator (or a sound
module's `DO` output), but that circuit topology remains an inference until a
board photograph, continuity trace, or scope measurement is available.

This is sufficient for responsive level/beat-style effects, but cannot supply
truthful bass/mid/treble bands or an FFT.  Those require access to the analog
node before the threshold stage and a verified ADC-capable connection to the
ESP32 (or an equivalent digitizer).

## Evidence from the verified factory image

Source: `backups/dump-5lt2EX0C/factory-1.bin`, SHA-256
`f29c3ab763c99bb2c4ad54885ec2dee96c28b0a2d90c0a78e1bab7ad35e41f83`.
Addresses below use the raw Thumb image base `0x08000000`.

| Input | Factory role | Evidence |
| --- | --- | --- |
| PB1 | IR remote receiver | `0x08002a50` is a pulse-width / 32-bit remote decoder. |
| PB0 | Local button/control | `0x08002cfc` debounces a press for 50 timer samples, distinguishes press/release/hold, and advances an eight-entry effect selection. |
| PA11 | Sound-reactive gate | `0x08002fe4` samples bit 11 of GPIOA in the TIM3 interrupt and uses a per-effect threshold table before setting the reactive state. |

At `0x08007c38`, the PA11 initialization structure is `{ pin = 0x0800,
mode = GPIO_MODE_INPUT, pull = GPIO_NOPULL }`, passed to the GPIO initializer
with GPIOA (`0x50000000`).  The input routine calls the GPIO IDR helper at
`0x08007caa` with mask `0x0800`; it reads only a logical high/low state.
There is no ADC conversion setup, ADC result read, DMA capture, comparator
status read, or audio sample buffer on the traced factory path.  PA11 can be a
comparator-capable MCU pin, but that does not change how the factory program
uses it.

The factory runs this code from TIM3, nominally every 18.875 microseconds.  A
short warm-up is followed by high-state counts against eight threshold bytes
at `0x080084ce`:

```
60, 50, 40, 30, 20, 80, 66, 53
```

On enough high samples it enters a sound-active state.  While active, roughly
4,000 consecutive low samples clear that state (about 75 ms nominally).  That
is pulse-density/envelope behavior: loud or percussive material keeps the
gate alive, and quiet releases it quickly.  It is neither a waveform capture
nor frequency analysis.

## Consequences for SPOOBOOLA

1. Keep the ESP32 direct-ADC microphone mode disabled by default.  The
   factory evidence does not identify any microphone net connected to an
   ESP32 ADC pin, and GPIO3/GPIO4 are the established target UART route.
2. Reuse the existing target-controller architecture: add a compact, rate-
   limited PA11 telemetry field to the CIU32 peripheral protocol, then feed
   its edge density / active duration to the ESP32 effects engine.  Do not add
   direct per-effect hardware writes.
3. Derive level, noise floor, envelope, transient, beat and silence from the
   binary stream.  Audio Fire can modulate fuel/turbulence/embers from that
   envelope.  Effects advertised as frequency-aware must use a documented
   single-band fallback while the input remains digital.
4. Do not claim real bass/mid/treble values unless a raw analog node is
   verified.  The current Goertzel path remains an opt-in capability for that
   future case, not the discovered factory microphone path.

## Remaining hardware validation

Static analysis identifies the firmware endpoint with high confidence, but
cannot identify the physical component by itself.  The least invasive next
step is now implemented in the target source: protocol command `GET_AUDIO`
returns PA11's current level plus a cleared, windowed sample/high/edge count.
It is rate-limited by the ESP32 controller to 20 Hz and consumed only when
the user enables the **Original PA11 sound gate** source.  The target image
containing that command still requires its own explicit SWD update; an ESP
OTA does not modify CIU32L030 flash.  After that update, compare diagnostics
in silence, speech, and music.  A board photograph of the microphone area
would confirm whether the signal comes from a comparator/module and whether
an accessible analog node exists.
