# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Host tests for tools/k2sh.py: completion, help, argparse-exit safety, ';' splitting, watch, the host shell words, the lab CDC
passthrough."""
import io
import sys
import unittest
from types import SimpleNamespace
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))

import k2_remote  # noqa: E402
import k2sh  # noqa: E402


class FakePort:
    def __init__(self, reply=b""):
        self.sent, self.reply, self.closed = [], reply, False

    def write(self, d):
        self.sent.append(d)

    def read(self, timeout):
        r, self.reply = self.reply, b""
        return r

    def close(self):
        self.closed = True


class FakeLink:
    """RemoteLink over canned replies: {cmd: [(status, payload), ...]} answered in order; every request recorded."""
    def __init__(self, replies, sent):
        self.replies, self.sent = replies, sent
        self.transport = self

    def call(self, cmd, payload=b""):
        self.sent.append((cmd, bytes(payload)))
        status, rsp = self.replies[cmd].pop(0)
        if status:
            raise k2_remote.RemoteError(status, cmd, rsp)
        return SimpleNamespace(payload=rsp)

    def close(self):
        pass


def make(remote=None, port=None, sleep=None, replies=None):
    lines = []
    calls = []

    def fake_remote(argv):
        calls.append(list(argv))
        return 0

    port = port or FakePort()
    sent = []
    words = k2sh.HostWords(opener=lambda: FakeLink(replies if replies is not None else {}, sent))
    words.sent = sent
    cdc = k2sh.CdcShell(opener=lambda path: port, ports=lambda: ["/dev/ttyACM9"], quiet_s=0.01, max_s=0.2)
    sh = k2sh.K2Shell(remote=remote or fake_remote, cdc=cdc, out=lines.append, sleep=sleep or (lambda s: None), clear="",
                      words=words)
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
    def test_lab_line_sent_and_msg_decoded(self):
        # id 2 is a fixed entry of the append-only tools/logdb.json
        sh, lines, calls, port = make(port=FakePort(b"msg#2\r\nok\r\n"))
        sh.run_line("!accp read 0x80")
        self.assertEqual(port.sent, [b"accp read 0x80\r"])
        self.assertEqual(calls, [])
        self.assertEqual(lines[0], "[ADC] raw sweep failed\nok")

    def test_silent_lab_line_names_the_build(self):
        sh, lines, _, port = make()
        self.assertEqual(sh.run_line("sh dp hiz"), 0)
        self.assertEqual(lines, [k2sh.k2sh_words.LAB_HINT])

    def test_log_port_greeting_names_the_build(self):
        sh, lines, _, port = make(port=FakePort(b"open-k2 log port (commands: tools/k2sh.py)\r\n"))
        self.assertEqual(sh.run_line("sh accp read 0x80"), 0)
        self.assertEqual(lines, ["open-k2 log port (commands: tools/k2sh.py)", k2sh.k2sh_words.LAB_HINT])

    def test_opened_once_and_warns_after_drive(self):
        opens = []
        port = FakePort()
        cdc = k2sh.CdcShell(opener=lambda p: opens.append(p) or port, ports=lambda: ["/dev/ttyACM9"], quiet_s=0.01, max_s=0.1)
        sh = k2sh.K2Shell(remote=lambda a: 0, cdc=cdc, out=lambda s: None, words=k2sh.HostWords(opener=None))
        sh.run_line("!sniff on; !dp hiz")
        self.assertEqual(opens, ["/dev/ttyACM9"])
        err = io.StringIO()
        with redirect_stderr(err):
            sh.close()
        self.assertTrue(port.closed)
        self.assertIn("5 V", err.getvalue())

    def test_no_port_is_an_error_not_an_exit(self):
        cdc = k2sh.CdcShell(ports=lambda: [])
        lines = []
        sh = k2sh.K2Shell(remote=lambda a: 0, cdc=cdc, out=lines.append, words=k2sh.HostWords(opener=None))
        self.assertEqual(sh.run_line("!log on"), 1)
        self.assertIn("ttyACM", lines[-1])


class HostWords(unittest.TestCase):
    """The shipping words run over remote ids (the fixture proves the text; this proves the k2sh plumbing)."""

    def test_word_over_the_remote_and_parse_errors_local(self):
        import json
        fx = json.loads((Path(__file__).resolve().parent / "fixtures/shell_words.json").read_text())
        case = next(c for c in fx["words"] if c["action"] == "mem;")
        replies = {}
        for cmd, _req, status, rsp in case["calls"]:
            replies.setdefault(cmd, []).append((status, bytes.fromhex(rsp)))
        sh, lines, calls, port = make(replies=replies)
        self.assertEqual(sh.run_line("!mem"), 0)
        self.assertEqual(lines, [case["out"].replace("\r\n", "\n").rstrip("\n")])
        self.assertEqual(port.sent, [])
        self.assertEqual(sh.run_line("sh fc trigger"), 1)
        self.assertTrue(lines[-1].startswith("err"))

    def test_lease_keepalive_and_stop_on_close(self):
        sh, lines, _, _ = make(replies={k2_remote.CMD_LEASE: [(0, bytes([1, 20, 0, 30, 0, 0])), (0, bytes(6))],
                                        k2_remote.CMD_STOP: [(0, bytes(6))]})
        sh.words.armed = True                       # as after "fc trigger qc2 9000 confirm"
        sh.words.keepalive()
        self.assertTrue(sh.words.armed)
        sh.words.keepalive()                        # the firmware cleared it (5 V verified)
        self.assertFalse(sh.words.armed)
        sh.words.armed = True
        err = io.StringIO()
        with redirect_stderr(err):
            sh.close()
        self.assertEqual([c for c, _ in sh.words.sent], [k2_remote.CMD_LEASE, k2_remote.CMD_LEASE, k2_remote.CMD_STOP])
        self.assertIn("stop sent", err.getvalue())

    def test_greeting_matches_the_firmware(self):
        src = (Path(__file__).resolve().parent.parent / "src/core/shell_hw_hot.cpp").read_text()
        self.assertIn('put("' + k2sh.LOG_PORT_GREETING, src)

    def test_exit_cancels_a_twin_run_it_started(self):
        import json
        fx = json.loads((Path(__file__).resolve().parent / "fixtures/shell_words.json").read_text())
        run = next(c for c in fx["words"] if c["action"].startswith("twin2,") and "started" in c["out"])
        cancel = next(c for c in fx["words"] if c["action"].startswith("twin8,"))
        replies = {}
        for case in (run, cancel):
            for cmd, _req, status, rsp in case["calls"]:
                replies.setdefault(cmd, []).append((status, bytes.fromhex(rsp)))
        replies.setdefault(k2_remote.CMD_STOP, []).append((0, bytes(6)))
        sh, lines, _, _ = make(replies=replies)
        sh.words.run("", run["action"])
        self.assertTrue(sh.words.twin_started and sh.words.armed)
        with redirect_stderr(io.StringIO()):
            sh.close()
        self.assertEqual(sh.words.sent[-1][0], k2_remote.CMD_STOP)
        self.assertFalse(sh.words.twin_started)

    def test_log_on_opens_the_cdc_port_first(self):
        sh, lines, _, port = make(port=FakePort(b"msg#2\r\n"), replies={k2_remote.CMD_CDC_STREAM: [(0, bytes([0, 0, 1, 1]))]})
        self.assertEqual(sh.run_line("!log on"), 0)
        self.assertEqual(lines, ["ok", "[ADC] raw sweep failed"])


if __name__ == "__main__":
    unittest.main()
