# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""tools/k2_web_relay.py over tools/k2_fake_wire.py: frames both ways, a k2_remote command over the held link (its answers
routed to it, the page's frames held meanwhile, a change event to the page), and the POST guards. No K2, no hid."""
import fcntl
import json
import os
import signal
import subprocess
import sys
import tempfile
import threading
import unittest
import urllib.error
import urllib.request
from http.server import ThreadingHTTPServer
from pathlib import Path

os.environ.setdefault("K2_DEVICE", "any")   # the tools must not scan the real USB bus (tools/k2_select.py)
sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import k2_fake_wire  # noqa: E402
import k2_web_relay  # noqa: E402


def req(cmd, seq, payload=b""):
    return (bytes([0xA5, 0x4B, cmd, seq, len(payload)]) + bytes(payload)).ljust(64, b"\0")


class RelayTest(unittest.TestCase):
    def setUp(self):
        self.dev = k2_fake_wire.FakeK2()
        self.relay = k2_web_relay.Relay(self.dev, "fake")
        self.pump = threading.Thread(target=self.relay.pump, daemon=True)
        self.pump.start()

    def tearDown(self):
        self.relay.stop = True
        self.pump.join(2)

    def frames(self, after, want):
        out, nxt = [], after
        while len(out) < want:
            r = self.relay.recv(nxt, wait_s=2.0)
            self.assertTrue(r["frames"], f"only {len(out)} of {want} frames")
            out += [bytes.fromhex(h) for h in r["frames"]]
            nxt = r["next"]
        return out, nxt

    def test_page_frames_and_counts(self):
        self.relay.send(req(0x01, 9))
        self.relay.send(req(0x62, 10, b"\x00"))
        (ping, lst), nxt = self.frames(0, 2)
        self.assertEqual((ping[2], ping[3], ping[4]), (0x01, 9, 0))
        self.assertEqual(lst[6:9], bytes([0, 1, 1]))
        self.assertEqual(self.relay.snapshot()["requests"], {"01:--": 1, "62:00": 1})
        self.relay.send(req(0x62, 11, b"\x00\x1b\x01"))   # the second page of a long list: the same read
        self.relay.send(req(0x62, 12, b"\x00\x00\x01"))   # a new read
        self.assertEqual(self.relay.snapshot()["list_reads"], 2)
        self.assertIsNone(self.relay.page_out, "the page's request was answered")
        with self.assertRaises(ValueError):
            self.relay.send(b"\x00" * 64)

    def test_command_answers_go_to_it_and_the_event_to_the_page(self):
        self.relay.send(req(0x10, 3, b"\x01"))    # the page arms the events
        self.frames(0, 1)
        r = self.relay.command(["cards", "rename", "1", "Desk A"])
        self.assertEqual(r["rc"], 0, r)
        self.assertEqual(r["result"]["card"]["name"], "Desk A")
        self.assertEqual(self.dev.name(), "Desk A")
        out, _ = self.frames(1, 1)
        self.assertEqual(out[0][:4], bytes([0xA8, 0x4B, 1, 1]), "only the change event reaches the page")
        self.assertEqual(out[0][6], 1, "the cards bit")
        s = self.relay.snapshot()
        self.assertEqual(s["requests"], {"10:01": 1}, "the command's frames are not the page's")
        self.assertEqual(s["events"], 1)
        self.assertGreater(s["injected"], 1)

    def test_a_streamed_reply_goes_to_the_command_with_its_data_frames(self):
        # ripple: the answer to 0x22 names the capture, its samples follow as 0x8B frames under the same sequence number
        real = self.dev._answer

        def answer(cmd, seq, p):
            if cmd != 0x22:
                return real(cmd, seq, p)
            info = bytes([0]) + (933).to_bytes(4, "little") + b"".join(v.to_bytes(2, "little") for v in (512, 2040, 2060, 2050))
            out = [k2_fake_wire.response(0x22, seq, 0, info)]
            for off in range(0, 512, 27):
                data = b"".join((2050).to_bytes(2, "little") for _ in range(min(27, 512 - off)))
                out.append(k2_fake_wire.response(0x8B, seq, 0, off.to_bytes(2, "little") + data))
            return out

        self.dev._answer = answer
        r = self.relay.command(["--timeout", "0.3", "ripple", "--code", "0"])
        self.assertEqual(r["rc"], 0, r)
        self.assertEqual(len(r["result"]["samples"]), 512)
        self.assertEqual(self.relay.recv(0, wait_s=0.1)["frames"], [], "none of it reaches the page")

    def test_a_refused_command_is_an_answer_not_a_dead_request(self):
        # k2_remote refuses with SystemExit (a missing --confirm, the power guard's "a fuse is tripped"): the caller gets rc 1
        r = self.relay.command(["pd-stress", "start"])
        self.assertEqual(r["rc"], 1, r)
        self.assertIn("--confirm", r["error"])

    def test_page_frames_wait_for_a_command(self):
        self.relay.inj = {"cmd": None, "seq": None, "q": None}
        self.relay.send(req(0x01, 4))
        for _ in range(50):
            if self.relay.held:
                break
            threading.Event().wait(0.01)
        self.assertEqual(len(self.relay.held), 1, "held while the command runs")
        self.relay.inj = None
        held, self.relay.held = self.relay.held, []
        for f in held:
            self.relay.wq.put((f, True))
        (ping,), _ = self.frames(0, 1)
        self.assertEqual(ping[3], 4)

    def test_commands_refused(self):
        self.assertEqual(self.relay.command(["reboot"])["rc"], 2)
        self.assertEqual(self.relay.command(["no-such-command"])["rc"], 2)

    def test_http_guards(self):
        port = [0]
        srv = ThreadingHTTPServer(("127.0.0.1", 0), k2_web_relay.make_handler(self.relay, k2_web_relay.ROOT / "tools/web/k2.html", port))
        port[0] = srv.server_address[1]
        threading.Thread(target=srv.serve_forever, daemon=True).start()
        base = f"http://127.0.0.1:{port[0]}"
        try:
            def post(path, headers, body=b""):
                rq = urllib.request.Request(base + path, data=body, headers=headers, method="POST")
                try:
                    with urllib.request.urlopen(rq) as r:
                        return r.status, json.loads(r.read())
                except urllib.error.HTTPError as e:
                    return e.code, None
            hexf = req(0x01, 1).hex()
            self.assertEqual(post("/relay/send?hex=" + hexf, {})[0], 403, "no X-K2 header")
            self.assertEqual(post("/relay/send?hex=" + hexf, {"X-K2": "1", "Origin": "http://evil.example"})[0], 403)
            self.assertEqual(post("/relay/send?hex=" + hexf, {"X-K2": "1", "Origin": base})[0], 200)
            code, body = post("/relay/cmd", {"X-K2": "1"}, json.dumps({"argv": ["cards", "show", "1"]}).encode())
            self.assertEqual((code, body["rc"]), (200, 0))
            with self.assertRaises(urllib.error.HTTPError) as e:
                urllib.request.urlopen(base + "/api/ping")
            self.assertEqual(e.exception.code, 404, "the page must not take the K2-served HTTP path")
            with urllib.request.urlopen(base + "/") as r:
                self.assertIn(b'<script id="k2proto">', r.read())
        finally:
            srv.shutdown()
            srv.server_close()


# The real-device branch with the device swapped for the fake (k2_remote.open_transport patched): the lock is held while the relay
# runs and free once it ends on SIGTERM.
RUN_PATCHED = """
import sys
sys.path.insert(0, sys.argv[1])
import k2_fake_wire, k2_remote, k2_web_relay
k2_remote.open_transport = lambda path=None, wait_sec=0.0: k2_fake_wire.FakeK2()
sys.exit(k2_web_relay.main(["--port", "0"]))
"""


class RelayLockTest(unittest.TestCase):
    def lock_free(self, path):
        fd = os.open(path, os.O_RDWR)
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
            fcntl.flock(fd, fcntl.LOCK_UN)
            return True
        except OSError:
            return False
        finally:
            os.close(fd)

    def test_lock_held_for_the_session_and_freed_on_sigterm(self):
        tools = str(Path(__file__).resolve().parent.parent / "tools")
        with tempfile.TemporaryDirectory() as d:
            lock = os.path.join(d, "k2.lock")
            env = dict(os.environ, K2_LOCK_FILE=lock, K2_LOCK_WAIT="2")
            env.pop("K2_LOCK_OWNER_PID", None)
            p = subprocess.Popen([sys.executable, "-c", RUN_PATCHED, tools], env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            try:
                line = p.stdout.readline()
                self.assertIn("http://127.0.0.1:", line, p.stderr.read() if p.poll() is not None else line)
                self.assertFalse(self.lock_free(lock), "the relay holds the K2 lock")
                with open(lock) as f:
                    self.assertEqual(f.readline().strip(), str(p.pid), "the lock file names the relay")
                p.send_signal(signal.SIGTERM)
                self.assertEqual(p.wait(10), 0)
                self.assertTrue(self.lock_free(lock), "released on exit")
            finally:
                if p.poll() is None:
                    p.kill()
                    p.wait()
                p.stdout.close()
                p.stderr.close()


if __name__ == "__main__":
    unittest.main()
