#!/usr/bin/env python3
"""Validate the exact relocation and register ABI with a read-only FLM call."""
import importlib.util
from pathlib import Path
import re
import tempfile

from unicorn import Uc, UC_ARCH_ARM, UC_MODE_MCLASS, UC_MODE_THUMB, UC_HOOK_MEM_WRITE
from unicorn.arm_const import UC_ARM_REG_LR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R9, UC_ARM_REG_SP

spec = importlib.util.spec_from_file_location("app_flash", Path(__file__).with_name("app-flash.py"))
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)

with tempfile.TemporaryDirectory() as tmp:
    directory = Path(tmp)
    module.write_request(directory, "qualify")
    script = (directory / "request.tcl").read_text()
    addresses = {name: int(value, 16)
                 for name, value in re.findall(r"^set (flm_\w+) (0x[\da-f]+)$", script, re.M)}
    cpu = Uc(UC_ARCH_ARM, UC_MODE_THUMB | UC_MODE_MCLASS)
    cpu.mem_map(0x20000000, 0x2000)
    cpu.mem_write(addresses["flm_trap"], (directory / "flm.bin").read_bytes())
    cpu.reg_write(UC_ARM_REG_R0, 0x08000000)
    cpu.reg_write(UC_ARM_REG_R9, addresses["flm_static"])
    cpu.reg_write(UC_ARM_REG_SP, addresses["flm_stack"])
    cpu.reg_write(UC_ARM_REG_LR, addresses["flm_trap"] | 1)
    writes = []
    cpu.hook_add(UC_HOOK_MEM_WRITE, lambda _, __, address, size, ___, ____: writes.append((address, size)))
    cpu.emu_start(addresses["flm_find"] | 1, addresses["flm_trap"], count=1000)
    assert cpu.reg_read(UC_ARM_REG_PC) == addresses["flm_trap"]
    descriptor = cpu.reg_read(UC_ARM_REG_R0)
    assert addresses["flm_trap"] <= descriptor < 0x20001800
    assert writes and all(0x20000000 <= address <= 0x20001800 - size for address, size in writes)
    print(f"Official FLM descriptor lookup returned {descriptor:#010x}; all writes confined to SRAM")
