#!/usr/bin/env python3
"""Exercise the host erase/program plan and separate verification without a probe."""
import contextlib
import importlib.util
import io
from pathlib import Path
import sys
import tempfile
from unittest.mock import patch

spec = importlib.util.spec_from_file_location("app_flash", Path(__file__).with_name("app-flash.py"))
flash = importlib.util.module_from_spec(spec)
spec.loader.exec_module(flash)

original = flash.FACTORY.read_bytes()
replacement = bytearray(original)
replacement[0x8000] ^= 1
replacement[0xffff] ^= 1
memory = bytearray(original)
calls = []


def mock_openocd(_args, directory, name, *_commands, **_kwargs):
    calls.append(name)
    if name in ("prewrite", "readback"):
        (directory / f"{name}.bin").write_bytes(memory)
    if name == "program":
        pages = sorted(directory.glob("page-*.bin"))
        assert [page.name for page in pages] == ["page-08008000.bin", "page-0800fe00.bin"]
        for page in pages:
            address = int(page.stem[5:], 16)
            offset = address - flash.FLASH
            memory[offset:offset + flash.SECTOR] = page.read_bytes()


with tempfile.TemporaryDirectory() as temp:
    root = Path(temp)
    (root / "backups").mkdir()
    (root / "vendor").symlink_to(flash.ROOT / "vendor", target_is_directory=True)
    image = root / "replacement.bin"
    image.write_bytes(replacement)
    with patch.object(flash, "ROOT", root), patch.object(flash, "run_openocd", mock_openocd):
        args = ["app-flash.py", "program", "--image", str(image)]
        with patch.object(sys, "argv", args), contextlib.redirect_stderr(io.StringIO()):
            try:
                flash.main()
            except SystemExit as error:
                assert error.code == 2
            else:
                raise AssertionError("Programming accepted without authorization")
        assert not calls
        with patch.object(sys, "argv", args + ["--authorize-sha256", flash.digest(replacement)]):
            flash.main()
        assert calls == ["prewrite", "program", "readback"]
        assert memory == replacement
        calls.clear()
        with patch.object(sys, "argv", ["app-flash.py", "restore", "--authorize-sha256", flash.FACTORY_SHA256]):
            flash.main()
        assert calls == ["prewrite", "program", "readback"]
        assert memory == original
print("Mocked replacement and factory restore changed only two application sectors and verified independently")
