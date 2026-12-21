#!/usr/bin/env python3
"""Exercise patched LedFx lifecycle and DDP output over loopback UDP."""
import ast
from functools import cached_property
import logging
from pathlib import Path
import socket
import struct
import sys
import threading
from types import SimpleNamespace

import numpy as np


def load_methods(path, class_name, methods, base=object, members=()):
    """Load upstream methods without starting LedFx audio or its web server."""
    tree = ast.parse(path.read_text(), filename=str(path))
    cls = next(node for node in tree.body
               if isinstance(node, ast.ClassDef) and node.name == class_name)
    cls.decorator_list = []
    cls.bases = [ast.Name(id="Base", ctx=ast.Load())]
    cls.body = [
        node for node in cls.body
        if (isinstance(node, ast.FunctionDef) and node.name in methods)
        or (isinstance(node, ast.Assign)
            and all(isinstance(target, ast.Name) and target.id in members
                    for target in node.targets))
    ]
    namespace = dict(globals(), Base=base, ndarray=np.ndarray,
                     DeviceUpdateEvent=lambda *args: args,
                     VirtualPauseEvent=lambda *args: args,
                     _LOGGER=logging.getLogger(__name__))
    exec(compile(ast.fix_missing_locations(ast.Module(body=[cls], type_ignores=[])),
                 str(path), "exec"), namespace)
    return namespace[class_name]


def verify(source):
    device_class = load_methods(
        source / "devices/__init__.py", "Device",
        {"activate", "deactivate", "is_active", "update_pixels", "_update_pixels",
         "assemble_frame", "priority_virtual", "_virtuals_objs", "virtuals",
         "clear_virtual_segments", "invalidate_cached_props"},
    )
    ddp_class = load_methods(
        source / "devices/ddp.py", "DDPDevice", {"flush", "send_out", "send_packet"},
        device_class,
        {"VER1", "PUSH", "DATATYPE", "MAX_PIXELS", "MAX_DATALEN"},
    )
    virtual_class = load_methods(
        source / "virtuals.py", "Virtual", {"deactivate", "deactivate_segments"},
    )
    virtual_class.active = property(lambda self: self._active)
    fixtures = (
        "BeeEye", "Derby", "Wash", "RGBW", "Red Laser", "Green Laser",
        "Water Motor", "BeeEye Motor", "Laser Motors", "Derby Motor",
        "Green Star Laser",
    )
    colors = np.arange(1, 34, dtype=np.uint8).reshape(11, 3)

    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as receiver, \
         socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sender:
        receiver.bind(("127.0.0.1", 0))
        receiver.settimeout(1)

        def expect(frame):
            packet = receiver.recv(1024)
            flag, sequence, data_type, destination, offset, size = struct.unpack(
                "!BBBBLH", packet[:10]
            )
            assert (flag, data_type, destination, offset, size) == (0x41, 0x0B, 1, 0, 33)
            assert 1 <= sequence <= 15
            assert packet[10:] == frame.tobytes()

        for pixel, fixture in enumerate(fixtures):
            for last in (False, True):
                device = ddp_class()
                device.id = "spooboola"
                device.pixel_count = len(fixtures)
                device._frame_lock = threading.Lock()
                device._config = {"send_black_on_segment_release": True, "center_offset": 0}
                device._sock = sender
                device.destination, device.destination_port = receiver.getsockname()
                device.destination_id = 1
                device.frame_count = 0
                device.connection_warning = False
                virtuals = {}
                manager = SimpleNamespace(get=virtuals.get)
                events = SimpleNamespace(fire_event=lambda event: None)
                device._ledfx = SimpleNamespace(
                    config={"flush_on_deactivate": False}, virtuals=manager, events=events,
                )

                def deactivate_idle_device():
                    if not any(virtual.active for virtual in virtuals.values()):
                        device.deactivate()

                manager.check_and_deactivate_devices = deactivate_idle_device
                device._segments = []
                device.activate()
                expected = np.zeros_like(colors)
                for index, name in enumerate(fixtures):
                    if last and index != pixel:
                        continue
                    virtual = virtual_class()
                    virtual.id = name
                    virtual._active = True
                    virtual.refresh_rate = 30
                    virtual._devices = [device]
                    virtual._ledfx = device._ledfx
                    virtuals[name] = virtual
                    device._segments.append((name, index, index))

                for name, start, end in reversed(device._segments):
                    expected[start] = colors[start]
                    device.update_pixels(name, [(colors[start], start, end)])
                expect(expected)
                virtuals[fixture].deactivate()
                expected[pixel] = 0
                expect(expected)
                assert device.is_active() == (not last)
                if not last:
                    for _ in range(3):
                        name, start, end = device._segments[0]
                        expected[start] += 1
                        device.update_pixels(name, [(expected[start], start, end)])
                        expect(expected)
            print(f"PASS {fixture} (pixel {pixel}), with peers and as last active fixture")


if __name__ == "__main__":
    verify(Path(sys.argv[1]) / "ledfx")
