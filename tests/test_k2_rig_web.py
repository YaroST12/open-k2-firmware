#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The web view of tools/k2_rig.py without a K2: view.html, the local server and a live run."""
import base64
import gzip
import contextlib
import getpass
import http.client
import io
import json
import os
import re
import socket
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
sys.path.insert(0, str(ROOT / "tests"))
import k2_rig as rig  # noqa: E402
import k2_rig_web as web  # noqa: E402
from test_k2_rig import FakeEnv, row  # noqa: E402


def block(html, ident):
    return re.search(r'<script type="[^"]+" id="%s">(.*?)</script>' % ident, html, re.S).group(1)


def get(port, path="/", method="GET", host=None):
    """-> (status, body)"""
    c = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
    try:
        c.request(method, path, headers={"Host": host} if host else {})
        r = c.getresponse()
        return r.status, r.read()
    finally:
        c.close()


def free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class Base(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.out = Path(self.tmp.name) / "out"
        self.env = FakeEnv()
        self.said = []
        self.env.say = self.said.append

    def tearDown(self):
        self.tmp.cleanup()

    def go(self, *extra):
        return rig.main(["run", "ask", "--a", "1-1", "--b", "1-2", "--out", str(self.out), *extra], env=self.env)

    def view(self):
        self.assertEqual(rig.main(["view", str(self.out)], env=self.env), 0)
        return (self.out / "view.html").read_text()


class View(Base):
    def test_one_file_with_the_run_inside(self):
        self.assertEqual(self.go(), 0)
        html = self.view()
        self.assertIn(str(self.out / "view.html"), self.said)
        data = json.loads(block(html, "rig-json"))
        self.assertEqual((data["status"], sorted(data["units"])), ("ok", ["A", "B"]))
        rows = [json.loads(x) for x in block(html, "rig-jsonl").splitlines()]
        self.assertTrue({"power", "step", "trace"} <= {r["kind"] for r in rows})
        for left in ("/*K2KIT_CSS*/", "/*RIG_JS*/", "__RIG_JSON__", "__RIG_JSONL__"):
            self.assertNotIn(left, html)

    def test_a_long_run_is_packed_whole(self):
        rows = [{"kind": "log", "t": i, "text": f"line {i} <b>"} for i in range(web.PACK_OVER // 30)]
        self.out.mkdir(parents=True)
        html = web.write_view(self.out, {"scenario": "x"}, rows).read_text()
        self.assertEqual(json.loads(block(html, "rig-json")), {"scenario": "x"})
        packed = block(html, "rig-jsonl").strip()
        self.assertTrue(packed.startswith("gz:"))
        text = gzip.decompress(base64.b64decode(packed[3:])).decode()
        self.assertEqual([json.loads(x) for x in text.splitlines()], rows)
        self.assertLess(len(packed), len(text) / 4)

    def test_it_asks_the_network_for_nothing(self):
        self.go()
        html = self.view().replace("http://www.w3.org/2000/svg", "")
        self.assertNotRegex(html, r"https?://|@import|<script[^>]+src=|url\((?![\"']?(#|data:))")
        self.assertNotRegex(html, r"<(link|img|iframe)[^>]+(href|src)=\"(?!data:)")
        self.assertIn("default-src 'none'", html)

    def test_no_path_host_or_user_name(self):
        self.go()
        home, host, user = str(Path.home()), socket.gethostname(), getpass.getuser()
        secret = f"{self.out}/A/x {ROOT}/tools {home}/key /home/someoneelse/f /Users/other/f on {host} by {user}"
        run = json.loads((self.out / "run.json").read_text())
        run["notes"].append(secret)
        run["units"]["A"]["charger"] = secret
        (self.out / "run.json").write_text(json.dumps(run))
        with (self.out / "A" / "log.jsonl").open("a") as f:
            f.write(json.dumps(row("log", self.env.ms(), self.env.t, text=secret)) + "\n")
        html = self.view()
        data, rows = block(html, "rig-json"), block(html, "rig-jsonl")
        self.assertIn("<run>/A/x <repo>/tools", json.loads(data)["notes"][-1])
        logged = [r for r in map(json.loads, rows.splitlines()) if r["kind"] == "log"]
        self.assertIn("<run>/A/x <repo>/tools", logged[-1]["text"])
        forbidden = [str(self.out), str(ROOT), home, "someoneelse", "/Users/other"]
        for text in forbidden:
            self.assertNotIn(text, html)
        for name in (host, user):   # a short name can be a word of the page itself: the data blocks only
            if len(name) >= 3:
                self.assertNotRegex(data + rows, r"(?<![\w-])%s(?![\w-])" % re.escape(name))

    def test_device_text_stays_data(self):
        self.go()
        evil = "</script><script>alert(1)</script><!-- __RIG_JSONL__ /*RIG_JS*/"
        run = json.loads((self.out / "run.json").read_text())
        run["units"]["A"]["charger"] = evil
        (self.out / "run.json").write_text(json.dumps(run))
        clean = web.page()
        html = self.view()
        for tag in ("<script", "</script>", "<!--"):
            self.assertEqual(html.count(tag), clean.count(tag), tag)
        self.assertEqual(json.loads(block(html, "rig-json"))["units"]["A"]["charger"], evil)

    def test_no_run_to_view(self):
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(rig.main(["view", str(self.out)], env=self.env), 2)


class Serving(unittest.TestCase):
    def setUp(self):
        self.server = web.Server(0)
        self.addCleanup(self.server.close)

    def test_loopback_only(self):
        self.assertEqual(self.server.httpd.server_address[0], "127.0.0.1")
        self.assertEqual(self.server.url, f"http://127.0.0.1:{self.server.port}/")
        self.assertEqual(get(self.server.port, host=f"localhost:{self.server.port}")[0], 200)
        for host in ("evil.example", f"evil.example:{self.server.port}", "127.0.0.1"):
            self.assertEqual(get(self.server.port, "/data.json", host=host)[0], 403, host)

    def test_read_only(self):
        for method in ("POST", "PUT", "PATCH", "DELETE", "OPTIONS", "HEAD"):
            self.assertEqual(get(self.server.port, "/data.json", method)[0], 405, method)
        for path in ("/x", "/rig.html", "/../k2_rig.py", "/data.json/.."):
            self.assertEqual(get(self.server.port, path)[0], 404, path)

    def test_data_once_per_revision(self):
        status, html = get(self.server.port)
        self.assertEqual((status, block(html.decode(), "rig-json")), (200, ""))
        self.assertEqual(get(self.server.port, "/data.json?rev=0")[0], 204)   # nothing published yet
        self.server.publish('{"a": 1}', "")
        status, body = get(self.server.port, "/data.json?rev=0")
        self.assertEqual((status, json.loads(body)), (200, {"rev": 1, "done": False, "json": '{"a": 1}', "jsonl": ""}))
        self.assertEqual(get(self.server.port, "/data.json?rev=1")[0], 204)

    def test_drain_waits_for_an_open_page_and_no_other(self):
        t0 = time.monotonic()
        self.server.drain()
        self.assertLess(time.monotonic() - t0, 2.5)   # nobody polls (a wait takes 3 s or more)
        get(self.server.port, "/data.json?rev=0")
        self.server.publish("{}", "", done=True)
        page = threading.Timer(0.3, get, (self.server.port, "/data.json?rev=0"))
        page.start()
        t0 = time.monotonic()
        self.server.drain()
        page.join()
        self.assertGreater(self.server.sent_final, 0)
        self.assertTrue(1.2 < time.monotonic() - t0 < 3.0)


class LiveRun(Base):
    def setUp(self):
        super().setUp()
        self.live = None
        start = web.Live.start

        def keep(live):
            self.live = live
            start(live)
        web.Live.start = keep
        self.addCleanup(setattr, web.Live, "start", start)

    def url(self):
        return next(s for s in self.said if s.startswith("web view: ")).split(": ", 1)[1]

    def port(self):
        return int(self.url().rstrip("/").rsplit(":", 1)[1])

    def test_served_while_it_runs_and_written_at_the_end(self):
        seen = []

        def look(_port, _pos):
            self.live.cycle()
            status, body = get(self.port(), "/data.json?rev=0")
            seen.append((status, json.loads(body)))
        self.env.on_request = look
        self.assertEqual(self.go("--web"), 0)
        status, got = seen[0]
        data = json.loads(got["json"])
        self.assertEqual((status, got["done"], data["status"], sorted(data["units"])), (200, False, "running", ["A", "B"]))
        self.assertNotIn(str(self.out), got["json"] + got["jsonl"])
        self.assertIn('"kind": "power"', got["jsonl"])
        self.assertFalse(self.live.thread.is_alive())
        html = (self.out / "view.html").read_text()
        self.assertEqual(json.loads(block(html, "rig-json"))["status"], "ok")
        self.assertIn(f"view: {self.out / 'view.html'}", self.said)
        with self.assertRaises(OSError):
            get(self.port())

    def test_a_broken_rebuild_does_not_end_the_run(self):
        def broken(run):
            raise ValueError("boom")

        def look(_port, _pos):
            self.live.build = broken
            self.live.stamp = None
            self.live.cycle()
            self.live.stamp = None
            self.live.cycle()
        self.env.on_request = look
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            self.assertEqual(self.go("--web"), 0)
        self.assertEqual(err.getvalue().count("web view not updated: ValueError: boom"), 1)
        self.assertTrue((self.out / "view.html").is_file())

    def test_nothing_new_is_not_rebuilt(self):
        builds = []
        server = web.Server(0)
        self.addCleanup(server.close)
        self.out.mkdir()
        (self.out / "steps.jsonl").write_text("{}\n")
        live = web.Live(server, self.out, dict, lambda run: builds.append(1) or ({}, []))
        live.cycle()
        live.cycle()
        with (self.out / "steps.jsonl").open("a") as f:
            f.write("{}\n")
        live.cycle()
        self.assertEqual((len(builds), server.rev), (2, 2))

    def refused(self, *extra):
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            self.assertEqual(self.go(*extra), 2)
        self.assertEqual([w for _p, w in self.env.log if w.split()[0] in ("pd", "reboot") and w != "pd status"], [])
        self.assertFalse(self.out.exists())
        return err.getvalue()

    def test_a_busy_port_refuses_before_anything_is_sent(self):
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            s.listen()
            self.assertIn("cannot listen", self.refused("--web", "--port", str(s.getsockname()[1])))

    def test_port_needs_web(self):
        self.assertIn("--port needs --web", self.refused("--port", "8000"))

    def test_a_refused_run_frees_the_port(self):
        self.env.pinned.add("1-2")
        port = free_port()
        self.refused("--web", "--port", str(port))
        web.Server(port).close()


if __name__ == "__main__":
    unittest.main()
