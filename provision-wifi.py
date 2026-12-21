#!/usr/bin/env python3
"""Configure a probe from its USB console and print its station address."""
import getpass
import re
import sys
import time

import serial

port, ssid = sys.argv[1:]
password = getpass.getpass("Wi-Fi passphrase: ")


def console_arg(value):
    if any(ord(character) < 32 for character in value):
        raise ValueError("Console arguments cannot contain control characters")
    return '"' + value.replace("\\", "\\\\").replace('"', '\\"') + '"'


with serial.Serial(port, 115200, timeout=1) as usb:
    usb.reset_input_buffer()
    usb.write(f'\rwifi {console_arg(ssid)} {console_arg(password)} wpa2\r'.encode())
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        line = usb.readline().decode(errors="replace")
        if "WiFi credentials saved successfully." in line:
            usb.write(b"reboot\r")
            break
    else:
        raise SystemExit("USB console did not confirm that credentials were saved")

time.sleep(2)
deadline = time.monotonic() + 40
while time.monotonic() < deadline:
    try:
        with serial.Serial(port, 115200, timeout=1) as usb:
            usb.write(b"\rstatus\r")
            line = usb.read(4096).decode(errors="replace")
    except (OSError, serial.SerialException):
        time.sleep(1)
        continue
    address = re.search(r"IP address: ((?:\d{1,3}\.){3}\d{1,3})", line)
    if address:
        print(address.group(1))
        break
else:
    raise SystemExit("USB console did not report a station IPv4 address")
