# SPDX-License-Identifier: GPL-3.0-or-later
"""A simulated multi-port charger behind the fake K2s of test_k2_rig: it answers k2_remote words and writes each unit's
recording as time passes. Policies:

  priority  port 1-1 keeps 100 W, the others get 30 W while it is in use
  even      100 W split by the number of ports in use
  request   100 W split by what each port asks (a port holding a high offer counts three times)
  order     the port that came first keeps 65 W, the others share 35 W
  cut       even, and a join cuts the other ports' supply (Rp gone) for 2 s
  hardreset even, and every change is told with a Hard Reset
  never     even, and with two ports in use it keeps changing the list
  kill      even, and a join takes another port's supply away until it attaches again
  epr       140 W: 100 W alone with EPR up to 28 V 5 A. The second port gets 70 W, or 40 W when the first one held its best.
            EPR is offered only to a port alone in use; one in EPR mode stays in it with 28 V 4.29 A, and the second gets 20 W
  eprdrop   the same, but a join takes a port out of EPR mode with a Hard Reset
  eprno     the same, but EPR mode is never granted
"""
import struct

from test_k2_rig import FakeEnv, caps_raw, request_raw, row, sink_raw, trace

PORTS = ("1-1", "1-2", "1-3")
RESET_HARD_RX = "00"


def fixed(mv, ma):
    return (mv // 50) << 10 | ma // 10


def offers(watts):
    """A source's fixed list for a power budget."""
    mw = watts * 1000
    return [fixed(mv, min(top, int(mw * 1000 / mv) // 10 * 10)) for mv, top in ((5000, 3000), (9000, 3000), (15000, 3000), (20000, 5000))]


def epr_raws(words):
    """An EPR_Source_Capabilities message as its two chunks of 26 bytes and the rest."""
    data, out = struct.pack(f"<{len(words)}I", *words), []
    for k in range(0, len(data), 26):
        part = data[k:k + 26]
        header = 0x8000 | (len(part) + 2 + 3) // 4 << 12 | 0x0BB1 & 0x0FFF
        body = struct.pack("<HH", header, 0x8000 | k // 26 << 11 | len(data)) + part
        out.append((b"\xe0" + body + b"\0" * (-(len(part) + 2) % 4) + b"\0" * 4).hex())
    return out


def ma_mv(word):
    return (word >> 10 & 0x3FF) * 50, (word & 0x3FF) * 10


def control(kind, wall, t_ms, name, boot=1):
    header = 0x01A0 | kind
    raw = (b"\xe0" + struct.pack("<H", header) + b"\0" * 4).hex()
    r = trace(t_ms, wall, "RX", raw, boot)
    return dict(r, text=f"RX        SOP  {name}")


class SimEnv(FakeEnv):
    def __init__(self, policy="even", detach=True):
        super().__init__()
        self.policy = policy
        self.has_detach = set(PORTS) if detach else set()
        self.queue, self.seq = [], 0
        self.on = []                                   # ports in use, in the order they came
        self.want = {p: 5000 for p in PORTS}           # the level each K2 holds or asks
        self.list = {p: [] for p in PORTS}             # what the charger last sent each port
        self.vbus = {p: 0 for p in PORTS}
        self.flip = 0
        self.held = set()
        self.needs_cable = False                       # over 3 A only with an e-marked cable on the port
        self.been, self.short = set(), False           # policy "epr": ports at 28 V since they attached; such a first port, lower at the join
        self.in_epr, self.epr_read = set(), {}         # ports in EPR mode; the EPR offers each K2 read and still counts
        self.let_go, self.low, self.window, self.joins = {}, False, 4.0, 0   # policy "history": each release, what the join found, how long one counts

    # -- time --

    def at(self, when, fn):
        self.seq += 1
        self.queue.append((when, self.seq, fn))

    def flush(self):
        while True:
            due = sorted(x for x in self.queue if x[0] <= self.t)
            if not due:
                return
            self.queue.remove(due[0])
            due[0][2](due[0][0])

    def sleep(self, s):
        end = self.t + s
        while self.t < end - 1e-9:
            self.t = min(end, self.t + 0.05)
            self.linger()
            self.flush()
        for port in self.dirs:
            self.write(port, "beat", row("beat", self.ms(), self.t, stack_free=1, text=""))

    def attached(self, port):
        return port in self.on and bool(self.vbus[port])

    def leaves(self, port, when):
        self.k2log(port, when, "[PD] Contract released: Rd off, unused for 30 s")
        self.unplug(port, when, mark=False)

    def put(self, port, stem, when, r):
        if port in self.dirs:
            self.write(port, stem, dict(r, wall=when, t_ms=(when - 990.0) * 1000.0))

    def volts(self, port, when, mv):
        self.vbus[port] = mv
        raw = struct.pack("<HH", mv, 0).hex()
        self.put(port, "trace", when, dict(trace(0, 0, "VBUS", raw), text=f"VBUS      {mv / 1000:.2f} V 0 mA"))
        self.put(port, "power", when, row("power", 0, 0, valid=True, vbus_mv=mv, ibus_ma=0, vbus_min=mv, vbus_max=mv, text=""))

    def cc(self, port, when, attached):
        self.put(port, "trace", when, dict(trace(0, 0, "CC", "010123" if attached else "000100"), text="CC"))

    def k2log(self, port, when, text):
        self.put(port, "log", when, row("log", 0, 0, text=text))

    # -- the charger --

    def watts(self):
        n = len(self.on)
        if self.policy == "priority":
            return {p: 100 if p == "1-1" or "1-1" not in self.on else 30 for p in self.on}
        if self.policy == "order":
            return {p: 100 if n == 1 else 65 if i == 0 else 35 // (n - 1) for i, p in enumerate(self.on)}
        if self.policy == "request":
            weight = {p: 3 if self.want[p] > 5000 else 1 for p in self.on}
            return {p: 100 * weight[p] // sum(weight.values()) for p in self.on}
        if self.policy == "history":                   # decided when the second port joins, kept until one leaves
            return {p: 40 if n == 2 and i == 1 and self.low else 60 for i, p in enumerate(self.on)}
        if self.policy.startswith("epr"):
            if n < 2:
                return {p: 140 if p in self.in_epr else 100 for p in self.on}
            first, *rest = self.on
            if self.short:
                return {first: 100, **{p: 20 // len(rest) for p in rest}}
            keeps = 120 if first in self.in_epr else 100 if self.low else 70
            return {first: keeps, **{p: (140 - keeps) // len(rest) for p in rest}}
        return {p: 100 // n for p in self.on}

    def rebalance(self, when, actor, joined):
        """Every port in use is told its new list, the way the policy tells it."""
        if joined and len(self.on) == 2:
            first = self.on[0]
            self.short = self.policy == "epr" and first in self.been - self.in_epr
            self.joins += 1
            if self.window is None:                    # by nothing a K2 did: every third join
                self.low = self.joins % 3 == 0
            else:
                high = 20000 if self.policy.startswith("epr") else 5001   # there 9 V does not count as its best
                self.low = self.want[first] >= high or when - self.let_go.get(first, -1e9) < self.window
        if joined and self.policy == "eprdrop":
            dropped = self.in_epr - {actor}
            self.in_epr -= dropped
        else:
            dropped = ()
        delay = 0.3 if joined else 2.0 if self.policy == "dip" else 0.9
        for port, watts in self.watts().items():
            words = self.offers_for(port, watts)
            if port == actor and joined:
                continue                                    # its first list comes with its attach
            changed = words != self.list[port]
            if port != actor and joined and self.policy == "cut":
                self.cut(port, when + delay, words)
            elif port != actor and joined and self.policy == "kill":
                self.at(when + delay, lambda t, p=port: self.volts(p, t, 0))
            elif port in dropped or changed and self.policy == "hardreset" and port != actor:
                self.hard_reset(port, when + delay, words)
            elif changed:
                self.at(when + delay, lambda t, p=port, w=words: self.tell(p, t, w))
        if self.policy == "never" and len(self.on) >= 2:
            self.at(when + 1.0, self.churn)

    def churn(self, when):
        if len(self.on) < 2:
            return
        self.flip += 1
        for port, watts in self.watts().items():
            self.tell(port, when, self.offers_for(port, watts - self.flip % 2 * 5))
        self.at(when + 0.6, self.churn)

    def offers_for(self, port, watts):
        words = offers(min(watts, 100))
        if self.policy.startswith("epr") and (len(self.on) == 1 or port in self.in_epr):
            words[0] |= 1 << 23
        if port in self.in_epr:
            return words + [0] * (7 - len(words)) + [fixed(28000, -(-watts * 100 // 28) * 10)]
        if self.needs_cable and self.cable.get(port, "none") == "none":   # no e-marked cable: 3 A at most
            words = [fixed(mv, min(ma, 3000)) for mv, ma in map(ma_mv, words)]
        return words

    def tell(self, port, when, words):
        """A new list, the K2's Request for the level it holds, and PS_RDY."""
        if port not in self.on:
            return
        self.list[port] = words
        if not words[0] >> 23 & 1:
            self.epr_read.pop(port, None)
        if port in self.in_epr:
            self.epr_read[port] = words
            for k, raw in enumerate(epr_raws(words)):
                self.put(port, "trace", when + k * 0.001, dict(trace(0, 0, "RX", raw), text="RX        SOP  EPR_Source_Capabilities"))
        else:
            self.put(port, "trace", when, dict(trace(0, 0, "RX", caps_raw(words)), text="RX        SOP  Source_Capabilities"))
        self.ask(port, when + 0.002)

    def ask(self, port, when):
        words = self.list[port]
        pos = next((i + 1 for i, w in enumerate(words) if ma_mv(w)[0] == self.want[port]), 1)
        mv, ma = ma_mv(words[pos - 1])
        self.want[port] = mv
        self.pos[port] = pos
        self.put(port, "trace", when, dict(trace(0, 0, "TX", request_raw(pos, ma)), text="TX        SOP  Request"))
        self.put(port, "trace", when + 0.008, control(3, 0, 0, "Accept"))
        self.at(when + 0.03, lambda t, p=port, v=mv: self.volts(p, t, v))
        self.put(port, "trace", when + 0.06, control(6, 0, 0, "PS_RDY"))
        self.put(port, "trace", when + 0.061, dict(trace(0, 0, "SINK", sink_raw("ready", "ok", True, pos)), text="SINK"))

    def epr_mode(self, port, when, kind, action, name):
        raw = struct.pack("<HI", 0x108A if kind == "TX" else 0x11AA, action << 24)
        raw = raw + b"\xe0" if kind == "TX" else b"\xe0" + raw + b"\0" * 4
        self.put(port, "trace", when, dict(trace(0, 0, kind, raw.hex()), text=f"{kind}        SOP  EPR_Mode {name}"))

    def enter_epr(self, port, want):
        """The K2 asks for EPR mode, and with it comes the EPR list."""
        t = self.t + 0.02
        self.epr_mode(port, t, "TX", 1, "Enter")
        if self.policy == "eprno":
            self.epr_mode(port, t + 0.01, "RX", 4, "Enter_Failed")
            return
        self.epr_mode(port, t + 0.01, "RX", 3, "Enter_Succeeded")
        self.in_epr.add(port)
        self.been.add(port)
        self.want[port] = want
        self.at(t + 0.02, lambda u: self.tell(port, u, self.offers_for(port, self.watts()[port])))

    def leave_epr(self, port):
        self.want[port] = 5000
        self.ask(port, self.t + 0.02)
        self.epr_mode(port, self.t + 0.1, "TX", 5, "Exit")
        self.in_epr.discard(port)
        self.at(self.t + 0.12, lambda u: self.tell(port, u, self.offers_for(port, self.watts().get(port, 100))))
        self.rebalance(self.t + 0.12, port, False)

    def cut(self, port, when, words):
        def down(t):
            self.cc(port, t, False)
            self.volts(port, t, 0)
            self.put(port, "trace", t + 0.001, dict(trace(0, 0, "SINK", sink_raw("idle", "none", False, 0)), text="SINK"))

        def up(t):
            self.cc(port, t, True)
            self.volts(port, t, 5000)
            self.want[port] = 5000
            self.tell(port, t + 0.15, words)
        self.at(when, down)
        self.at(when + 2.0, up)

    def hard_reset(self, port, when, words):
        def down(t):
            self.put(port, "trace", t, dict(trace(0, 0, "RESET", RESET_HARD_RX), text="RESET     Hard Reset received"))
            self.put(port, "trace", t + 0.001, dict(trace(0, 0, "SINK", sink_raw("idle", "hard-reset", False, 0)), text="SINK"))
            self.volts(port, t + 0.03, 0)

        def up(t):
            self.volts(port, t, 5000)
            self.want[port] = 5000
            self.tell(port, t + 0.15, words)
        self.at(when, down)
        self.at(when + 0.8, up)

    # -- the K2 --

    def plug(self, port, when):
        def rd_on(t):
            self.cc(port, t, True)
            self.k2log(port, t, "[PD] Rd on (sink operation)")
            if port not in self.on:
                self.on.append(port)
            self.want[port] = 5000
            self.rebalance(t, port, True)
            self.at(t + 0.05, lambda u: self.volts(port, u, 5000))
            self.at(t + 0.2, lambda u: self.tell(port, u, self.offers_for(port, self.watts()[port])))
        self.k2log(port, when, "[RMT] pd attach target_mv=5000 target_ma=0")
        self.at(when + 0.4, rd_on)

    def dips(self, actor, when):
        """policy "dip": a port idle at 5 V sags to 4.4 V for 0.2 s when the other one's level changes."""
        if self.policy != "dip":
            return
        for p in self.on:
            if p != actor and self.want[p] == 5000:
                self.at(when + 0.05, lambda t, p=p: self.volts(p, t, 4400))
                self.at(when + 0.25, lambda t, p=p: self.volts(p, t, 5000))

    def unplug(self, port, when, mark=True):
        if port not in self.on:
            return
        if self.want[port] > 5000:
            self.dips(port, when)
        self.on.remove(port)
        self.in_epr.discard(port)
        self.been.discard(port)
        self.epr_read.pop(port, None)
        self.list[port] = []
        if mark:
            raw = struct.pack("<BHH", 10, 1, self.vbus[port]).hex()
            self.put(port, "trace", when, dict(trace(0, 0, "MARK", raw), text="MARK      detach by command"))
        self.put(port, "trace", when + 0.001, dict(trace(0, 0, "SINK", sink_raw("idle", "none", False, 0)), text="SINK"))
        self.at(when + 0.02, lambda t: self.volts(port, t, 0))
        self.rebalance(when, port, False)

    def reboot(self, port):
        self.cable.pop(port, None)
        self.sop.discard(port)
        self.unplug(port, self.t, mark=False)

        def back(when):
            """The K2 is back 3 s later, on a new boot, with Rd off."""
            self.boot[port] += 1
            self.vbus[port] = 0
            if port not in self.dirs:
                return
            ms = (when - 990.0) * 1000.0
            for marker in ("link_lost", "link_back"):
                self.write(port, "gaps", row("gap", ms, when, src="host", marker={"marker": marker}, text=marker))
            self.write(port, "boot", row("boot", ms, when, marker="boot_boundary", text=""))
            self.write(port, "power", row("power", ms, when, valid=True, vbus_mv=0, ibus_ma=0, vbus_min=0, vbus_max=0, text=""))
        self.at(self.t + 3.0, back)

    def run(self, port, words):
        self.flush()
        words, changed = self.present(port, words)
        if words is None:
            self.log_call(port, ["pd", "attach", "--cable"])
            return 5, None, "refused: --cable is not supported by this firmware"
        if changed and port in self.on:   # another cable is a fresh attach
            self.on.remove(port)
            self.rebalance(self.t, port, False)
        if port in self.mute or (self.fail_on and self.fail_on[:2] == (port, words[1] if len(words) > 1 else words[0])):
            return super().run(port, words)
        if words == ["pdos"]:
            self.log_call(port, words)
            listed = self.list[port] if port in self.on else []
            d = {"valid": bool(listed), "pdos": [{"type": "fixed", "raw": w} for w in listed]}
            if listed and len(listed) < 8:
                more = [{"pos": k + 1, "raw": w} for k, w in enumerate(self.epr_read.get(port, ())) if k > 6 and w]
                d["epr_list"] = {"state": "got" if more else "none", "listed": bool(more), "held": False, "pdos": more}
            return 0, d, ""
        if words == ["state"]:
            self.log_call(port, words)
            return 0, {"inline": False, "busy": "pd-hold" if port in self.held else "none", "vbus_mv": self.vbus[port]}, ""
        if words == ["pd", "attach"] and port not in self.on:
            self.let_go.pop(port, None)
        if words[0] in ("pd", "reboot") and words != ["pd", "status"]:
            self.holding(port, words)
        if words == ["pd", "status"]:
            self.log_call(port, words)
            return 0, {"state": "ready", "held": False, "pos": 0, "mv": 0, "ma": 0, "pin": 0, **self.cable_status(port)}, ""
        if words == ["pd", "attach"]:
            self.log_call(port, words)
            if port not in self.on or not self.vbus[port]:
                if port in self.on:
                    self.on.remove(port)
                self.plug(port, self.t)
            else:
                self.want[port] = 5000
                self.ask(port, self.t + 0.02)
            return 0, {}, ""
        if words == ["pd", "release"] or words[:2] == ["pd", "request"]:
            self.log_call(port, words)
            if not self.list[port]:   # a release is never refused, there is just nothing to do
                return (0, {}, "") if words[1] == "release" else (5, None, "refused: no charger")
            pos = 1 if words[1] == "release" else int(words[2])
            if words[1] == "release" and port in self.in_epr:
                if self.want[port] > 5000:
                    self.let_go[port] = self.t
                self.leave_epr(port)
                return 0, {}, ""
            if port not in self.in_epr and self.list[port][0] >> 23 & 1 and (pos == 0 or pos == 8 and port in self.epr_read):
                self.enter_epr(port, 28000 if pos else 5000)
                return 0, {}, ""
            if pos < 1 or pos > len(self.list[port]):
                return 5, None, "refused: no such PDO"
            if pos == 1 and self.want[port] >= (20000 if self.policy.startswith("epr") else 5001):
                self.let_go[port] = self.t
            was, self.want[port] = self.want[port], ma_mv(self.list[port][pos - 1])[0]
            if was != self.want[port]:
                self.dips(port, self.t)
            self.ask(port, self.t + 0.02)
            if self.policy == "request":
                self.rebalance(self.t + 0.09, port, False)
            return 0, {}, ""
        if words == ["pd", "detach"] and port in self.has_detach:
            self.log_call(port, words)
            self.k2log(port, self.t, "[PD] detach by command at 0 ms")
            self.unplug(port, self.t)
            return 0, {}, ""
        return super().run(port, words)

    def log_call(self, port, words):
        self.log.append((port, " ".join(words)))
        self.t += 0.1

    def pair(self, port1, words1, port2, words2, gap_s):
        start = self.t
        first = self.run(port1, words1)
        self.t = start + gap_s
        second = self.run(port2, words2)
        return [first, second]
