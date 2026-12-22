#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Yaraslau Furman
"""The two-K2 rig's web view: tools/web/rig.html filled with one run's data (k2_rig.py view), or served on 127.0.0.1
while the run goes (k2_rig.py run --web). Read only: nothing here talks to a K2.

The data that goes into a page is scrubbed: a view.html may be sent to someone.
"""
import base64
import getpass
import gzip
import os
import re
import socket
import sys
import threading
import time
import json
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

WEB = Path(__file__).resolve().parent / "web"
PACK_OVER = 200_000        # characters of a data block
LT = "\\" + "u003c"          # "<" inside the data blocks: still the same JSON, and no "</script>" can appear
CSP = "default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; connect-src 'self'; img-src data:"


def page(data_json="", rows_jsonl=""):
    """The page with the kit CSS, rig.js and the data in it. No data = the live page, which polls."""
    parts = {"/*K2KIT_CSS*/": (WEB / "k2kit.css").read_text(), "/*RIG_JS*/": (WEB / "rig.js").read_text(),
             "/*RIG_BALANCE_JS*/": (WEB / "rig_balance.js").read_text(), "/*RIG_SIM_JS*/": (WEB / "rig_sim.js").read_text(),
             "__RIG_JSON__": data_json.replace("<", LT), "__RIG_JSONL__": rows_jsonl.replace("<", LT)}
    # One pass: text from a device that spells a placeholder stays text.
    return re.sub("|".join(map(re.escape, parts)), lambda m: parts[m.group()], (WEB / "rig.html").read_text())


def scrubber(out):
    """-> f(value): the run directory, the checkout, home paths, the user and host names are replaced in every string."""
    subs = []
    for path, to in ((out, "<run>"), (WEB.parent.parent, "<repo>"), (Path.home(), "~")):
        for form in {os.path.abspath(path), os.path.realpath(path)}:
            if len(form) > 1:
                subs.append((len(form), re.compile(re.escape(form) + r"(?![\w.-])"), to))
    subs.sort(key=lambda s: -s[0])
    pats = [(p, to) for _, p, to in subs] + [(re.compile(r"/(?:home|Users)/[^/\s\"':]+"), "~")]
    host = socket.gethostname()
    try:
        user = getpass.getuser()
    except (KeyError, OSError):
        user = ""
    for name, to in ((host, "<host>"), (host.split(".")[0], "<host>"), (user, "<user>")):
        if len(name) >= 3:
            pats.append((re.compile(r"(?<![\w-])" + re.escape(name) + r"(?![\w-])"), to))

    def scrub(value):
        if isinstance(value, str):
            for p, to in pats:
                value = p.sub(lambda _m, to=to: to, value)
            return value
        if isinstance(value, dict):
            return {k: scrub(v) for k, v in value.items()}
        if isinstance(value, list):
            return [scrub(v) for v in value]
        return value
    return scrub


def texts(out, data, rows):
    """-> (rig.json text, rig.jsonl text) as a page carries them."""
    scrub = scrubber(out)
    return (json.dumps(scrub(data), sort_keys=True),
            "".join(json.dumps(scrub(r), sort_keys=True) + "\n" for r in rows))


def pack(text):
    """A long run's data block, gzipped: the page unpacks it, so nothing in it is lost. Short ones stay readable."""
    return text if len(text) < PACK_OVER else "gz:" + base64.b64encode(gzip.compress(text.encode(), mtime=0)).decode()


def write_view(out, data, rows):
    path = Path(out) / "view.html"
    path.write_text(page(*map(pack, texts(out, data, rows))))
    return path


class Server:
    """GET / and GET /data.json on 127.0.0.1. Every other path and method is refused."""

    def __init__(self, port):
        self.lock = threading.Lock()
        self.rev, self.final, self.body = 0, None, b""
        self.polled, self.sent_final = 0.0, 0.0
        self.httpd = ThreadingHTTPServer(("127.0.0.1", port), self._handler())
        self.httpd.daemon_threads = True
        self.port = self.httpd.server_address[1]
        self.url = f"http://127.0.0.1:{self.port}/"
        threading.Thread(target=self.httpd.serve_forever, kwargs={"poll_interval": 0.1}, daemon=True).start()

    def publish(self, data_json, rows_jsonl, done=False):
        with self.lock:
            self.rev += 1
            self.final = self.rev if done else None
            self.body = json.dumps({"rev": self.rev, "done": done, "json": data_json, "jsonl": rows_jsonl}).encode()

    def drain(self, timeout=5.0):
        """Give an open page the final state before the tool ends. No page polled lately = no wait."""
        end = time.monotonic() + timeout
        while time.monotonic() < end and time.monotonic() - self.polled < 3.0:
            if self.sent_final and time.monotonic() - self.sent_final > 1.2:   # a second tab polls once a second
                return
            time.sleep(0.05)

    def close(self):
        self.httpd.shutdown()
        self.httpd.server_close()

    def _handler(self):
        server = self

        class Handler(BaseHTTPRequestHandler):
            def reply(self, code, body=b"", kind="text/plain; charset=utf-8"):
                self.send_response(code)
                self.send_header("Content-Type", kind)
                self.send_header("Content-Length", str(len(body)))
                self.send_header("Cache-Control", "no-store")
                self.send_header("X-Content-Type-Options", "nosniff")
                self.send_header("Content-Security-Policy", CSP)
                self.end_headers()
                if self.command != "HEAD":
                    self.wfile.write(body)

            def do_GET(self):
                # A page of another site that resolves its own name to 127.0.0.1 sends its name here.
                if self.headers.get("Host") not in (f"127.0.0.1:{server.port}", f"localhost:{server.port}"):
                    return self.reply(403, b"wrong host")
                path, _, query = self.path.partition("?")
                if path == "/":
                    return self.reply(200, page().encode(), "text/html; charset=utf-8")
                if path != "/data.json":
                    return self.reply(404, b"not found")
                server.polled = time.monotonic()
                with server.lock:
                    rev, final, body = server.rev, server.final, server.body
                if query == f"rev={rev}" or not rev:
                    return self.reply(204)
                self.reply(200, body, "application/json")
                if rev == final:
                    server.sent_final = time.monotonic()

            def refuse(self):
                self.reply(405, b"read only")

            do_HEAD = do_POST = do_PUT = do_PATCH = do_DELETE = do_OPTIONS = refuse

            def log_message(self, *args):
                pass
        return Handler


class Live:
    """Rebuilds the served data in a thread of its own while a run goes; the step runner never waits for it.

    snapshot() -> what `build` needs, or None while there is nothing to show; build(snapshot) -> (data, rows).
    """

    def __init__(self, server, out, snapshot, build):
        self.server, self.out, self.snapshot, self.build = server, Path(out), snapshot, build
        self.stamp, self.took, self.failed = None, 0.0, ""
        self.stopping = threading.Event()
        self.thread = threading.Thread(target=self._loop, daemon=True)

    def _sizes(self):
        files = sorted(self.out.glob("*/*.jsonl")) + [self.out / "steps.jsonl"]
        return tuple((str(f), f.stat().st_size) for f in files if f.is_file())

    def cycle(self):
        try:
            stamp = self._sizes()
            if stamp == self.stamp:
                return
            run = self.snapshot()
            if run is None:
                return
            t0 = time.monotonic()
            self.server.publish(*texts(self.out, *self.build(run)))
            self.stamp, self.took = stamp, time.monotonic() - t0
        except Exception as e:   # noqa: BLE001 - the view must not end a run; the page keeps the last state
            if str(e) != self.failed:
                self.failed = str(e)
                print(f"k2_rig: web view not updated: {type(e).__name__}: {e}", file=sys.stderr)

    def _loop(self):
        # A rebuild that takes long gets a longer pause: at most a fifth of the time goes to it.
        while not self.stopping.wait(max(1.0, 4 * self.took)):
            self.cycle()

    def start(self):
        self.thread.start()

    def stop(self):
        self.stopping.set()
        if self.thread.is_alive():
            self.thread.join()
