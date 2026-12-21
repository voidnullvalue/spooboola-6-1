# Phase 4 qualification status

The authorized diagnostic image is `diagnostic.bin`, SHA-256 `c4f5d3354a7b8524ed8a2d407391d90b8dbd9d719ee1c317e1d84932d830bb60`. It overlays the verified factory image at exactly three 512-byte sectors. Emulation passed boot, sequence handling, PWM, all-off, pin eligibility, and timeout checks. The console and export workflow are in `README.md`.

OpenOCD saved a complete prewrite image under `../backups/application-_krdflf0/`, then ran the official HED algorithm. Its Init, EraseSector, ProgramPage, and UnInit calls returned success for sectors `0x0800fa00`, `0x0800fc00` and `0x08000000` in that order. The separately opened readback session read the first 20,480 bytes, including the complete vector sector, and stopped when the SWD link failed. That prefix matches the authorized image byte for byte. The remaining bytes, diagnostic boot and mailbox access have not been verified on hardware. Factory restoration has not been executed.

The ESP32-C3 still answers CMSIS-DAP TCP. OpenOCD and direct CMSIS-DAP commands at several clock settings could not read target DPIDR. The direct command reported SWD ACK 7 with reset released, held, and immediately after release. Probe-side reset reports low/high as commanded. Target-side supply and reset voltage remain unverified. No further flash operations were attempted after the loss of communication. No explicit write was directed to option bytes, OTP, calibration, or security fields.

The programming utility now verifies the complete expected image in the same OpenOCD session before clearing reset catch and booting. It also performs the original independent post-boot readback. This removes the handoff from a halted core that previously caused link trouble. The updated workflow has passed mocked programming/restoration and range checks. The current target has not been reprogrammed using it.

## Resume once target SWD is available

1. Read and compare the complete diagnostic image with `recovery/app-flash.py verify --image diagnostic/diagnostic.bin`.
2. Read mailbox ID, version and heartbeat twice. Exercise all-off and check the acknowledgement. Avoid activation unless the named load has been physically traced and verified as active-high and non-optical.
3. Restore the original using the authorized factory restoration step. Independently compare all 65,536 bytes. Read the option and Engineer regions separately and compare them with the Phase 1 backups.
4. Export the board map after collecting actual physical observations. The current digital evidence is in `../analysis/gpio-map.csv` and `../analysis/PHASE3-GPIO.md`.
