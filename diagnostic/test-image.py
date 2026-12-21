"""Exercise the actual diagnostic image with modeled SRAM and MMIO storage."""
from pathlib import Path
from struct import pack, unpack
import sys

from unicorn import Uc, UC_ARCH_ARM, UC_HOOK_MEM_READ, UC_HOOK_MEM_WRITE, UC_MODE_MCLASS, UC_MODE_THUMB
from unicorn.arm_const import UC_ARM_REG_PC, UC_ARM_REG_SP

SRAM_BUILD = "--sram" in sys.argv
IMAGE = Path(__file__).with_name("diagnostic-sram.bin" if SRAM_BUILD else "diagnostic.bin").read_bytes()
FLASH, MAILBOX, SYSTICK = 0x08000000, 0x20000000, 0xe000e010
cpu = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
for base, size in ((FLASH, 0x10000), (MAILBOX, 0x2000), (0x40000000, 0x30000),
                   (0x50000000, 0x2000), (0xe000e000, 0x2000)):
    cpu.mem_map(base, size)
cpu.mem_write(MAILBOX + 0x100 if SRAM_BUILD else FLASH, IMAGE)
stack, entry = unpack("<II", IMAGE[:8])
cpu.reg_write(UC_ARM_REG_SP, stack)
cpu.reg_write(UC_ARM_REG_PC, entry)
writes = []
tick = False


def mmio_write(_cpu, _access, addr, size, val, _user):
    writes.append((addr, size, val))


def systick_read(_cpu, _access, _addr, _size, _value, _user):
    global tick
    cpu.mem_write(SYSTICK, pack("<I", 5 | (0x10000 if tick else 0)))
    tick = False


def run():
    cpu.emu_start(cpu.reg_read(UC_ARM_REG_PC) | 1, 0, count=200)


def status():
    return unpack("<11I", cpu.mem_read(MAILBOX, 44))


def command(seq, opcode, pin=0, duty=0, verification=0x56455231):
    cpu.mem_write(MAILBOX + 20, pack("<4I", opcode, pin, duty, verification))
    cpu.mem_write(MAILBOX + 12, pack("<I", seq))
    run()
    assert status()[4] == seq
    return status()[9:11]


cpu.hook_add(UC_HOOK_MEM_WRITE, mmio_write, begin=0x40000000, end=0x50001fff)
cpu.hook_add(UC_HOOK_MEM_READ, systick_read, begin=SYSTICK, end=SYSTICK)
run()
assert status()[0:3] == (0x34414944, 2 if SRAM_BUILD else 1, 0)
if SRAM_BUILD:
    assert unpack("<I", cpu.mem_read(SYSTICK + 4, 4))[0] == 47999
    assert not any(0x40003000 <= addr < 0x40003400 for addr, _, _ in writes)
assert status()[10] == 0xffffffff
assert not any(0x50000000 <= addr < 0x50002000 for addr, _, _ in writes)
writes.clear()
assert command(1, 2, 13, 100) == (1, 0xffffffff)
assert command(2, 2, 19, 100, 0) == (1, 0xffffffff)
assert not writes
assert command(3, 3, 0, 25) == (0, 0)
assert unpack("<I", cpu.mem_read(0x40012c40, 4))[0] == 25
assert (0x40012c20, 4, 0x1000) in writes
for _ in range(500):
    tick = True
    run()
assert status()[2] == 500 and status()[9:11] == (2, 0xffffffff)
assert unpack("<I", cpu.mem_read(0x40012c20, 4))[0] == 0
assert command(4, 2, 19, 100) == (0, 19)
assert (0x50000418, 4, 8) in writes
assert command(5, 1) == (0, 0xffffffff)
assert (0x50000428, 4, 8) in writes
assert not any(0x40022000 <= addr < 0x40022400 for addr, _, _ in writes)
assert all(addr != 0x50000000 or not value & 0x3c000000 for addr, _, value in writes)
print("Diagnostic image: boot, heartbeat, acknowledgement, pin gate, PWM, timeout, and all-off passed")
