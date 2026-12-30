#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Serve tools/web/k2.html and relay its frames to a K2 the relay holds, for headless Chrome QA (tools/web_qa_real.mjs).

    python3 tools/k2_web_relay.py [--port 8766] [--fake [--answers a120m]]
    then open http://127.0.0.1:8766/?relay

The relay opens the K2 like k2_remote.py (hidraw, or the WebUSB vendor pipe) and holds the device lock for the whole
session, so no other K2 tool runs meanwhile. --fake answers from tools/k2_fake_wire.py instead and never touches a K2.

Protocol (loopback only; every POST needs the header X-K2: 1, and a request with an Origin must come from this server):
    GET  /, /k2.html            the dashboard (read from disk on each request)
    GET  /relay/hello           {"next": n, "device": "hid"|"usb"|"fake"}: the index the page starts reading from
    POST /relay/send?hex=<128>  one request frame to the K2; counted per command and op in /relay/stats
    GET  /relay/recv?after=n    long poll (25 s): {"next": m, "frames": [hex...]}, every frame the K2 sent from index n on
                                (answers, log text, A8 4B change events); 503 once the K2 is gone
    POST /relay/cmd             {"argv": ["cards", "rename", "1", "Desk"]}: one k2_remote.py command over the held link
                                -> {"rc": 0, "result": {...}} or {"rc": 1, "error": "..."}; its frames are not counted
    GET  /relay/stats           {"requests": {"62:01": n, ...}, "list_reads": n, "events": n, "injected": n, "device": ...,
                                "unanswered": {...}}: requests per command:op; list_reads counts card list reads (op 0 from offset 0)
A command waits for the page's request in flight (2 s at most) and holds the page's frames until it is done; its answers
(matched by command and sequence) go to the command, everything else to the page.
"""
import argparse
import collections
import contextlib
import io
import json
import queue
import signal
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse

sys.path.insert(0, str(Path(__file__).resolve().parent))

ROOT = Path(__file__).resolve().parent.parent
KEEP = 4096          # frames kept for a slow reader
POLL_S = 25.0
PAGE_WAIT_S = 2.0    # a command waits this long for the page's request in flight
STREAMS = {0x22: 0x8B, 10: 0x8A}   # request -> the command of its data frames (ripple, screenshot), same sequence number


def is_response(raw):
    return len(raw) == 64 and raw[:2] == b"\xA6\x4B"


def is_event(raw):
    return len(raw) == 64 and raw[:2] == b"\xA8\x4B"


class Relay:
    def __init__(self, dev, device):
        self.dev, self.device = dev, device
        self.cv = threading.Condition()
        self.frames = collections.deque(maxlen=KEEP)
        self.next = 0                    # index of the next frame read from the K2
        self.wq = queue.Queue()          # (frame, from_page)
        self.page_out = None             # (cmd, seq, t) of the page's last request until its answer
        self.inj = None                  # {"cmd", "seq", "q"} while a command runs
        self.held = []                   # page frames held while a command runs
        self.cmd_lock = threading.Lock()
        self.stats = collections.Counter()
        self.events = self.injected = self.list_reads = 0
        self.dead = None
        self.stop = False

    # ---- the one thread that owns the device ----------------------------------------------------------------------
    def pump(self):
        try:
            while not self.stop:
                while True:
                    try:
                        frame, from_page = self.wq.get_nowait()
                    except queue.Empty:
                        break
                    self._write(frame, from_page)
                raw = self.dev.read(10)
                if raw:
                    self._route(bytes(raw))
        except Exception as e:   # the K2 is gone (unplug, reboot): readers get 503
            self.dead = f"{type(e).__name__}: {e}"
            print(f"relay: device lost: {self.dead}", file=sys.stderr, flush=True)
        with self.cv:
            self.cv.notify_all()

    def _write(self, frame, from_page):
        if from_page and self.inj is not None:
            self.held.append(frame)
            return
        if from_page:
            self.page_out = (frame[2], frame[3], time.monotonic())
        self.dev.write(frame)

    def _route(self, raw):
        inj = self.inj
        if inj is not None and is_response(raw) and raw[2] in (inj["cmd"], inj.get("stream")) and raw[3] == inj["seq"]:
            inj["q"].put(raw)
            return
        po = self.page_out
        if po is not None and is_response(raw) and raw[3] == po[1]:
            self.page_out = None
        if is_event(raw):
            self.events += 1
        with self.cv:
            self.frames.append(raw)
            self.next += 1
            self.cv.notify_all()

    # ---- the page side --------------------------------------------------------------------------------------------
    def send(self, frame):
        if len(frame) != 64 or frame[:2] != b"\xA5\x4B":
            raise ValueError("not a 64-byte request frame")
        n = frame[4]
        self.stats[f"{frame[2]:02x}:{frame[5]:02x}" if n else f"{frame[2]:02x}:--"] += 1
        if frame[2] == 0x62 and n and frame[5] == 0 and (n < 2 or frame[6] == 0):
            self.list_reads += 1   # a card list read starts at offset 0 (it may take more frames: 27 cards per answer)
        self.wq.put((frame, True))

    def recv(self, after, wait_s=POLL_S):
        end = time.monotonic() + wait_s
        with self.cv:
            while self.next <= after and not self.dead and not self.stop:
                left = end - time.monotonic()
                if left <= 0:
                    break
                self.cv.wait(left)
            first = self.next - len(self.frames)
            start = max(after, first)
            out = [self.frames[i - first].hex() for i in range(start, self.next)]
            return {"next": self.next, "frames": out, "lost": after < first}

    # ---- a k2_remote command over the held link -------------------------------------------------------------------
    def command(self, argv):
        import k2_remote
        try:
            with contextlib.redirect_stderr(io.StringIO()):
                a = k2_remote.build_parser().parse_args(argv)
        except SystemExit:
            return {"rc": 2, "error": "bad arguments: " + " ".join(argv)}
        if a.command in k2_remote.RESETS:
            return {"rc": 2, "error": f"{a.command} restarts the K2 and ends the relay session: run it without the relay"}
        relay = self

        class Inject:   # the transport face k2_remote.RemoteLink wants
            def write(self, frame):
                relay.inj["cmd"], relay.inj["seq"] = frame[2], frame[3]
                relay.inj["stream"] = STREAMS.get(frame[2])
                relay.injected += 1
                relay.wq.put((bytes(frame), False))
                return len(frame)

            def read(self, ms):
                try:
                    return relay.inj["q"].get(timeout=ms / 1000)
                except queue.Empty:
                    return b""

        with self.cmd_lock:
            self.inj = {"cmd": None, "stream": None, "seq": None, "q": queue.Queue()}   # page frames are held from here on
            try:
                end = time.monotonic() + PAGE_WAIT_S
                while self.page_out is not None and time.monotonic() < end:
                    time.sleep(0.01)
                link = k2_remote.RemoteLink(Inject(), getattr(a, "timeout", 1.0))
                link.seq = 199   # far from the page's recent numbers: an answer is matched by command and sequence
                result = {}
                out = io.StringIO()
                k2_remote.run_command(link, a, out=lambda t: print(t, file=out),
                                      show=lambda r: result.setdefault("r", r))
                return {"rc": 0, "result": result.get("r"), "text": out.getvalue()}
            except (Exception, SystemExit) as e:   # k2_remote refuses with SystemExit
                return {"rc": 1, "error": f"{type(e).__name__}: {e}"}
            finally:
                self.inj = None
                held, self.held = self.held, []
                for f in held:
                    self.wq.put((f, True))

    def snapshot(self):
        r = {"requests": dict(self.stats), "list_reads": self.list_reads, "events": self.events, "injected": self.injected, "device": self.device,
             "dead": self.dead}
        if hasattr(self.dev, "unanswered"):
            r["unanswered"] = dict(self.dev.unanswered)
        return r


def make_handler(relay, html_path, port_ref):
    class H(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, *a):   # quiet: the page polls
            pass

        def _send(self, code, body, ctype="application/json"):
            b = body if isinstance(body, bytes) else json.dumps(body).encode()
            self.send_response(code)
            self.send_header("content-type", ctype)
            self.send_header("content-length", str(len(b)))
            self.send_header("cache-control", "no-store")
            self.end_headers()
            self.wfile.write(b)

        def _origin_ok(self):
            o = self.headers.get("Origin")
            p = port_ref[0]
            return o is None or o in (f"http://127.0.0.1:{p}", f"http://localhost:{p}", f"http://[::1]:{p}")

        def do_GET(self):
            u = urlparse(self.path)
            q = parse_qs(u.query)
            if u.path in ("/", "/k2.html"):
                return self._send(200, Path(html_path).read_bytes(), "text/html; charset=utf-8")
            if not self._origin_ok():
                return self._send(403, {"error": "origin"})
            if u.path == "/relay/hello":
                return self._send(200, {"next": relay.next, "device": relay.device})
            if u.path == "/relay/recv":
                if relay.dead:
                    return self._send(503, {"error": relay.dead})
                r = relay.recv(int(q.get("after", ["0"])[0]))
                return self._send(503 if relay.dead and not r["frames"] else 200, r)
            if u.path == "/relay/stats":
                return self._send(200, relay.snapshot())
            return self._send(404, {"error": "not found"})   # /api/ping too: the page must not take the K2-served HTTP path

        def do_POST(self):
            u = urlparse(self.path)
            if self.headers.get("X-K2") != "1" or not self._origin_ok():
                return self._send(403, {"error": "X-K2 header or origin"})
            n = int(self.headers.get("content-length") or 0)
            body = self.rfile.read(n) if n else b""
            if relay.dead:
                return self._send(503, {"error": relay.dead})
            if u.path == "/relay/send":
                try:
                    relay.send(bytes.fromhex(parse_qs(u.query).get("hex", [""])[0]))
                except ValueError as e:
                    return self._send(400, {"error": str(e)})
                return self._send(200, {})
            if u.path == "/relay/cmd":
                try:
                    argv = json.loads(body or b"{}")["argv"]
                    assert isinstance(argv, list) and all(isinstance(x, str) for x in argv)
                except (ValueError, KeyError, AssertionError):
                    return self._send(400, {"error": 'body is {"argv": [str, ...]}'})
                return self._send(200, relay.command(argv))
            return self._send(404, {"error": "not found"})
    return H


def open_device(fake, path, answers=None):
    if fake:
        import k2_fake_wire
        return k2_fake_wire.FakeK2(answers=answers), "fake", None
    import k2_lock
    import k2_remote
    k2_lock.acquire()   # held for the whole session; the transport's own acquire re-enters it
    try:
        t = k2_remote.open_transport(path)
    except BaseException:
        k2_lock.release()
        raise
    return t, getattr(t, "kind", None) or ("usb" if type(t).__name__.startswith("Usb") else "hid"), k2_lock


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", type=int, default=8766, help="0 picks a free port (default 8766)")
    ap.add_argument("--fake", action="store_true", help="answer from tools/k2_fake_wire.py; never opens a K2")
    ap.add_argument("--answers", help="--fake: what its charger answered, a name of tests/fixtures/charger_answers.txt (PD,UFCS for two)")
    ap.add_argument("--path", help="hidraw path or usb:<bus>:<addr> (default: the first K2)")
    ap.add_argument("--html", default=str(ROOT / "tools/web/k2.html"))
    import k2_select
    k2_select.add_argument(ap)
    a = ap.parse_args(argv)
    if not a.fake and (a.k2 or not a.path):
        rc = k2_select.apply_cli(a, "k2_web_relay")
        if rc:
            return rc
    try:
        dev, device, lock = open_device(a.fake, a.path, a.answers)
    except Exception as e:
        print(f"relay: cannot open the K2: {e}", file=sys.stderr)
        return 2
    relay = Relay(dev, device)
    port_ref = [a.port]
    srv = ThreadingHTTPServer(("127.0.0.1", a.port), make_handler(relay, a.html, port_ref))
    srv.daemon_threads = True
    port_ref[0] = srv.server_address[1]
    pump = threading.Thread(target=relay.pump, daemon=True)
    pump.start()
    def on_term(*_):
        signal.signal(signal.SIGTERM, signal.SIG_IGN)   # one stop: a second SIGTERM must not break the cleanup below
        raise KeyboardInterrupt
    try:   # the handler and the ready line inside the try: a SIGTERM right after the line still ends in the cleanup, exit 0
        signal.signal(signal.SIGTERM, on_term)
        print(f"relay: {device} K2 at http://127.0.0.1:{port_ref[0]}/?relay", flush=True)
        srv.serve_forever(poll_interval=0.2)
    except KeyboardInterrupt:
        pass
    finally:
        relay.stop = True
        with relay.cv:
            relay.cv.notify_all()
        srv.server_close()
        pump.join(2)
        try:
            dev.close()
        finally:
            if lock:
                lock.release()
    return 0


if __name__ == "__main__":
    sys.exit(main())
