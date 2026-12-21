#!/usr/bin/env python3
"""ESP32 DDP integration checks. Run only on the SPOOBOOLA test fixture."""
import copy
import importlib.util
import json
from pathlib import Path
import socket
import struct
import sys
import time
import urllib.error
import urllib.parse
import urllib.request

sender = importlib.util.spec_from_file_location("ddp_send", Path(__file__).with_name("ddp-send.py"))
module = importlib.util.module_from_spec(sender)
sender.loader.exec_module(module)
HOST = sys.argv[1] if len(sys.argv) > 1 else "192.168.88.99"
BASE = "http://" + HOST + "/api/"
SETTINGS = ("enabled", "port", "pixels", "fps", "timeout", "fallback", "manual_override", "destination")


def api(path, data=None, reject=None):
    try:
        encoded = None if data is None else urllib.parse.urlencode(data).encode()
        with urllib.request.urlopen(BASE + path, encoded, timeout=5) as response:
            result = json.load(response)
        assert reject is None, (path, result)
        return result
    except urllib.error.HTTPError as error:
        assert reject == error.code, (error.code, error.read())
        return None


def save(c, reject=None):
    data = {k: c[k] for k in ("version", *SETTINGS)}
    for i, m in enumerate(c["maps"]):
        data[f"name{i}"] = m["name"]
        data[f"map{i}"] = ",".join(map(str, m["values"] + m["output"] + m["limit"] + m["gain"]))
    for i, m in enumerate(c["motors"]):
        data[f"motor{i}"] = ",".join(map(str, m))
    api("ddp", data, reject=reject)


def target():
    return api("state")["target"]


def wait_for(predicate, timeout=4):
    end = time.monotonic() + timeout
    result = None
    while time.monotonic() < end:
        result = target()
        if predicate(result):
            return result
        time.sleep(.04)
    raise AssertionError(result)


def run():
    initial = api("ddp")
    old = initial["config"]
    c = copy.deepcopy(old)
    c.update(enabled=1, timeout=1200, fps=30, fallback=0, manual_override=0)
    c["pixels"] = max(4, c["pixels"])
    c["maps"][2]["values"][0] = 0
    assert api("ddp")["fan"] == 6
    assert c["maps"][0]["output"][:3] == [4, 21, 20], c["maps"][0]
    dst = (HOST, c["port"])
    frame = bytes((32, 48, 64)) + bytes(c["pixels"] * 3 - 3)
    expected = (125, 188, 251)
    seq = 1

    def send(sock, frame=frame):
        nonlocal seq
        for packet in module.packets(frame, seq, c["destination"]):
            sock.sendto(packet, dst)
            seq = seq % 15 + 1

    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        try:
            api("all_off", {})
            api("ddp/action", {"action": "resume"})
            api("ddp/action", {"action": "clear_emergency"})
            bad = copy.deepcopy(c)
            bad["maps"][0]["output"][0] = 16
            save(bad, reject=400)
            bad["maps"][0]["output"][0] = 6
            save(bad, reject=400)
            save(c)
            time.sleep(.2)
            assert api("ddp")["config"] == c
            original = api("ddp")["status"]["errors"]
            sock.sendto(b"malformed", dst)
            sock.sendto(struct.pack("!BBBBIH", 0x40, 7, 11, c["destination"], 0, 2) + frame[:2], dst)
            time.sleep(.12)
            assert target()["active_mask"] == 64
            # Older LedFx uses a single sequence number for all segments of a frame.
            sock.sendto(struct.pack("!BBBBIH", 0x41, 7, 11, c["destination"], 2, len(frame)-2) +
                        frame[2:], dst)
            seq = 8
            wait_for(lambda s: tuple(s["duty"][i] for i in (4, 21, 20)) == expected)
            assert api("ddp")["status"]["errors"] == original+1
            api("channel", {"channel": 4, "duty": 1}, reject=503)
            api("channel", {"channel": 13, "duty": 30})
            wait_for(lambda s: s["duty"][13] == 30)
        finally:
            api("all_off", {})

        try:
            api("ddp/action", {"action": "resume"})
            # Begin a new configuration/stream epoch so a manual change can take over.
            c["manual_override"] = 1
            save(c)
            time.sleep(.2)
            send(sock)
            wait_for(lambda s: s["duty"][4] == expected[0])
            api("channel", {"channel": 4, "duty": 30})
            send(sock)
            wait_for(lambda s: s["duty"][4] == 30 and s["duty"][21] == expected[1])
            assert api("ddp")["status"]["overridden"] & (1 << 4)
            wait_for(lambda s: s["duty"][4] == 30 and s["duty"][21] == 0)

            send(sock)
            wait_for(lambda s: s["duty"][4] == expected[0])
            api("all_off", {})
            for _ in range(4):
                send(sock)
                time.sleep(.08)
            assert target()["active_mask"] == 64
            assert api("ddp")["status"]["released"]
            api("ddp/action", {"action": "resume"})
            send(sock)
            wait_for(lambda s: s["duty"][4] == expected[0])
            api("ddp/action", {"action": "emergency"})
            for _ in range(4):
                send(sock)
                time.sleep(.08)
            assert target()["active_mask"] == 64
            api("channel", {"channel": 4, "duty": 30}, reject=503)
            assert api("ddp")["status"]["emergency"]
            api("ddp/action", {"action": "clear_emergency"})
            send(sock)
            wait_for(lambda s: s["duty"][4] == expected[0])
            api("ddp/action", {"action": "release"})
            time.sleep(.18)
            send(sock)
            assert wait_for(lambda s: s["active_mask"] == 64)["duty"][6] == 1000
            api("ddp/action", {"action": "resume"})

            start_stats = api("ddp")["status"]
            start = time.monotonic()
            for i in range(500):
                send(sock, bytes((12 + i % 68, 0, 0)) + bytes(len(frame)-3))
                time.sleep(max(0, start + (i+1) / 100 - time.monotonic()))
            duration = time.monotonic() - start
            end = api("ddp")["status"]
            measured = (end["applied"] - start_stats["applied"]) / duration
            print(f"100 FPS offered; {(end['pushes'] - start_stats['pushes']) / duration:.1f} "
                  f"pushes/s, {measured:.1f} UART updates/s, "
                  f"{end['coalesced']-start_stats['coalesced']} coalesced.")
            assert 12 <= measured <= 32, measured
            wait_for(lambda s: s["active_mask"] == 64)
            print("Configuration round-trip, rejection, segmentation, arbitration, timeout, emergency, "
                  "fan and laser exclusions passed.")
        finally:
            api("ddp/action", {"action": "clear_emergency"})
            api("all_off", {})
            save(old)
            if not initial["status"]["released"]:
                api("ddp/action", {"action": "resume"})


if __name__ == "__main__":
    run()
