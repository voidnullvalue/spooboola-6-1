#!/usr/bin/env python3
"""Run the pinned HED application-flash FLM over the existing OpenOCD SWD probe."""
import argparse
import fcntl
import hashlib
import ipaddress
import os
from pathlib import Path
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
FLASH = 0x08000000
SIZE = 0x10000
SECTOR = 0x200
FACTORY = ROOT / "backups/dump-5lt2EX0C/factory-1.bin"
FACTORY_SHA256 = "f29c3ab763c99bb2c4ad54885ec2dee96c28b0a2d90c0a78e1bab7ad35e41f83"
FLM = ROOT / "vendor/pack/CMSIS/Flash/CIU32L030x8.FLM"


def digest(data):
    return hashlib.sha256(data).hexdigest()


def image(path):
    data = path.read_bytes()
    if len(data) != SIZE:
        raise ValueError("Image must be exactly 64 KiB of application flash")
    sp, reset = struct.unpack_from("<II", data)
    entry = reset & ~1
    if not (0x20000000 < sp <= 0x20001800 and sp % 4 == 0):
        raise ValueError("Invalid initial stack pointer")
    if not (reset & 1 and (FLASH <= entry < FLASH + SIZE or 0 < entry < SIZE)):
        raise ValueError("Invalid application reset entry")
    return data


def read_args(name):
    return ("-c", "init", "-c", f"dump_image {name} {FLASH:#x} {SIZE:#x}", "-c", "shutdown")


def run_openocd(args, directory, name, *commands, timeout=90):
    env = dict(os.environ, PROBE_HOST=args.host)
    with (directory / (name + ".log")).open("xb") as log:
        subprocess.run(
            [args.openocd, "-f", ROOT / "ciu32l030.cfg", *commands],
            cwd=directory, env=env, stdout=log, stderr=subprocess.STDOUT,
            timeout=timeout, check=True,
        )


def write_request(directory, operation, sectors=()):
    from elftools.elf.elffile import ELFFile
    from pyocd.core.memory_map import RamRegion
    from pyocd.target.pack.flash_algo import PackFlashAlgo

    expected = next(
        line.split()[0] for line in (ROOT / "vendor/SHA256SUMS").read_text().splitlines()
        if line.endswith("vendor/pack/CMSIS/Flash/CIU32L030x8.FLM")
    )
    if digest(FLM.read_bytes()) != expected:
        raise ValueError("Official FLM hash mismatch")
    flm = PackFlashAlgo(str(FLM))
    if (flm.flash_start, flm.flash_size, flm.page_size, flm.sector_sizes) != (
        FLASH, SIZE, SECTOR, [(0, SECTOR)]
    ):
        raise ValueError("FLM flash geometry mismatch")
    layout = flm.get_pyocd_flash_algo(SECTOR, RamRegion(start=0x20000000, length=0x1800))
    code = struct.pack(f"<{len(layout['instructions'])}I", *layout["instructions"])
    (directory / "flm.bin").write_bytes(code)
    with FLM.open("rb") as stream:
        symbols = ELFFile(stream).get_section_by_name(".symtab")
        offset = symbols.get_symbol_by_name("getFlash")[0]["st_value"]
    values = {
        "flm_trap": layout["load_address"],
        "flm_stack": layout["begin_stack"],
        "flm_static": layout["static_base"],
        "flm_buffer": layout["page_buffers"][0],
        "flm_find": layout["load_address"] + 4 + offset,
        "flm_init": layout["pc_init"],
        "flm_uninit": layout["pc_unInit"],
        "flm_erase": layout["pc_erase_sector"],
        "flm_program": layout["pc_program_page"],
    }
    request = "".join(f"set {name} {value:#x}\n" for name, value in values.items())
    request += f"set operation {operation}\n"
    request += "set sectors {" + " ".join(f"{address:#x}" for address in sectors) + "}\n"
    (directory / "request.tcl").write_text(request)


def flm_session(args, directory, name):
    run_openocd(args, directory, name,
                "-f", ROOT / "recovery/connect-under-reset.cfg",
                "-f", "request.tcl", "-f", ROOT / "recovery/flm-openocd.tcl",
                timeout=900)


def main():
    os.umask(0o077)
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("plan", "verify", "qualify", "program", "restore"))
    parser.add_argument("--image", type=Path)
    parser.add_argument("--rom-attach", action="store_true", help="Write the application from live ROM without a reset wire")
    parser.add_argument("--host", type=ipaddress.IPv4Address, default=ipaddress.IPv4Address("192.168.88.99"))
    parser.add_argument("--openocd", default=os.environ.get("OPENOCD", "openocd"))
    parser.add_argument("--authorize-sha256", help="Exact image hash required for program or restore")
    parser.add_argument("--expect-current-sha256", help="Require this prewrite application hash")
    args = parser.parse_args()
    args.host = str(args.host)
    if args.rom_attach and args.action not in ("program", "restore"):
        parser.error("--rom-attach requires program or restore")
    if args.image and args.action in ("restore", "qualify"):
        parser.error("This action does not accept an image")
    target_image = image(args.image or FACTORY)
    image_hash = digest(target_image)
    if not args.image and image_hash != FACTORY_SHA256:
        raise SystemExit("Verified factory image hash mismatch")
    writing = args.action in ("program", "restore")
    if args.expect_current_sha256 and not writing:
        parser.error("--expect-current-sha256 requires program or restore")
    if writing and args.authorize_sha256 != image_hash:
        parser.error("Programming requires explicit --authorize-sha256 matching the image")
    if args.action == "program" and not args.image:
        parser.error("Use --image for programming a replacement, or restore for factory firmware")
    print(f"Application {FLASH:#010x}–{FLASH + SIZE - 1:#010x}; SHA-256 {image_hash}", flush=True)
    if args.action == "plan":
        return
    with (ROOT / "backups/.app-flash.lock").open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        directory = Path(tempfile.mkdtemp(prefix="application-", dir=ROOT / "backups"))
        print(directory, flush=True)
        if args.action == "qualify":
            write_request(directory, "qualify")
            try:
                flm_session(args, directory, "qualify")
            except (subprocess.SubprocessError, OSError):
                run_openocd(args, directory, "restore-run",
                            "-f", ROOT / "recovery/connect-under-reset.cfg",
                            "-c", "init", "-c", "phase3_reset_pin", "-c", "cortex_m vector_catch none", "-c", "reset run", "-c", "shutdown")
                raise
            return
        if writing:
            run_openocd(args, directory, "prewrite", *read_args("prewrite.bin"))
            old = (directory / "prewrite.bin").read_bytes()
            if len(old) != SIZE:
                raise ValueError("Prewrite backup has unexpected length")
            prewrite_hash = digest(old)
            (directory / "prewrite.sha256").write_text(prewrite_hash + "\n")
            if args.expect_current_sha256 and prewrite_hash != args.expect_current_sha256:
                raise SystemExit(f"Prewrite application hash mismatch: {prewrite_hash}")
            sectors = []
            for offset in range(0, SIZE, SECTOR):
                page = target_image[offset:offset + SECTOR]
                if page != old[offset:offset + SECTOR]:
                    address = FLASH + offset
                    sectors.append(address)
                    (directory / f"page-{address:08x}.bin").write_bytes(page)
            if args.rom_attach:
                if args.action == "restore" and sectors:
                    if sectors != [FLASH, 0x0800fa00, 0x0800fc00] or digest(old) != (
                        "c4f5d3354a7b8524ed8a2d407391d90b8dbd9d719ee1c317e1d84932d830bb60"
                    ):
                        raise SystemExit("Live image is not the verified three-sector diagnostic overlay")
                backup = FACTORY.parent
                for name in ("option-bytes", "factory-calibration"):
                    (directory / f"expected-{name}.bin").write_bytes((backup / f"{name}.bin").read_bytes())
            if sectors:
                # An overlay restore can reinstate the complete factory boot
                # path before erasing the now-unreferenced diagnostic code.
                restoring_overlay = args.action == "restore" and all(
                    address == FLASH or target_image[address-FLASH:address-FLASH+SECTOR] == b"\xff" * SECTOR
                    for address in sectors
                )
                if not restoring_overlay:
                    sectors.sort(key=lambda address: address == FLASH)
                (directory / "expected-image.bin").write_bytes(target_image)
                write_request(directory, "program", sectors)
                if args.rom_attach:
                    with (directory / "request.tcl").open("a") as request:
                        request.write("set rom_attach 1\n")
                    (directory / "expected-prewrite.bin").write_bytes(old)
                (directory / "ERASE_PROGRAM_AUTHORIZED").write_text(image_hash + "\n")
                flm_session(args, directory, "program")
        if args.rom_attach and sectors:
            for name in ("option-bytes", "factory-calibration"):
                if (directory / f"{name}.bin").read_bytes() != (directory / f"expected-{name}.bin").read_bytes():
                    raise SystemExit(f"{name} comparison failed")
        readback_name = "independent-readback.bin" if args.rom_attach else "readback.bin"
        run_openocd(args, directory, "readback", *read_args(readback_name))
        readback = (directory / readback_name).read_bytes()
        (directory / "readback.sha256").write_text(digest(readback) + "\n")
        if readback != target_image:
            raise SystemExit("Independent readback mismatch. Review logs and reset state.")
        print("Complete 64 KiB readback matches", flush=True)


if __name__ == "__main__":
    main()
