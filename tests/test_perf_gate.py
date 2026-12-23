# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""perf_gate's serial read (tools/perf_gate.py): a port that vanishes ends the run with an error (no device needed)."""
import os
import signal
import socket
import sys
import types
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))

import perf_gate as pg  # noqa: E402

TERMIOS = types.SimpleNamespace(tcgetattr=lambda fd: [0] * 7, tcsetattr=lambda *a: None, CLOCAL=0, CREAD=0, TCSANOW=0,
                                error=type("error", (Exception,), {}))


class VanishedPort(unittest.TestCase):
    def setUp(self):
        def late(*_):
            raise AssertionError("run_selftest still reads a port that hung up")
        self.addCleanup(signal.signal, signal.SIGALRM, signal.signal(signal.SIGALRM, late))
        self.addCleanup(signal.alarm, 0)
        signal.alarm(10)

    def run_on(self, sock):
        with mock.patch.object(pg.os, "open", return_value=os.dup(sock.fileno())), \
                mock.patch.dict(sys.modules, {"termios": TERMIOS}), mock.patch.object(pg.time, "sleep"):
            return pg.run_selftest("/dev/ttyGONE", timeout=1)

    def test_a_hung_up_port_is_an_error_not_an_endless_read(self):
        ours, theirs = socket.socketpair()
        with ours:
            theirs.close()   # the fd stays readable and reads nothing, as a tty whose device left
            with self.assertRaisesRegex(pg.PerfError, "vanished"):
                self.run_on(ours)

    def test_a_port_that_answers_returns_the_text(self):
        ours, theirs = socket.socketpair()
        with ours, theirs, mock.patch.object(pg, "finished", lambda text: "DONE" in text):
            real_write = os.write

            def answer(fd, data):
                n = real_write(fd, data)
                theirs.sendall(b"selftest DONE\r\n")
                return n
            with mock.patch.object(pg.os, "write", answer):
                self.assertIn("DONE", self.run_on(ours))


if __name__ == "__main__":
    unittest.main()
