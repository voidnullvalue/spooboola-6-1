#!/usr/bin/env python3
"""Send 8-bit RGB DDP frames to SPOOBOOLA or another DDP receiver."""
import argparse
import colorsys
import random
import socket
import struct
import time


def packets(frame, sequence=1, destination=1, chunk=1440):
    for offset in range(0, len(frame), chunk):
        payload = frame[offset:offset + chunk]
        push = offset + len(payload) == len(frame)
        yield struct.pack("!BBBBIH", 0x40 | push, sequence, 0x0b, destination,
                          offset, len(payload)) + payload
        sequence = sequence % 15 + 1


def rgb(text):
    try:
        value = bytes.fromhex(text.lstrip("#"))
    except ValueError as exc:
        raise argparse.ArgumentTypeError("Use a six-digit hex color") from exc
    if len(value) != 3:
        raise argparse.ArgumentTypeError("Use a six-digit hex color")
    return value


def make_frame(mode, count, color, pixel, step):
    if mode == "solid":
        return color * count
    frame = bytearray(count * 3)
    if mode in ("pixel", "chase"):
        i = pixel if mode == "pixel" else step % count
        frame[i * 3:i * 3 + 3] = color
    elif mode == "gradient":
        for i in range(count):
            channels = colorsys.hsv_to_rgb(i / count, 1, max(color) / 255)
            frame[i * 3:i * 3 + 3] = bytes(round(x * 255) for x in channels)
    else:
        for i in range(count * 3):
            frame[i] = random.randrange(max(color) + 1)
    return frame


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("host")
    parser.add_argument("--port", type=int, default=4048)
    parser.add_argument("--destination", type=int, default=1)
    parser.add_argument("--pixels", type=int, default=4)
    parser.add_argument("--fps", type=float, default=30)
    parser.add_argument("--seconds", type=float, default=3)
    parser.add_argument("--color", type=rgb, default=bytes((32, 0, 0)))
    parser.add_argument("--pixel", type=int, default=1, help="One-based pixel index")
    parser.add_argument("--chunk", type=int, default=1440)
    parser.add_argument("--mode", choices=("solid", "pixel", "gradient", "chase", "random"),
                        default="solid")
    args = parser.parse_args()
    if not (1 <= args.pixels <= 512 and 1 <= args.pixel <= args.pixels and
            1 <= args.chunk <= 1440 and 0 < args.fps <= 1000 and args.seconds > 0 and
            1 <= args.destination <= 245 and 1 <= args.port <= 65535):
        parser.error("Invalid pixel, timing, packet, port, or destination bounds")
    destination = (args.host, args.port)
    seq = 1
    start = time.monotonic()
    count = 0
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
        while time.monotonic() - start < args.seconds:
            frame = make_frame(args.mode, args.pixels, args.color, args.pixel - 1, count)
            for packet in packets(frame, seq, args.destination, args.chunk):
                sock.sendto(packet, destination)
                seq = seq % 15 + 1
            count += 1
            time.sleep(max(0, start + count / args.fps - time.monotonic()))
    elapsed = time.monotonic() - start
    print(f"Sent {count} frames in {elapsed:.2f} seconds ({count/elapsed:.1f} FPS)")


if __name__ == "__main__":
    main()
