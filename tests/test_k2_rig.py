#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/k2_rig.py without a K2: clock mapping, events from recorded rows, refusals, abort, report rebuild.

The frame words are the ones a real charger sent a K2 (Source_Capabilities and Request, as k2_stream records them)."""
import json
import shutil
import os
import random
import struct
import sys
import tempfile
import unittest
import unittest.mock
from pathlib import Path

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "tools"))
import k2_rig as rig  # noqa: E402

# 5/9/15/20 V fixed, SPR-AVS, two PPS
CAPS = [0x0A01912C, 0x0002D12C, 0x0004B12C, 0x00064145, 0x45B90660, 0xC8DC3264, 0xC9A41241]
CAPS = list(struct.unpack("<7I", bytes.fromhex("2c91010a2cd102002cb104004541060045b906e06432dcc8412da4c9")))
REAL_CAPS_RAW = "e0a1712c91010a2cd102002cb104004541060045b906e06432dcc8412da4c96833bcac"
REAL_REQUEST_RAW = "82102cb10413e0"   # PDO 1 at 3 A
LESS = CAPS[:3] + [0x0006412C] + CAPS[4:]   # 20 V drops to 3 A


def caps_raw(words):
    return (b"\xe0" + struct.pack("<H", 0x01A1 | len(words) << 12) + struct.pack(f"<{len(words)}I", *words) + b"\0" * 4).hex()


def request_raw(pos, ma):
    rdo = pos << 28 | (ma // 10) << 10 | (ma // 10)
    return (struct.pack("<HI", 0x1082, rdo) + b"\xe0").hex()


def sink_raw(state, result, held, pos):
    return bytes([["idle", "epr-entering", "epr-wait-caps", "requesting", "transition", "ready", "aborting", "failed"].index(state),
                  ["none", "ok", "rejected", "wait-exhausted", "timeout", "tx-failed", "hard-reset", "soft-reset"].index(result),
                  int(held), pos]).hex()


def row(kind, t_ms, wall, boot=1, **kw):
    return dict(kind=kind, t_ms=float(t_ms), wall=wall, boot_index=boot, **kw)


def trace(t_ms, wall, type_, raw, boot=1):
    return row("trace", t_ms, wall, boot, type=type_, raw=raw, text=type_, detail=[])


def power(t_ms, wall, mv, vmin=None, boot=1):
    return row("power", t_ms, wall, boot, valid=True, vbus_mv=mv, ibus_ma=0, vbus_min=vmin if vmin is not None else mv,
               vbus_max=mv, ibus_min=0, ibus_max=0, text="")


SNAP = {"offer": CAPS, "contract": {"pos": 1, "mv": 5000, "ma": 3000}}

# One 140 W two-port charger: its list to a single unit (EPR-capable bit set), the answer to the SPR-mode EPR read, and the
# list once the second port is taken (12 V added, bit cleared).
FULL_RAW = "e0a1612c91810a2cd102002cb104002c4106003c32dcc83c32a4c932f63ad8"
EPR_CHUNKS = ("e0b1fb24802c91810a2cd102002cb104002c4106003c32dcc83c32a4c90000d8869717",
              "e0b1bd24880000f4c108008c9630d2d4eba946")
SPLIT_RAW = "e0a16f2c91010a2cd102002cc103002cb104002c4106003c3240c9f7de49cf"
SPLIT = list(struct.unpack("<6I", bytes.fromhex(SPLIT_RAW[6:-8])))


def epr_mode_raw(action):
    return (b"\xe0" + struct.pack("<HI", 0x11AA, action << 24) + b"\0" * 4).hex()


def folded(t_ms, wall, mv, vmin, vmax, span_ms, boot=1):
    return dict(power(t_ms, wall, mv, vmin=vmin, boot=boot), vbus_max=vmax, span_ms=span_ms, n=19)


class ClockMapping(unittest.TestCase):
    def samples(self, n, step_at=None, step_ms=0.0, drift=0.0, offset=1000.0, seed=1):
        rnd = random.Random(seed)
        out, truth = [], {}
        for i in range(n):
            t = i * 100.0
            true = offset + t * (1 + drift) + (step_ms if step_at is not None and t >= step_at else 0.0)
            out.append((t, true + rnd.expovariate(1 / 3.0) - t))
            truth[t] = true
        return out, truth

    def check(self, samples, truth, clock, tol, skip=0):
        for t, _off in samples[skip:-20]:
            self.assertLess(abs(t + clock.offset(t) - truth[t]), tol, t)

    def test_jitter_and_drift(self):
        s, truth = self.samples(2000, drift=-30e-6)
        c = rig.Clock(s)
        self.check(s, truth, c, 3.0)
        self.assertLess(c.spread_ms(s), 12.0)
        self.assertAlmostEqual(c.shift_ms, -6.0, delta=5.0)

    def test_step_when_the_k2_loses_ticks(self):
        s, truth = self.samples(2000, step_at=90000.0, step_ms=500.0)
        c = rig.Clock(s)
        self.check(s, truth, c, 10.0)   # just before a step only a few rows are left to take the minimum of
        self.assertAlmostEqual(c.shift_ms, 500.0, delta=15.0)

    def test_backlog_at_the_start_maps_by_the_later_rows(self):
        s, truth = self.samples(500)
        late = [(t, off + 5000.0 - t * 0.5) for t, off in s[:50]] + s[50:]   # a ring drained at the stream start
        c = rig.Clock(late)
        self.check(late, truth, c, 3.0)

    def test_rows_replayed_at_a_reconnect_are_not_clock_samples(self):
        # after a reboot the recorder comes back seconds later and drains what the K2 logged meanwhile; 30 s of it here,
        # longer than the envelope's window
        backlog = [row("log", t, 230.001 + t / 1e7, boot=2, text="") for t in range(100, 30000, 100)]
        hello = row("hello", 30000, 230.0, boot=2, history=True)
        live = [row("power", t, 200.0 + t / 1000 + (t % 700) / 1e6, boot=2) for t in range(30000, 36000, 100)]
        at, clocks = rig.align([hello] + backlog + live)
        for r in backlog[::50] + live[::10]:
            self.assertAlmostEqual(at[id(r)], 200.0 + r["t_ms"] / 1000, delta=0.005)
        self.assertEqual(sorted(at[id(r)] for r in backlog), [at[id(r)] for r in backlog])
        sync = rig.sync_of(clocks, start=0.0)
        self.assertLess(sync["spread_ms"], 5.0)
        self.assertEqual(sync["boots"][0]["rows"], len(live))

    def test_a_boot_with_only_replayed_rows_still_maps(self):
        rows = [row("hello", 5000, 100.0, history=True), row("log", 1000, 100.001, text=""), row("log", 2000, 100.001, text="")]
        at, _clocks = rig.align(rows)
        self.assertAlmostEqual(at[id(rows[2])] - at[id(rows[1])], 1.0, delta=0.01)

    def test_order_not_resolved_names_the_events(self):
        ev = [{"unit": u, "event": e, "t": t, "text": "offers changed: a long list"} for u, e, t in
              (("A", "offers", 1.0), ("B", "vbus_back", 1.001))]
        unit = {"id": "1-1", "sync": {"spread_ms": 5.0, "boots": []}}
        md = rig.report_md({"scenario": "x", "status": "ok", "reason": "", "notes": [], "units": {"A": unit, "B": unit},
                            "sync_pair_ms": 10.0, "events": ev,
                            "steps": [{"n": 1, "unit": "B", "action": "attach", "args": {}, "t": 0.0, "cmd": [], "rc": 0}]})
        self.assertIn("- order not resolved: A offers / B vbus back\n", md)

    def test_reboot_restarts_the_k2_clock(self):
        a = [row("beat", i * 1000, 100.0 + i) for i in range(30)]
        b = [row("beat", 30000 + i * 1000, 500.0 + i, boot=2) for i in range(30)]
        boot = row("boot", 30000, 500.0, boot=2, marker="boot_boundary")
        at, clocks = rig.align(a + [boot] + b)
        self.assertAlmostEqual(at[id(a[5])], 105.0, delta=0.01)
        self.assertAlmostEqual(at[id(b[5])], 505.0, delta=0.01)
        self.assertAlmostEqual(at[id(boot)], 500.0, delta=0.01)
        self.assertEqual(sorted(clocks), [1, 2])


class Events(unittest.TestCase):
    def events(self, rows, snap=SNAP):
        return rig.events_of("B", rows, snap, start=100.0)

    def of(self, ev, name):
        return [e for e in ev if e["event"] == name]

    def test_offers_from_real_frames(self):
        rows = [trace(1000, 101.0, "RX", REAL_CAPS_RAW), trace(3000, 103.0, "RX", caps_raw(LESS))]
        ev = self.of(self.events(rows), "offers")
        self.assertEqual(len(ev), 1)                                   # the first list is the snapshot's
        self.assertEqual((ev[0]["old_w"], ev[0]["new_w"]), (65.0, 60.0))
        self.assertEqual(ev[0]["diff"], ["+ fixed 20 V 3 A", "- fixed 20 V 3.25 A"])
        self.assertAlmostEqual(ev[0]["t"], 3.0, delta=0.01)

    def test_contract_made_changed_dropped(self):
        rows = [trace(1000, 101.0, "SINK", sink_raw("idle", "none", False, 0)),
                trace(2000, 102.0, "TX", REAL_REQUEST_RAW),
                trace(2050, 102.05, "SINK", sink_raw("ready", "ok", True, 1)),
                trace(3000, 103.0, "TX", request_raw(4, 3000)),
                trace(3010, 103.01, "SINK", sink_raw("requesting", "ok", True, 1)),
                trace(3060, 103.06, "SINK", sink_raw("ready", "ok", True, 4)),
                trace(4000, 104.0, "SINK", sink_raw("idle", "none", False, 0))]
        ev = self.events(rows, {"offer": CAPS, "contract": None})
        self.assertEqual([e["event"] for e in ev], ["request", "contract_made", "request", "contract_changed", "contract_dropped"])
        self.assertEqual((ev[1]["mv"], ev[1]["ma"]), (5000, 3000))
        self.assertEqual((ev[3]["mv"], ev[3]["ma"]), (20000, 3000))

    def test_refused_request_keeps_the_contract(self):
        rows = [trace(1000, 101.0, "TX", request_raw(4, 3000)),
                trace(1050, 101.05, "SINK", sink_raw("ready", "rejected", True, 1))]
        ev = self.events(rows)
        self.assertEqual([e["event"] for e in ev], ["request", "request_refused"])

    def test_vbus_cut_and_return(self):
        rows = [power(t * 50, 101.0 + t * 0.05, 5000) for t in range(5)]
        rows += [power(250, 101.25, 120, vmin=120), power(300, 101.30, 200), power(1000, 102.0, 5100, vmin=4900)]
        ev = self.events(rows)
        self.assertEqual([e["event"] for e in ev], ["vbus_cut", "vbus_back"])
        self.assertAlmostEqual(ev[1]["gap_ms"], 750, delta=1)

    def test_a_dip_inside_one_frame_is_a_cut(self):
        rows = [power(0, 101.0, 5000), power(50, 101.05, 5000, vmin=300)]
        self.assertEqual([e["event"] for e in self.events(rows)], ["vbus_cut", "vbus_back"])

    def test_hard_reset_reboot_and_link(self):
        rows = [trace(1000, 101.0, "RESET", "00"), trace(1100, 101.1, "RESET", "02"),
                row("gap", 1100, 102.0, src="host", marker={"marker": "link_lost"}, text="link lost"),
                row("boot", 1101, 103.0, boot=2, marker="boot_boundary", text="")]
        ev = self.events(rows)
        self.assertEqual([e["event"] for e in ev], ["hard_reset", "link_lost", "reboot", "contract_dropped"])
        self.assertIn("received", ev[0]["text"])

    def test_release_is_a_contract_change(self):
        rows = [power(0, 101.0, 20022), trace(100, 101.1, "TX", request_raw(1, 3000)),
                trace(110, 101.11, "SINK", sink_raw("aborting", "ok", False, 5)),
                folded(200, 101.2, 15016, 15016, 20022, 867), power(250, 101.25, 6035), power(300, 101.3, 5013),
                trace(400, 101.4, "SINK", sink_raw("ready", "ok", False, 1))]
        ev = self.events(rows, {"offer": SPLIT, "contract": {"pos": 5, "mv": 20000, "ma": 3000}})
        self.assertEqual([e["event"] for e in ev], ["request", "vbus_level", "contract_changed"])
        self.assertEqual(ev[1]["text"], "VBUS 20.0 V to 5.0 V")
        self.assertEqual(ev[2]["text"], "contract changed: PDO 1, 5 V 3 A")

    def test_a_request_that_keeps_the_contract_says_so(self):
        rows = [trace(100, 101.1, "TX", request_raw(1, 3000)), trace(200, 101.2, "SINK", sink_raw("ready", "ok", False, 1))]
        ev = self.events(rows)
        self.assertEqual([e["text"] for e in ev][1:], ["contract unchanged: PDO 1, 5 V 3 A"])

    def test_vbus_rises_with_the_contract(self):
        rows = [power(0, 101.0, 5000), trace(100, 101.1, "TX", request_raw(4, 3000)), power(150, 101.15, 11000),
                power(200, 101.2, 20022), trace(300, 101.3, "SINK", sink_raw("ready", "ok", True, 4)), power(400, 101.4, 19990)]
        ev = [e for e in self.events(rows) if e["event"] == "vbus_level"]
        self.assertEqual([e["text"] for e in ev], ["VBUS 5.0 V to 20.0 V"])

    def test_the_epr_list_read_in_spr_mode_is_not_an_offer(self):
        rows = [trace(100, 101.1, "RX", FULL_RAW), trace(200, 101.2, "RX", EPR_CHUNKS[0]),
                trace(210, 101.21, "RX", EPR_CHUNKS[1]), trace(900, 101.9, "RX", SPLIT_RAW)]
        ev = self.events(rows, {"offer": [], "contract": None})
        self.assertEqual([e["event"] for e in ev], ["offers", "epr_list", "offers"])
        self.assertEqual(ev[1]["text"], "EPR list read: fixed 28 V 5 A, epr-avs 15-28 V 140 W")
        self.assertEqual([e["new_w"] for e in (ev[0], ev[2])], [60.0, 60.0])
        self.assertTrue(ev[0]["text"].startswith("offers listed, 60 W: fixed 5 V 3 A"))
        self.assertIn("EPR-capable bit cleared", ev[2]["text"])
        self.assertIn("+ fixed 12 V 3 A", ev[2]["text"])

    def test_in_epr_mode_the_epr_list_is_the_offer(self):
        rows = [trace(100, 101.1, "RX", FULL_RAW), trace(150, 101.15, "RX", epr_mode_raw(3)),
                trace(200, 101.2, "RX", EPR_CHUNKS[0]), trace(210, 101.21, "RX", EPR_CHUNKS[1])]
        ev = self.of(self.events(rows, {"offer": [], "contract": None}), "offers")
        self.assertEqual(ev[-1]["new_w"], 140.0)

    def test_a_cut_inside_a_folded_row_is_a_window(self):
        rows = [power(0, 101.0, 5000), folded(2000, 103.0, 5000, 300, 5000, 992)]
        ev = self.events(rows)
        self.assertEqual([e["text"] for e in ev], ["VBUS cut (some time in the 1.0 s before)", "VBUS back"])

    def test_an_asked_reboot(self):
        rows = [power(0, 101.0, 5000), row("gap", 0, 102.0, marker={"marker": "link_lost"}, text="link lost"),
                row("boot", 1, 108.0, boot=2, marker="boot_boundary", text=""),
                row("gap", 1, 108.0, boot=2, marker={"marker": "link_back"}, text="link back"),
                power(100, 108.1, 20, boot=2), trace(200, 108.2, "RX", FULL_RAW, boot=2)]
        ev = rig.events_of("B", rows, SNAP, start=100.0, asked=[(101.5, 109.0)])
        self.assertEqual([e["event"] for e in ev], ["reboot", "contract_dropped", "vbus_cut", "offers"])
        self.assertIn("asked", ev[0]["text"])
        self.assertIn("in the 7", ev[2]["text"])                      # last seen up before the reboot
        self.assertEqual(ev[3]["old"], [])                            # the new boot has read no list yet
        self.assertIn("link_lost", [e["event"] for e in self.events(rows)])

    def test_nothing_before_the_start(self):
        rows = [trace(10, 99.0, "RX", caps_raw(LESS)), power(20, 99.0, 100)]
        self.assertEqual(self.events(rows), [])


K2S = [{"port": p, "mode": "app", "hidraw": [], "tty": [], "serial": "0001", "bus": "1", "devnum": "1", "product": "K2", "usb": ""}
       for p in ("1-1", "1-2", "1-3")]


class FakeRecorder:
    def __init__(self, env, port):
        self.env, self.port, self.stopped, self.dead = env, port, False, False

    def poll(self):
        return 1 if self.dead else None

    def stop(self):
        self.stopped = True
        return 0


class FakeEnv:
    """K2s on one charger: a request is recorded on the unit that made it; taking 20 V on one port cuts the others' offer.
    A reboot drops Rd: the unit comes back with VBUS near 0 until the next `pd attach`. `pd detach` does the same without
    the reboot, on a K2 whose firmware has it (has_detach)."""

    def __init__(self):
        self.t, self.log, self.recorders, self.dirs = 1000.0, [], [], {}
        self.k2s = [dict(k) for k in K2S]
        self.busy_lock, self.session, self.inline, self.mute = {}, {}, set(), set()
        self.fail_on = None
        self.pos = {k["port"]: 1 for k in K2S}
        self.on_request = None
        self.boot, self.vbus = {k["port"]: 1 for k in K2S}, {k["port"]: 5000 for k in K2S}
        self.has_detach = set()
        self.pinned, self.stays_powered, self.epr_list = set(), False, False
        self.held = set()                  # K2s holding a contract the host asked for: `state` says pd-hold
        self.unused = {}                   # K2s after a bare `pd release`: when the K2 takes its Rd off by itself
        self.has_cable = set()             # K2s whose firmware presents a built-in cable
        self.cable, self.sop = {}, set()   # the one each presents, and on which the charger has read it
        self.reads_cable = True

    def list_k2s(self):
        return self.k2s

    def probe(self, port):
        return self.busy_lock.get(port)

    def now(self):
        return self.t

    def linger(self):
        for port, due in list(self.unused.items()):
            if self.t >= due:
                del self.unused[port]
                self.leaves(port, due)

    def leaves(self, port, when):
        self.vbus[port] = 0
        self.write(port, "log", row("log", (when - 990.0) * 1000.0, when, text="[PD] Contract released: Rd off, unused for 30 s"))

    def sleep(self, s):
        self.t += s
        self.linger()
        for port in self.dirs:
            self.write(port, "beat", row("beat", self.ms(), self.t, stack_free=1, text=""))

    def say(self, text):
        pass

    def ms(self):
        return (self.t - 990.0) * 1000.0

    def write(self, port, stem, r):
        r["boot_index"] = self.boot[port]
        with open(self.dirs[port] / f"{stem}.jsonl", "a") as f:
            f.write(json.dumps(r) + "\n")

    def spawn(self, port, out, hz):
        out.mkdir(parents=True)
        self.dirs[port] = out
        self.write(port, "boot", row("hello", self.ms(), self.t, boot_id=7, text="hello"))
        self.recorders.append(FakeRecorder(self, port))
        return self.recorders[-1]

    def present(self, port, words):
        """`pd attach --cable X` -> (plain words or None when refused, the cable changed)."""
        if words[:3] != ["pd", "attach", "--cable"]:
            return words, False
        if port not in self.has_cable:
            return None, False
        want = "none" if words[3] == "none" else rig.kr.BUILTIN_LABELS[rig.kr.parse_builtin(words[3])]
        changed = self.cable.get(port, "none") != want
        self.cable[port] = want
        if changed:
            self.sop.discard(port)
        if want != "none" and self.reads_cable:
            self.sop.add(port)
        return words[:2], changed

    def cable_status(self, port):
        if port not in self.has_cable:
            return {}
        return {"cable": self.cable.get(port, "none"), "cable_asked": int(port in self.sop)}

    def run(self, port, words):
        self.log.append((port, " ".join(words)))
        self.t += 0.1
        words, changed = self.present(port, words)
        if words is None:
            return 5, None, "refused: --cable is not supported by this firmware"
        if port in self.mute and words[0] in ("pd", "lease"):
            return 4, None, "no reply"
        if self.fail_on and self.fail_on[:2] == (port, words[1] if len(words) > 1 else words[0]):
            exc = self.fail_on[2]
            self.fail_on = None
            raise exc
        if words == ["state"]:
            busy = self.session.get(port, "pd-hold" if port in self.held else "none")
            return 0, {"inline": port in self.inline, "busy": busy, "vbus_mv": self.vbus[port]}, ""
        if words == ["ping"]:
            return 0, {"version": "1.0.0-1-abc", "monitor": "INA228"}, ""
        if words == ["identity"]:
            return 0, {"valid": True, "vid": 0x1234, "pid": 1, "vendor": "Acme", "model": "Twin"}, ""
        if words == ["pdos"]:
            pdos = [{"type": "fixed", "raw": w} for w in CAPS]
            for p in pdos[:4]:
                p.update(min_mv=(p["raw"] >> 10 & 0x3FF) * 50, max_mv=(p["raw"] >> 10 & 0x3FF) * 50, max_ma=(p["raw"] & 0x3FF) * 10)
            for p in pdos[4:]:
                p["type"] = "pps"
            epr = {"state": "got", "listed": True, "held": False, "pdos": [{"pos": 8, "raw": 0x0008C1F4}]} if self.epr_list else {}
            return 0, {"valid": True, "pdos": pdos, "epr_list": epr}, ""
        if words == ["lease"]:
            return 0, {"armed": False, "ended": "none"}, ""
        if words == ["pd", "status"]:
            return 0, {"state": "ready", "held": True, "pos": self.pos[port], "mv": 5000, "ma": 3000, "pin": int(port in self.pinned),
                       **self.cable_status(port)}, ""
        if not changed:   # another cable is a fresh attach, not a Request on the one that stands
            self.holding(port, words)
        if words[:2] == ["pd", "request"]:
            pos = int(words[2])
            self.contract(port, pos)
            if self.on_request:
                self.on_request(port, pos)
            return 0, {"pd_cmd": "request"}, ""
        if words == ["pd", "release"]:
            self.contract(port, 1)
            return 0, {"pd_cmd": "release"}, ""
        if words == ["pd", "attach"]:
            self.attach(port)
            return 0, {}, ""
        if words == ["pd", "detach"]:
            if port not in self.has_detach:
                return 1, None, "error: command 75 failed: unknown command"
            self.detach(port)
            return 0, {"pd_cmd": "detach"}, ""
        if words == ["reboot"]:
            self.reboot(port)
            return 0, {}, ""
        return 2, None, "unknown words"

    def attached(self, port):
        return bool(self.vbus[port])

    def holding(self, port, words):
        """What the words do to the host's hold, and to the 30 s after which a K2 nobody holds leaves."""
        if words == ["pd", "release"]:
            self.held.discard(port)
            if self.attached(port):
                self.unused[port] = self.t + 30.0
        elif words[:2] == ["pd", "request"] or words == ["pd", "attach"]:
            self.unused.pop(port, None)
            if words[1] == "request" or self.attached(port):   # an attach on an attached unit asks 5 V: a hold
                self.held.add(port)
        elif words == ["reboot"] or words == ["pd", "detach"] and port in self.has_detach:
            self.held.discard(port)
            self.unused.pop(port, None)

    def others(self, port):
        return [p for p in self.dirs if p != port]

    def detach(self, port):
        self.vbus[port] = 0
        if port not in self.dirs:
            return
        self.write(port, "log", row("log", self.ms(), self.t, text="[RMT] pd detach"))
        self.write(port, "power", power(self.ms(), self.t, 0))
        for p in self.others(port):
            self.write(p, "trace", trace(self.ms() + 100, self.t + 0.1, "RX", caps_raw(CAPS)))

    def attach(self, port):
        self.vbus[port] = 5000
        if port in self.dirs:
            self.pos[port] = 1
            self.write(port, "power", power(self.ms(), self.t, 5000))
            self.write(port, "trace", trace(self.ms(), self.t, "RX", caps_raw(CAPS)))
            self.write(port, "trace", trace(self.ms() + 30, self.t + 0.03, "SINK", sink_raw("ready", "ok", True, 1)))

    def reboot(self, port):
        self.boot[port] += 1
        self.cable.pop(port, None)
        self.sop.discard(port)
        if not self.stays_powered:
            self.vbus[port] = 0
        self.t += 8
        if port not in self.dirs:
            return
        for marker in ("link_lost", "link_back"):
            self.write(port, "gaps", row("gap", self.ms(), self.t, src="host", marker={"marker": marker}, text=marker))
        self.write(port, "boot", row("boot", self.ms(), self.t, marker="boot_boundary", text=""))
        self.write(port, "power", power(self.ms(), self.t, self.vbus[port]))
        for p in self.others(port):
            self.write(p, "trace", trace(self.ms(), self.t, "RX", caps_raw(CAPS)))

    def contract(self, port, pos):
        if port not in self.dirs:
            return
        self.pos[port] = pos
        self.write(port, "trace", trace(self.ms(), self.t, "TX", request_raw(pos, 3000)))
        self.write(port, "trace", trace(self.ms() + 30, self.t + 0.03, "SINK", sink_raw("ready", "ok", True, pos)))
        for p in self.others(port):
            self.write(p, "trace", trace(self.ms() + 200, self.t + 0.2, "RX", caps_raw(LESS if pos == 4 else CAPS)))


class Runner(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.out = Path(self.tmp.name) / "out"
        self.env = FakeEnv()

    def tearDown(self):
        self.tmp.cleanup()

    def go(self, *extra, scenario="ask", a="1-1", b="1-2"):
        return rig.main(["run", scenario, "--a", a, "--b", b, "--out", str(self.out), *extra], env=self.env)

    def sent(self):
        return [(p, w) for p, w in self.env.log if w.split()[0] in ("pd", "reboot") and w != "pd status"]

    def rig_json(self):
        return json.loads((self.out / "rig.json").read_text())

    def test_ask_records_and_reports(self):
        self.assertEqual(self.go(), 0)
        self.assertIn(("1-2", "pd request 4 --confirm"), self.env.log)     # highest fixed: 20 V
        self.assertTrue(all(r.stopped for r in self.env.recorders))
        d = self.rig_json()
        self.assertEqual(d["status"], "ok")
        self.assertEqual(d["units"]["A"]["chip"], "INA228")
        offers = [e for e in d["events"] if e["event"] == "offers" and e["unit"] == "A"]
        self.assertEqual((offers[-1]["old_w"], offers[-1]["new_w"]), (60.0, 65.0))   # B took 20 V, then gave it back
        self.assertIn((65.0, 60.0), [(e["old_w"], e["new_w"]) for e in offers])
        rows = [json.loads(x) for x in (self.out / "rig.jsonl").read_text().splitlines()]
        self.assertEqual({r["unit"] for r in rows if r["kind"] != "step"}, {"A", "B"})
        self.assertTrue(any(r["kind"] == "step" for r in rows))
        self.assertEqual(rows, sorted(rows, key=lambda r: r["t"]))
        report = (self.out / "report.md").read_text()
        self.assertIn("no change", report)
        self.assertIn("## Step 5: cleanup", report)
        self.assertNotIn("|", report)

    def words(self, port):
        return [w for p, w in self.env.log if p == port and (w == "reboot" or w.startswith("pd ") and w != "pd status")]

    def test_every_run_starts_detached(self):
        self.env.vbus["1-2"] = 0                                          # already dark: nothing to reboot
        self.assertEqual(self.go(scenario="baseline"), 0)
        self.assertEqual(self.words("1-1")[:3], ["pd detach", "reboot", "pd attach"])   # this firmware has no pd detach
        self.assertEqual(self.words("1-2")[0], "pd attach")
        report = (self.out / "report.md").read_text()
        self.assertIn("## Step 0: start", report)
        self.assertIn("A: reboot", report)

    def test_join_leave_detaches_by_reboot(self):
        self.assertEqual(self.go(scenario="join-leave"), 0, self.rig_json()["reason"])
        self.assertNotIn("pd-reread", " ".join(w for _, w in self.env.log))
        # start, attach, detach, cleanup; `pd detach` is asked once, then the reboot does it
        self.assertEqual(self.words("1-2"), ["pd detach", "reboot", "pd attach", "reboot", "pd attach", "pd release"])
        self.assertEqual(self.words("1-1"), ["pd detach", "reboot", "pd attach", "reboot", "pd attach", "pd release"])
        d = self.rig_json()
        self.assertEqual({u: v["detach_with"] for u, v in d["units"].items()}, {"A": "reboot", "B": "reboot"})
        self.assertEqual([e for e in d["events"] if e["event"] == "link_lost"], [])
        self.assertTrue(all("asked" in e["text"] for e in d["events"] if e["event"] == "reboot"))
        first = [(self.out / n).read_bytes() for n in ("rig.jsonl", "rig.json", "report.md")]
        rig.build(self.out)
        self.assertEqual(first, [(self.out / n).read_bytes() for n in ("rig.jsonl", "rig.json", "report.md")])

    def test_a_detach_that_leaves_vbus_up_fails(self):
        self.env.vbus["1-1"] = self.env.vbus["1-2"] = 0
        self.env.stays_powered = True
        p = Path(self.tmp.name) / "s.json"
        p.write_text(json.dumps({"name": "x", "steps": [{"unit": "B", "action": "attach"}, {"unit": "B", "action": "detach"}]}))
        self.assertEqual(self.go(scenario=str(p)), 1)
        self.assertIn("not detached", self.rig_json()["reason"])
        self.assertEqual(self.words("1-2")[-2:], ["pd attach", "pd release"])   # the release comes last

    def test_the_cleanup_leaves_no_hold_the_next_run_trips_over(self):
        self.env.has_detach = {"1-1", "1-2"}

        def stuck(port, pos):
            raise KeyboardInterrupt   # both attached, one holding 20 V
        self.env.on_request = stuck
        self.assertEqual(self.go(), 1)
        self.assertEqual(self.env.held, set())
        self.env.on_request = None
        self.out = Path(self.tmp.name) / "again"
        self.assertEqual(self.go(scenario="join-leave"), 0, self.rig_json()["reason"])
        self.assertEqual(self.env.held, set())
        # a detach that fails leaves the unit unsure: attach, then release
        self.env.stays_powered = True
        self.out = Path(self.tmp.name) / "third"
        self.go(scenario="replug")
        self.assertEqual(self.env.held, set())

    def test_a_scenario_release_keeps_the_contract_held(self):
        self.assertEqual(self.go(scenario="ask-both"), 0, self.rig_json()["reason"])
        for port in ("1-1", "1-2"):
            words = [w for p, w in self.env.log if p == port and w.startswith("pd ") and w != "pd status"]
            self.assertIn("pd request 1", words)
            self.assertEqual(words.count("pd release"), 1)
            self.assertEqual(words[-1], "pd release")

    def test_a_cable_is_refused_on_firmware_without_it(self):
        for has in (set(), {"1-1"}):   # one K2 without it is enough
            self.env.has_cable = has
            self.assertEqual(self.go("--cable", "epr-50v"), 2, has)
            self.assertEqual(self.sent(), [])
            self.assertEqual(self.env.recorders, [])

    def test_a_cable_nobody_knows_is_refused(self):
        self.env.has_cable = {"1-1", "1-2"}
        for extra in (["--cable", "gold"], ["--cable-b", "saved:3"], ["--cable-c", "epr-50v"]):
            self.assertEqual(self.go(*extra), 2, extra)
        self.assertEqual(self.env.log, [])

    def test_every_attach_names_the_cable_and_the_end_takes_it_off(self):
        self.env.has_cable = self.env.has_detach = {"1-1", "1-2"}
        self.assertEqual(self.go("--cable", "epr-50v", "--cable-b", "none", scenario="join-leave"), 0, self.rig_json()["reason"])
        for port, cable in (("1-1", "1"), ("1-2", "none")):
            attaches = [w for p, w in self.env.log if p == port and w.startswith("pd attach")]
            self.assertEqual(attaches[:-1], [f"pd attach --cable {cable}"] * (len(attaches) - 1), port)
            self.assertEqual(attaches[-1], "pd attach --cable none", port)
            self.assertEqual(self.env.cable[port], "none")
        self.assertEqual(self.env.held, set())
        units = self.rig_json()["units"]
        self.assertEqual((units["A"]["cable"], units["A"]["cable_read"]), ("EPR 50V 5A", True))
        self.assertEqual((units["B"]["cable"], units["B"].get("cable_read")), ("none", None))
        report = (self.out / "report.md").read_text()
        self.assertIn("cable presented: EPR 50V 5A (the charger read it)", report)
        self.assertIn("cable presented: none;", report)

    def test_no_cable_is_said_to_firmware_that_has_them(self):
        self.env.has_cable = {"1-1"}
        self.assertEqual(self.go(), 0, self.rig_json()["reason"])
        attaches = {p: {w for q, w in self.env.log if q == p and w.startswith("pd attach")} for p in ("1-1", "1-2")}
        self.assertEqual(attaches, {"1-1": {"pd attach --cable none"}, "1-2": {"pd attach"}})

    def test_a_cable_the_k2_does_not_present_fails_the_run(self):
        self.env.has_cable = {"1-1", "1-2"}
        status = self.env.cable_status
        self.env.cable_status = lambda port: dict(status(port), cable="none")
        self.assertEqual(self.go("--cable", "epr-50v"), 1)
        self.assertIn("presents cable 'none', not EPR 50V 5A", self.rig_json()["reason"])

    def test_a_reboot_nobody_asked_for_fails(self):
        self.env.on_request = lambda port, pos: self.env.reboot("1-1")
        self.assertEqual(self.go(), 1)
        self.assertIn("rebooted", self.rig_json()["reason"])

    def test_refuses_a_charger_powered_unit(self):
        self.env.pinned.add("1-2")
        self.refused()

    def test_a_listed_epr_list_counts_only_while_the_charger_says_epr(self):
        self.env.epr_list = True                                          # CAPS has the EPR-capable bit clear
        self.assertEqual(self.go("--epr"), 0)
        self.assertIn(("1-2", "pd request 4 --confirm"), self.env.log)

    def test_rebuild_gives_the_same_files(self):
        self.go()
        names = ("rig.jsonl", "rig.json", "report.md")
        first = [(self.out / n).read_bytes() for n in names]
        for n in names:
            (self.out / n).unlink()
        self.assertEqual(rig.main(["report", str(self.out)], env=self.env), 0)
        self.assertEqual(first, [(self.out / n).read_bytes() for n in names])

    def test_report_works_on_a_killed_run(self):
        # a kill leaves the directory as it is at that moment: copy it inside B's detach, after two steps
        killed, seen = Path(self.tmp.name) / "killed", []
        reboot = self.env.reboot

        def copy_at_third(port):
            reboot(port)
            seen.append(port)
            if len(seen) == 3:
                shutil.copytree(self.out, killed)

        self.env.reboot = copy_at_third
        self.assertEqual(self.go(scenario="join-leave"), 0)
        run = json.loads((killed / "run.json").read_text())
        self.assertEqual(run["status"], "running")
        self.assertEqual(rig.main(["report", str(killed)], env=self.env), 0)
        d = json.loads((killed / "rig.json").read_text())
        self.assertEqual(d["status"], "unfinished")
        self.assertIn("killed, or still going", d["reason"])
        self.assertGreater(d["duration_s"], 8)
        self.assertEqual([s["action"] for s in d["steps"]], ["start", "attach", "attach", "detach"])
        reboots = [e for e in d["events"] if e["event"] == "reboot"]
        self.assertEqual(len(reboots), 3)
        self.assertTrue(all("asked" in e["text"] for e in reboots), reboots)
        self.assertIn("unfinished", (killed / "report.md").read_text())
        self.assertEqual(rig.main(["view", str(killed)], env=self.env), 0)
        self.assertIn("unfinished", (killed / "view.html").read_text())

    def test_ceiling_and_spr_limit_the_ask(self):
        offer = [(1, 5000, 3000), (4, 20000, 3000), (8, 28000, 5000), (10, 48000, 5000)]
        self.assertEqual(rig.pick_pdo(offer, {}, ceiling=48000, epr=False), 4)
        self.assertEqual(rig.pick_pdo(offer, {}, ceiling=36000, epr=True), 8)
        self.assertEqual(rig.pick_pdo(offer, {}, ceiling=48000, epr=True), 10)
        self.assertEqual(rig.pick_pdo(offer, {"mv": 5000}, ceiling=36000, epr=False), 1)
        for args, epr in (({"pdo": 8}, False), ({"pdo": 10}, True), ({"pdo": 3}, False), ({"mv": 9000}, False)):
            with self.assertRaises(rig.Failed):
                rig.pick_pdo(offer, args, ceiling=36000, epr=epr)

    def refused(self, *words, **kw):
        self.assertEqual(self.go(**kw), 2)
        self.assertEqual(self.sent(), [])
        self.assertEqual(self.env.recorders, [])

    def test_refuses_the_same_unit_twice(self):
        self.refused(b="1-1")

    def test_refuses_an_absent_unit(self):
        self.refused(b="1-9")

    def test_refuses_a_bootloader(self):
        self.env.k2s[1]["mode"] = "bootloader"
        self.refused()

    def test_refuses_a_locked_unit(self):
        self.env.busy_lock["1-2"] = "k2_remote.py pid 5"
        self.refused()

    def test_refuses_a_unit_that_is_busy(self):
        self.env.session["1-2"] = "test-running"
        self.refused()

    def test_refuses_an_inline_unit(self):
        self.env.inline.add("1-1")
        self.refused()

    def test_abort_releases_both_and_names_the_silent_one(self):
        self.env.fail_on = ("1-2", "request", KeyboardInterrupt())
        self.env.mute = set()
        self.assertEqual(self.go(), 1)
        self.assertEqual({p for p, w in self.env.log if w == "pd release"}, {"1-1", "1-2"})
        self.assertTrue(all(r.stopped for r in self.env.recorders))
        d = self.rig_json()
        self.assertEqual(d["status"], "failed")
        self.assertIn("interrupted", d["reason"])
        self.assertTrue((self.out / "report.md").exists())

    def test_a_silent_unit_is_named(self):
        self.env.on_request = lambda port, pos: self.env.mute.add("1-1")
        self.assertEqual(self.go(), 1)
        self.assertIn("A", self.rig_json()["reason"])
        self.assertIn("release", " ".join(self.rig_json()["notes"]))

    def test_link_loss_fails_the_run(self):
        def lose(port, pos):
            self.env.write("1-1", "gaps", row("gap", self.env.ms(), self.env.t, src="host", marker={"marker": "link_lost"},
                                              text="link lost"))
        self.env.on_request = lose
        self.assertEqual(self.go(), 1)
        self.assertIn("A", self.rig_json()["reason"])
        self.assertIn("link lost", (self.out / "report.md").read_text())

    def test_scenario_file(self):
        p = Path(self.tmp.name) / "s.json"
        p.write_text(json.dumps({"name": "mine", "steps": [{"unit": "B", "action": "ask", "args": {"mv": 9000}, "settle_s": 1}]}))
        self.assertEqual(self.go(scenario=str(p)), 0)
        self.assertIn(("1-2", "pd request 2 --confirm"), self.env.log)

    def test_pd_detach_when_the_firmware_has_it(self):
        self.env.has_detach = {"1-1", "1-2"}
        self.assertEqual(self.go(scenario="join-leave"), 0, self.rig_json()["reason"])
        self.assertNotIn("reboot", " ".join(w for _, w in self.env.log))
        self.assertEqual(self.words("1-2"), ["pd detach", "pd attach", "pd detach", "pd attach", "pd release"])
        d = self.rig_json()
        self.assertEqual({u: v["detach_with"] for u, v in d["units"].items()}, {"A": "pd detach", "B": "pd detach"})
        self.assertEqual([e for e in d["events"] if e["event"] == "reboot"], [])
        self.assertIn("detaches with pd detach", (self.out / "report.md").read_text())

    def test_the_refusal_of_a_firmware_without_pd_detach_falls_back_to_the_reboot(self):
        run = self.env.run

        def old_firmware(port, words):   # as k2_remote.py --json words it: exit 5, the result as data
            if words == ["pd", "detach"]:
                self.env.log.append((port, "pd detach"))
                return 5, {"pd_cmd": "detach", "result": "not-supported"}, (
                    "refused: pd detach is not supported by this firmware (detach by reboot)")
            return run(port, words)
        self.env.run = old_firmware
        self.assertEqual(self.go(scenario="join-leave"), 0, self.rig_json()["reason"])
        self.assertEqual({v["detach_with"] for v in self.rig_json()["units"].values()}, {"reboot"})

    def test_pd_detach_that_leaves_vbus_up_fails(self):
        self.env.has_detach = {"1-1", "1-2"}
        self.env.detach = lambda port: None
        self.assertEqual(self.go(scenario="baseline"), 1)
        self.assertIn("still up", self.rig_json()["reason"])

    def test_pd_detach_does_not_wait_for_the_bus_to_bleed_off(self):
        ask = rig.Rig.ask_k2

        def bleeding(self, unit, *words):
            s = ask(self, unit, *words)
            return dict(s, vbus_mv=max(s["vbus_mv"], 1900)) if "vbus_mv" in s and unit in self.unsure else s
        self.env.has_detach = {"1-1", "1-2"}
        with unittest.mock.patch.object(rig.Rig, "ask_k2", bleeding):
            self.assertEqual(self.go(scenario="baseline"), 0, self.rig_json()["reason"])

    def test_three_units_with_port_names(self):
        p = Path(self.tmp.name) / "s.json"
        p.write_text(json.dumps({"name": "three", "steps": [{"unit": u, "action": "attach"} for u in "ABC"] +
                                                              [{"unit": "C", "action": "ask"}]}))
        self.assertEqual(self.go("--c", "1-3", "--name-a", "C1", "--name-b", "C2", "--name-c", "A", scenario=str(p)), 0,
                         self.said())
        d = self.rig_json()
        self.assertEqual({u: v["port_name"] for u, v in d["units"].items()}, {"A": "C1", "B": "C2", "C": "A"})
        report = (self.out / "report.md").read_text()
        self.assertIn("- unit C (A): K2 1-3", report)
        self.assertIn("## Step 4: C ask", report)
        self.assertEqual({e["unit"] for e in d["events"]}, {"A", "B", "C"})

    def test_one_unit(self):
        p = Path(self.tmp.name) / "s.json"
        p.write_text(json.dumps({"name": "one", "steps": [{"unit": "A", "action": "attach"}]}))
        self.assertEqual(rig.main(["run", str(p), "--a", "1-1", "--out", str(self.out)], env=self.env), 0)
        self.assertEqual(list(self.rig_json()["units"]), ["A"])

    def test_a_scenario_that_needs_a_unit_not_given_is_refused(self):
        self.assertEqual(rig.main(["run", "ask", "--a", "1-1", "--out", str(self.out)], env=self.env), 2)
        self.assertEqual(self.sent(), [])
        self.assertEqual(self.env.recorders, [])

    def test_a_run_folder_without_the_new_fields_still_builds(self):
        self.go()
        run = json.loads((self.out / "run.json").read_text())
        for meta in run["units"].values():
            meta.pop("detach_with", None)
            meta.pop("port_name", None)
        (self.out / "run.json").write_text(json.dumps(run))
        self.assertEqual(rig.main(["report", str(self.out)], env=self.env), 0)
        self.assertNotIn("detaches with", (self.out / "report.md").read_text())

    def watch_until(self, seconds, happen=None):
        sleep, start, done = self.env.sleep, self.env.t, []

        def until(s):
            sleep(s)
            if happen and self.env.t > start + 14 and True not in done:
                done.append(True)
                happen()
            if self.env.t > start + seconds and "stopped" not in done:
                done.append("stopped")   # one Ctrl-C: the cleanup sleeps too
                raise KeyboardInterrupt
        self.env.sleep = until
        try:
            return rig.main(["watch", "--a", "1-1", "--b", "1-2", "--out", str(self.out)], env=self.env)
        finally:
            self.env.sleep = sleep

    def test_watch_sends_only_attach_and_release(self):
        def phone():   # a device appears on a third port: the charger re-advertises to both
            for port in ("1-1", "1-2"):
                self.env.write(port, "trace", trace(self.env.ms(), self.env.t, "RX", caps_raw(LESS)))

        self.assertEqual(self.watch_until(40, phone), 0)
        sent = [(p, w) for p, w in self.env.log if w not in ("state", "ping", "pdos", "pd status", "identity")]
        self.assertEqual(sent, [("1-1", "pd attach"), ("1-2", "pd attach"), ("1-1", "pd release"), ("1-2", "pd release")])
        d = self.rig_json()
        self.assertEqual((d["status"], d["scenario"]), ("ok", "watch"))
        self.assertEqual([s["action"] for s in d["steps"]], ["attach", "attach", "watch", "cleanup"])
        self.assertTrue(any(e["event"] == "offers" and e["t"] > d["steps"][2]["t"] for e in d["events"]))
        self.assertTrue(all(r.stopped for r in self.env.recorders))

    def test_watch_dry_run(self):
        said = []
        self.env.say = said.append
        self.assertEqual(rig.main(["watch", "--a", "1-1", "--dry-run"], env=self.env), 0)
        self.assertEqual(self.env.log, [])
        self.assertIn("record only", " ".join(said))

    def said(self):
        return (self.out / "report.md").read_text() if (self.out / "report.md").exists() else ""

    def test_bad_scenario_is_refused_before_anything(self):
        p = Path(self.tmp.name) / "s.json"
        p.write_text(json.dumps({"name": "x", "steps": [{"unit": "C", "action": "ask"}]}))
        self.refused(scenario=str(p))

    def test_prompt_times_out(self):
        p = Path(self.tmp.name) / "s.json"
        p.write_text(json.dumps({"name": "x", "steps": [{"unit": "B", "action": "prompt", "args": {"do": "unplug",
                                                                                                    "timeout_s": 5}}]}))
        self.assertEqual(self.go(scenario=str(p)), 1)
        self.assertIn("unplug", self.rig_json()["reason"])

    def test_prompt_continues_when_the_cable_moves(self):
        p = Path(self.tmp.name) / "s.json"
        p.write_text(json.dumps({"name": "x", "steps": [{"unit": "B", "action": "prompt", "args": {"do": "unplug"}, "settle_s": 1}]}))
        sleep, moved, asked = self.env.sleep, [], []
        self.env.say = lambda text: asked.append(self.env.t) if text.startswith(">>>") else None

        def unplug_later(s):
            sleep(s)
            if asked and self.env.t > asked[0] + 12 and not moved:
                moved.append(True)
                self.env.write("1-2", "trace", trace(self.env.ms(), self.env.t, "CC", "000100"))
        self.env.sleep = unplug_later
        self.assertEqual(rig.main(["run", str(p), "--a", "1-1", "--b", "1-2", "--out", str(self.out)], env=self.env), 0)
        self.assertGreaterEqual(sum(1 for x in self.env.log if x == ("1-1", "lease")), 2)   # kept while waiting for the operator

    def test_dry_run_and_list_touch_nothing(self):
        self.assertEqual(rig.main(["--list"], env=self.env), 0)
        self.assertEqual(self.go("--dry-run", scenario="swap"), 0)
        self.assertEqual(self.env.log, [])
        self.assertFalse(self.out.exists())


if __name__ == "__main__":
    unittest.main()
