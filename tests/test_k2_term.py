# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Host tests for tools/k2_term.py: `term raw` sent once, greeting/prompt/echo drained up to the reply."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))

import k2_term  # noqa: E402


class Script:
    def __init__(self, chunks):
        self.chunks, self.sent, self.t = list(chunks), [], 0.0

    def write(self, d):
        self.sent.append(d)

    def read(self, timeout):
        self.t += timeout
        return self.chunks.pop(0) if self.chunks else b""

    def clock(self):
        return self.t


class EnterRaw(unittest.TestCase):
    def test_new_firmware_ok(self):
        s = Script([b"open-k2 shell, 'help' lists the commands\r\nk2> ", b"term raw\r\n", b"ok\r\n", b"later"])
        self.assertTrue(k2_term.enter_raw(s.write, s.read, clock=s.clock))
        self.assertEqual(s.sent, [b"term raw\r\n"])
        self.assertEqual(s.chunks, [b"later"])           # nothing read past the reply

    def test_old_firmware_unknown_command(self):
        s = Script([b"open-k2 shell, 'help' lists the commands\r\n", b"err: unknown command (help)\r\n"])
        self.assertFalse(k2_term.enter_raw(s.write, s.read, clock=s.clock))

    def test_silence_times_out(self):
        s = Script([])
        self.assertFalse(k2_term.enter_raw(s.write, s.read, timeout=0.5, clock=s.clock))



if __name__ == "__main__":
    unittest.main()
