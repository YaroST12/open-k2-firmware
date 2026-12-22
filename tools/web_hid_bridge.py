#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Yaraslau Furman
"""One K2's HID reports over stdin and stdout, for tools/web_hw_run.mjs: holds that K2's lock while it runs.

    python3 tools/web_hid_bridge.py --k2 <port path>

Prints "ready <product>" once the K2 is open, then one line of hex for each 64-byte input report; each line of hex on stdin
is one 64-byte output report. Refuses a K2 that another program has open: a browser does not take the lock. Ends when stdin closes or the K2 goes away. --socket PATH stands in for the hidraw node (tests).
"""
import argparse
import os
import select
import socket
import sys

import k2_lock
import k2_select

FRAME = 64


def pump(fd, inp, out):
    """Moves reports until stdin ends (0) or the device is gone (1)."""
    text, data = b"", b""
    while True:
        ready, _, _ = select.select([fd, inp], [], [])
        if fd in ready:
            try:
                got = os.read(fd, FRAME)
            except OSError:
                got = b""
            if not got:
                return 1
            data += got          # a hidraw read is one report; a socket may cut or join them
            lines = b""
            while len(data) >= FRAME:
                lines += data[:FRAME].hex().encode() + b"\n"
                data = data[FRAME:]
            if lines:
                out.write(lines)
                out.flush()
        if inp in ready:
            got = os.read(inp, 65536)
            if not got:
                return 0
            *lines, text = (text + got).split(b"\n")
            for line in lines:
                frame = bytes.fromhex(line.decode())
                if len(frame) != FRAME:
                    raise SystemExit(f"a frame has {FRAME} bytes, not {len(frame)}")
                try:
                    os.write(fd, b"\0" + frame)      # report ID 0
                except OSError:
                    return 1


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    k2_select.add_argument(ap)
    ap.add_argument("--wait", type=float, default=10.0, help="seconds to wait for the K2's lock")
    ap.add_argument("--socket", help=argparse.SUPPRESS)
    a = ap.parse_args(argv)
    if a.k2 is None:
        ap.error("--k2 is needed")
    failed = k2_select.apply_cli(a, "web_hid_bridge")
    if failed:
        return failed
    port = k2_select.current()
    try:
        with k2_lock.hold(a.wait):
            if a.socket:
                s = socket.socket(socket.AF_UNIX)
                s.connect(a.socket)
                fd, product = s.fileno(), "Open-K2 test"
            else:
                k2 = k2_select.find(port)
                if k2["mode"] != "app" or not k2["hidraw"]:
                    print(f"the K2 on {port} is not running the app: {k2_select.describe(k2)}", file=sys.stderr)
                    return 2
                others = k2_select.holders(k2)
                if others:
                    print(f"{', '.join(others)} has the K2 on {port} open. Close it (a browser: disconnect the K2 or close its tab)", file=sys.stderr)
                    return 2
                fd, product = os.open(k2["hidraw"][0], os.O_RDWR), k2["product"]
            sys.stdout.write(f"ready {product}\n")
            sys.stdout.flush()
            return pump(fd, sys.stdin.fileno(), sys.stdout.buffer)
    except (k2_lock.DeviceLockTimeout, OSError) as e:
        print(f"web_hid_bridge: {e}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
