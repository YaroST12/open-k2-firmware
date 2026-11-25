# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Host tests for tools/k2sh.py: completion, help, argparse-exit safety, ';' splitting, watch, the CDC passthrough."""
import io
import sys
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))

import k2_remote  # noqa: E402
import k2sh  # noqa: E402


class FakePort:
    def __init__(self, reply=b""):
        self.sent, self.reply, self.closed = [], reply, False
        self.ack, self.raw = b"", 0

    def write(self, d):
        if d == b"term raw\r\n":          # the device: greeting, prompt, echo, then ok
            self.raw += 1
            self.ack = b"open-k2 shell, 'help' lists the commands\r\nk2> term raw\r\nok\r\n"
            return
        self.sent.append(d)

    def read(self, timeout):
        if self.ack:
            r, self.ack = self.ack, b""
            return r
        r, self.reply = self.reply, b""
        return r

    def close(self):
        self.closed = True


def make(remote=None, port=None, sleep=None):
    lines = []
    calls = []

    def fake_remote(argv):
        calls.append(list(argv))
        return 0

    port = port or FakePort()
    cdc = k2sh.CdcShell(opener=lambda path: port, ports=lambda: ["/dev/ttyACM9"], quiet_s=0.01, max_s=0.2)
    sh = k2sh.K2Shell(remote=remote or fake_remote, cdc=cdc, out=lines.append, sleep=sleep or (lambda s: None), clear="")
    return sh, lines, calls, port


class Splitting(unittest.TestCase):
    def test_semicolons_outside_quotes(self):
        self.assertEqual(k2sh.split_commands("state; pdos ;; !log on"), ["state", "pdos", "!log on"])
        self.assertEqual(k2sh.split_commands("a 'x;y'; b"), ["a 'x;y'", "b"])

    def test_each_part_runs(self):
        sh, _, calls, _ = make()
        sh.run_line("state; pdos")
        self.assertEqual(calls, [["state"], ["pdos"]])

    def test_exit_stops_the_rest(self):
        sh, _, calls, _ = make()
        sh.run_line("state; exit; pdos")
        self.assertEqual(calls, [["state"]])
        self.assertTrue(sh.done)


class Json(unittest.TestCase):
    def test_toggle_prefixes_json(self):
        sh, lines, calls, _ = make()
        sh.run_line(":json; state; :json; state")
        self.assertEqual(calls, [["--json", "state"], ["state"]])
        self.assertEqual(lines, ["json on", "json off"])


class ExitSafety(unittest.TestCase):
    def test_real_parser_errors_and_help_do_not_exit(self):
        sh, lines, _, _ = make(remote=k2_remote.main)
        err, out = io.StringIO(), io.StringIO()
        with redirect_stderr(err), redirect_stdout(out):
            self.assertEqual(sh.run_line("bogus-command"), 2)
            self.assertEqual(sh.run_line("press --help"), 0)
            self.assertEqual(sh.run_line("help press"), 0)
        self.assertIn("invalid choice", err.getvalue())
        self.assertIn("--long", out.getvalue())
        self.assertFalse(sh.done)

    def test_tool_exception_is_reported(self):
        def boom(argv):
            raise RuntimeError("bad frame")
        sh, lines, _, _ = make(remote=boom)
        self.assertEqual(sh.run_line("state"), 1)
        self.assertIn("RuntimeError: bad frame", lines[-1])

    def test_ctrl_c_cancels_one_command(self):
        def interrupt(argv):
            raise KeyboardInterrupt
        sh, lines, _, _ = make(remote=interrupt)
        self.assertEqual(sh.run_line("state"), 130)
        self.assertFalse(sh.done)


class Help(unittest.TestCase):
    def test_list_has_summaries(self):
        sh, lines, _, _ = make()
        sh.run_line("help")
        body = "\n".join(lines)
        self.assertRegex(body, r"\n  ping +firmware version")
        self.assertRegex(body, r"\n  state +page, power readings")

    def test_help_cmd_asks_the_parser(self):
        sh, _, calls, _ = make()
        sh.run_line("help pd")
        self.assertEqual(calls, [["pd", "--help"]])


class Completion(unittest.TestCase):
    def setUp(self):
        self.sh = make()[0]

    def c(self, line):
        text = "" if line.endswith(" ") else line.split()[-1].split(";")[-1]
        out, i = [], 0
        while (w := self.sh.complete(text, i, line=line)) is not None:
            out.append(w)
            i += 1
        return out

    def test_command_names(self):
        self.assertIn("ping", self.c("pi"))
        self.assertIn("watch", self.c("wa"))
        self.assertIn("pdos", self.c("state; pdo"))

    def test_subcommands_options_choices(self):
        self.assertIn("reset", self.c("pd re"))
        self.assertIn("--long", self.c("press --l"))
        self.assertIn("ok", self.c("press o"))
        self.assertNotIn("--long", self.c("press "))

    def test_after_help_and_watch(self):
        self.assertIn("ping", self.c("help pi"))
        self.assertIn("state", self.c("watch -n 1 sta"))

    def test_cdc_words(self):
        self.assertIn("!state", self.c("!sta"))
        self.assertIn("on", self.c("!log o"))
        self.assertIn("trace", self.c("sh tra"))


class Watch(unittest.TestCase):
    def test_parse(self):
        self.assertEqual(k2sh.parse_watch(["state"]), (2.0, ["state"]))
        self.assertEqual(k2sh.parse_watch(["-n", "0.5", "pd", "status"]), (0.5, ["pd", "status"]))
        for bad in ([], ["-n"], ["-n", "x", "state"], ["-n", "0", "state"], ["-n", "1"]):
            with self.assertRaises(ValueError):
                k2sh.parse_watch(bad)

    def test_repeats_until_ctrl_c(self):
        ticks = []

        def sleep(s):
            ticks.append(s)
            if len(ticks) == 3:
                raise KeyboardInterrupt
        sh, lines, calls, _ = make(sleep=sleep)
        self.assertEqual(sh.run_line("watch -n 0.5 state"), 0)
        self.assertEqual(calls, [["state"]] * 3)
        self.assertEqual(ticks, [0.5] * 3)
        self.assertFalse(sh.done)

    def test_bad_args_print_usage(self):
        sh, lines, calls, _ = make()
        self.assertEqual(sh.run_line("watch -n"), 2)
        self.assertEqual(calls, [])


class Cdc(unittest.TestCase):
    def test_raw_mode_once_and_greeting_swallowed(self):
        sh, lines, _, port = make()
        sh.run_line("!state; !diag")
        self.assertEqual(port.raw, 1)
        self.assertFalse(any("open-k2 shell" in l or "k2>" in l for l in lines))

    def test_line_sent_and_msg_decoded(self):
        # id 2 is a fixed entry of the append-only tools/logdb.json
        sh, lines, calls, port = make(port=FakePort(b"msg#2\r\nok\r\n"))
        sh.run_line("!state; sh diag")
        self.assertEqual(port.sent, [b"state\r", b"diag\r"])
        self.assertEqual(calls, [])
        self.assertEqual(lines[0], "[ADC] raw sweep failed\nok")

    def test_opened_once_and_warns_after_drive(self):
        opens = []
        port = FakePort()
        cdc = k2sh.CdcShell(opener=lambda p: opens.append(p) or port, ports=lambda: ["/dev/ttyACM9"], quiet_s=0.01, max_s=0.1)
        sh = k2sh.K2Shell(remote=lambda a: 0, cdc=cdc, out=lambda s: None)
        sh.run_line("!state; !dp hiz")
        self.assertEqual(opens, ["/dev/ttyACM9"])
        err = io.StringIO()
        with redirect_stderr(err):
            sh.close()
        self.assertTrue(port.closed)
        self.assertIn("5 V", err.getvalue())

    def test_no_port_is_an_error_not_an_exit(self):
        cdc = k2sh.CdcShell(ports=lambda: [])
        lines = []
        sh = k2sh.K2Shell(remote=lambda a: 0, cdc=cdc, out=lines.append)
        self.assertEqual(sh.run_line("!state"), 1)
        self.assertIn("ttyACM", lines[-1])


if __name__ == "__main__":
    unittest.main()
