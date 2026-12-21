#!/usr/bin/env python3
"""Interactive, bounded tests for physically verified non-optical outputs."""
import argparse
import csv
import fcntl
import json
import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
BASE = 0x20000000
ELIGIBLE = {"A": 0x97cf, "B": 0x01f8, "F": 0x0006}
HELP = """status
register PIN led|motor|fan COMPONENT EVIDENCE verified-active-high-non-optical
pulse PIN
pwm PIN PERCENT
off
observe PIN NOTE
export FILE.csv
quit
Quote multiword component names, evidence, and notes.
"""


def pin_code(pin):
    match = re.fullmatch(r"P([ABF])(\d{1,2})", pin.upper())
    if not match:
        raise ValueError("Use a pin name such as PA0")
    bank, number = match[1], int(match[2])
    if number >= 16 or not ELIGIBLE[bank] & (1 << number):
        raise ValueError("Pin is reserved or its factory output mode is uncharacterized")
    return "ABF".index(bank) * 16 + number


def openocd(args, script):
    result = subprocess.run(
        [args.openocd, "-f", ROOT / "ciu32l030.cfg", "-c", "init", "-c", script, "-c", "shutdown"],
        env=dict(os.environ, PROBE_HOST=args.host), capture_output=True, text=True, timeout=12,
    )
    if result.returncode:
        raise RuntimeError((result.stdout + result.stderr).strip())
    return result.stdout + result.stderr


def mailbox_status(args, request=""):
    output = openocd(args, f'''
        set words [read_memory {BASE:#x} 32 11]
        if {{[lindex $words 0] != 0x34414944 || ([lindex $words 1] != 1 && [lindex $words 1] != 2)}} {{
            error "Diagnostic mailbox not present"
        }}
        {request}
        echo "MAILBOX [read_memory {BASE:#x} 32 11]"
    ''')
    line = next((line for line in output.splitlines() if line.startswith("MAILBOX ")), "")
    fields = [int(field, 0) for field in line.split()[1:]]
    if len(fields) != 11:
        raise RuntimeError("OpenOCD did not return the diagnostic mailbox")
    return fields


def command(args, opcode, pin=0, duty=0):
    return mailbox_status(args, f'''
        set ack [lindex $words 4]
        set sequence [expr {{($ack + 1) & 0xffffffff}}]
        write_memory {BASE + 20:#x} 32 {{{opcode} {pin} {duty} 0x56455231}}
        write_memory {BASE + 12:#x} 32 [list $sequence]
        set attempts 0
        while {{[lindex [read_memory {BASE + 16:#x} 32 1] 0] != $sequence}} {{
            if {{[incr attempts] >= 30}} {{ error "No diagnostic acknowledgement" }}
            sleep 10
        }}
    ''')


def save(path, mapping):
    with tempfile.NamedTemporaryFile("w", dir=path.parent, delete=False) as stream:
        json.dump(mapping, stream, indent=2)
        stream.write("\n")
    os.replace(stream.name, path)


def export(path, mapping):
    with path.open("x", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(("pin", "role", "component", "polarity", "evidence", "observations"))
        for pin, entry in sorted(mapping.items()):
            writer.writerow((pin, entry["role"], entry["component"], "active-high",
                             entry["evidence"], " | ".join(entry["observations"])))


def interactive(args, path):
    mapping = json.loads(path.read_text()) if path.exists() else {}
    print(HELP)
    while True:
        try:
            words = shlex.split(input("diagnostic> "))
        except (EOFError, KeyboardInterrupt):
            print()
            return
        except ValueError as error:
            print(error)
            continue
        if not words:
            continue

        try:
            verb, *params = words
            if verb == "quit" and not params:
                return
            if verb == "help" and not params:
                print(HELP)
            elif verb == "status" and not params:
                value = mailbox_status(args)
                print(f"Version {value[1]}, heartbeat {value[2]}, ack {value[4]}, status {value[9]}")
            elif verb == "off" and not params:
                print(f"All off, status {command(args, 1)[9]}")
            elif verb == "register" and len(params) == 5:
                pin, role, component, evidence, confirmation = params
                pin_code(pin)
                if role not in ("led", "motor", "fan") or confirmation != "verified-active-high-non-optical":
                    raise ValueError("Register only a traced, confirmed active-high LED, motor, or fan")
                if not component.strip() or not evidence.strip():
                    raise ValueError("Component and physical verification evidence are required")
                pin = pin.upper()
                if pin in mapping:
                    raise ValueError("This pin is already recorded")
                mapping[pin] = dict(role=role, component=component, evidence=evidence, observations=[])
                save(path, mapping)
            elif verb in ("pulse", "pwm") and len(params) == (1 if verb == "pulse" else 2):
                pin = params[0].upper()
                channel = pin_code(pin)
                if pin not in mapping:
                    raise ValueError("Register this pin after physical verification before activating it")
                if verb == "pwm":
                    duty = int(params[1])
                    if mapping[pin]["role"] != "led" or channel >= 4 or not 1 <= duty <= 50:
                        raise ValueError("PWM supports verified LED outputs on PA0–PA3 at 1–50 percent")
                    result = command(args, 3, channel, duty)
                else:
                    if mapping[pin]["role"] == "led" and channel < 4:
                        result = command(args, 3, channel, 10)
                    elif mapping[pin]["role"] in ("motor", "fan"):
                        result = command(args, 2, channel, 100)
                    else:
                        raise ValueError("Use a traced motor/fan output or an LED on PA0–PA3")
                print(f"{pin} request status {result[9]}. Output expires after 500 ms.")
            elif verb == "observe" and len(params) == 2:
                pin, note = params[0].upper(), params[1]
                mapping[pin]["observations"].append(note)
                save(path, mapping)
            elif verb == "export" and len(params) == 1:
                export(Path(params[0]), mapping)
            else:
                print(HELP)
        except (ValueError, KeyError, OSError, RuntimeError, subprocess.SubprocessError) as error:
            print(error)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default="192.168.88.99")
    parser.add_argument("--openocd", default=os.environ.get("OPENOCD", "openocd"))
    parser.add_argument("--mapping", type=Path, default=ROOT / "diagnostic/observed-pin-map.json")
    args = parser.parse_args()
    os.umask(0o077)
    with (ROOT / "backups/.app-flash.lock").open("a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        try:
            interactive(args, args.mapping)
        finally:
            try:
                command(args, 1)
            except (RuntimeError, OSError, subprocess.SubprocessError):
                pass


if __name__ == "__main__":
    main()
