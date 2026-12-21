#!/usr/bin/env python3
"""Validate the vendor FLM metadata and relocation without opening a probe."""
from pathlib import Path

from pyocd.core.memory_map import RamRegion
from pyocd.target.pack.flash_algo import PackFlashAlgo

root = Path(__file__).resolve().parents[1]
flm = root / "vendor/pack/CMSIS/Flash/CIU32L030x8.FLM"
algo = PackFlashAlgo(str(flm))
assert (algo.flash_start, algo.flash_size, algo.page_size) == (0x08000000, 0x10000, 0x200)
assert algo.sector_sizes == [(0, 0x200)]
base, size = 0x20000000, 0x1800
loaded = algo.get_pyocd_flash_algo(0x200, RamRegion(start=base, length=size))
assert base <= loaded["load_address"] < base + size
assert loaded["load_address"] + len(loaded["instructions"]) * 4 <= base + size
for key in ("pc_init", "pc_unInit", "pc_erase_sector", "pc_program_page"):
    assert loaded[key] & 1 and base <= loaded[key] < base + size
print("Main flash: 0x08000000–0x0800ffff; 128 sectors of 512 bytes")
print("Algorithm load:", hex(loaded["load_address"]))
print("ProgramPage entry:", hex(loaded["pc_program_page"]))
print("Official FLM metadata and SRAM relocation checks passed.")
