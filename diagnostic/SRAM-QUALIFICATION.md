# Live SRAM qualification

Normal boot with BOOT0 released was confirmed before entering ROM. OpenOCD identified DPIDR `0x0bc11477` and showed a running core, factory vectors `0x20000510, 0x080000d9` aliased at zero, VTOR `0x08000000`, RCH status `0x00001500`, and factory GPIOA mode `0x691555aa`.

After the operator entered ROM using the R32 BOOT0 pull-up procedure, `launch-sram.tcl` confirmed the ROM mapping and clock, halted the ROM CPU, loaded and verified 830 bytes at `0x20000100`, and resumed the SRAM diagnostic before disconnecting. Its watchdog is disabled. The launch session saw a running heartbeat advance from 60 to 152. Separate console sessions then read version 2, delivered all-off, and observed acknowledgement advance from 0 to 1 with status 0 and a continuing heartbeat. No output was energized during this qualification.

An independent 65,536-byte read while the SRAM diagnostic was running matched the original factory firmware exactly. Its SHA-256 was `f29c3ab763c99bb2c4ad54885ec2dee96c28b0a2d90c0a78e1bab7ad35e41f83`. See `../backups/application-sh59zrgd/` for the full readback and `sram-console-live.log` for the console evidence.

The diagnostic is left running from SRAM, with all outputs off, for the requested interactive mapping. When physical mapping is finished, issue all-off and power-cycle the mainboard with BOOT0 released. Check that the factory vectors are aliased at zero again. Component names, physically verified output assignments, and the permanent replacement firmware remain pending until bench mapping supplies the evidence.
