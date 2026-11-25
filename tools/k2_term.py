# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""The K2 debug shell's raw mode for host tools: after opening the CDC port, send `term raw` (no echo, prompt, redraw
or completion) and drain the greeting, the prompt and the reply. Older firmware answers "unknown command": harmless."""
import os
import select
import time

TERM_RAW = b"term raw\r\n"


def enter_raw(write, read, timeout=1.0, clock=time.monotonic):
    """write(bytes); read(timeout_s) -> bytes. True when the shell answered ok, False on err or timeout."""
    write(TERM_RAW)
    buf, end = b"", clock() + timeout
    while True:
        while b"\n" in buf:
            line, buf = buf.split(b"\n", 1)
            text = line.strip(b"\r ").decode("utf-8", "replace")
            if text == "ok":
                return True
            if text.startswith("err"):
                return False
        left = end - clock()
        if left <= 0:
            return False
        buf += read(min(left, 0.1))


def enter_raw_fd(fd, timeout=1.0):
    """enter_raw on a tty file descriptor (blocking or not)."""
    def read(t):
        if not select.select([fd], [], [], t)[0]:
            return b""
        try:
            return os.read(fd, 4096)
        except BlockingIOError:
            return b""

    def write(data):
        while data:
            try:
                data = data[os.write(fd, data):]
            except BlockingIOError:
                time.sleep(0.005)

    return enter_raw(write, read, timeout)
