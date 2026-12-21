#!/usr/bin/env python3
"""Execute selected factory routines against synthetic SRAM and GPIO registers."""
from pathlib import Path
import struct

from unicorn import Uc, UC_ARCH_ARM, UC_MODE_THUMB, UC_MODE_MCLASS, UC_HOOK_MEM_WRITE
from unicorn.arm_const import UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_SP

ROOT = Path(__file__).resolve().parents[1]
FLASH, SRAM, STOP = 0x08000000, 0x20000000, 0x0800fffe
IMAGE = (ROOT / "backups/dump-5lt2EX0C/factory-1.bin").read_bytes()
PORTS = {0x50000000: "PA", 0x50000400: "PB", 0x50001400: "PF"}


class Factory:
    def __init__(self):
        self.uc = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
        for address, size in ((FLASH, 0x10000), (SRAM, 0x2000), (0x40000000, 0x30000),
                              (0x50000000, 0x2000), (0xe000e000, 0x2000)):
            self.uc.mem_map(address, size)
        self.uc.mem_write(FLASH, IMAGE)
        self.uc.mem_write(SRAM, IMAGE[0x85c4:0x85e4])
        self.pins = {}
        self.uc.hook_add(UC_HOOK_MEM_WRITE, self.write_gpio, begin=0x50000000, end=0x500017ff)

    def write_gpio(self, _uc, _access, address, _size, value, _data):
        port = address & ~0x3ff
        offset = address - port
        if port not in PORTS or offset not in (0x18, 0x28):
            return
        for bit in range(16):
            if value & (1 << bit):
                self.pins[f"{PORTS[port]}{bit}"] = offset == 0x18

    def put(self, offset, value):
        self.uc.mem_write(SRAM + offset, bytes((value,)))

    def get(self, offset, size):
        return bytes(self.uc.mem_read(SRAM + offset, size))

    def run(self, entry):
        self.uc.reg_write(UC_ARM_REG_SP, 0x20001800)
        self.uc.reg_write(UC_ARM_REG_LR, STOP | 1)
        self.uc.emu_start(entry | 1, STOP, count=70000)
        if self.uc.reg_read(UC_ARM_REG_PC) != STOP:
            raise RuntimeError(f"Routine {entry:#x} failed to return")


def trace_pwm():
    print("Software PWM at phase 0 (one duty byte set to 1):")
    for record in range(8):
        base = 0x78 + record * 19
        for slot in range(16, 19):
            factory = Factory()
            factory.put(0x20, 1)
            for index in range(8):
                factory.put(0x79 + index * 19, 1)
            factory.put(base + slot, 1)
            factory.run(0x080017fc)
            active = ", ".join(pin for pin, high in factory.pins.items() if high)
            if active:
                print(f"  record {record} +{slot}: 0x{SRAM+base+slot:08x} -> {active}")
    print("GPIO visited with all duty bytes zero:")
    print(" ", ", ".join(factory.pins))


def effect_pins(factory):
    active = set()
    factory.pins.clear()
    for _ in range(120):
        for entry in (0x08002ef8, 0x08001bec, 0x080030cc, 0x080017fc, 0x08001b78):
            factory.run(entry)
        active.update(pin for pin, high in factory.pins.items() if high)
    compare = factory.uc.mem_read(0x40012c34, 16)
    return ",".join(sorted(active)) or "none", struct.unpack("<4I", compare)


def trace_commands():
    print("Decoded command dispatch starting in synthetic enabled state:")
    for command in (None, *IMAGE[0x85cb:0x85dc]):
        factory = Factory()
        factory.run(0x08007560)
        factory.put(0x20, 1)
        factory.put(0x42, factory.get(0x42, 1)[0] | 8)
        if command is not None:
            factory.put(0x4a, command)
        before = factory.get(0x20, 0xe0)
        if command is not None:
            factory.run(0x08004914)
        after = factory.get(0x20, 0xe0)
        deltas = ", ".join(
            f"+{offset + 0x20:02x}:{old:02x}>{new:02x}"
            for offset, (old, new) in enumerate(zip(before, after))
            if old != new and offset not in (2, 4, 0x22)
        )
        outputs = ", ".join(f"{pin}={int(high)}" for pin, high in factory.pins.items())
        label = "baseline" if command is None else f"0x{command:02x}"
        pins, compare = effect_pins(factory)
        print(f"  {label}: {deltas or 'no other SRAM changes'}; {outputs or 'no direct GPIO write'}")
        print(f"    120 synthetic iterations: high GPIO {pins}; final CCR1–4 {compare}")


if __name__ == "__main__":
    trace_pwm()
    trace_commands()
