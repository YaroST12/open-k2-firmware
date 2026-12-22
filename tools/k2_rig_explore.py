#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Yaraslau Furman
"""`k2_rig.py balance`: walks the port states of a multi-port charger and records what each change does to every port.

Only what a normal device does: attach, ask an offer from the list, release, detach. No unadvertised request, no Hard
Reset from the K2.
"""
import json
import random
import time

import k2_rig as rig
import k2_rig_balance as balance
import pd_trace

TICK_S = 0.25
STEADY_S = 1.5            # a step ends after this long with no event and a steady VBUS ...
MIN_SETTLE_S = 2.0        # ... at least this long after the command ...
MAX_SETTLE_S = 15.0       # ... and at most this long
STEADY_MV = 300
SUPPLY_S = 15.0           # a port that lost its supply is waited for this long, then attached once more
ABORT_MV = {36000: 37800, 48000: 55000}   # by the unit's request ceiling: VBUS over this stops the run
MID_MV = 9000
SPR_MV = 20000            # with --epr: a port's best offer without EPR mode is its own state
FAILS = 3                 # this many refused actions in a row stop the run
# messages that move a contract: GoodCRC, keep-alives and identity reads say nothing about the split
EVENTS = {"Source_Capabilities", "EPR_Source_Capabilities", "Request", "EPR_Request", "Accept", "Reject", "Wait",
          "PS_RDY", "Soft_Reset", "EPR_Mode"}


class Tail:
    """One recording as it grows: what the unit saw last, and when."""

    def __init__(self, path):
        self.files = [[path / f"{stem}.jsonl", 0, b""] for stem in ("trace", "power", "boot", "log")]
        self.timeline = pd_trace.Timeline()
        self.active = 0.0          # wall time of the newest event
        self.vbus, self.vmax = None, 0
        self.words, self.asked, self.held = [], None, None   # the offer list, the last Request, the contract
        self.epr_mode = False
        self.left = None           # the K2's own words for taking its Rd off

    def poll(self):
        for f in self.files:
            path, at, part = f
            try:
                with open(path, "rb") as h:
                    h.seek(at)
                    new = h.read()
            except OSError:
                continue
            if not new:
                continue
            *lines, rest = (part + new).split(b"\n")
            f[1], f[2] = at + len(new), rest
            for line in lines:
                try:
                    self.row(json.loads(line))
                except ValueError:
                    pass

    def row(self, r):
        wall, kind = r.get("wall", 0.0), r.get("kind")
        if kind == "power" and r.get("valid"):
            mv, low, high = r["vbus_mv"], r.get("vbus_min", r["vbus_mv"]), r.get("vbus_max", r["vbus_mv"])
            if self.vbus is None or abs(mv - self.vbus) > STEADY_MV or self.vbus - low > STEADY_MV:
                self.active = max(self.active, wall)
            self.vbus, self.vmax = mv, max(self.vmax, high)
        elif kind == "boot" and r.get("marker") == "boot_boundary":
            self.words, self.asked, self.held, self.epr_mode = [], None, None, False
            self.timeline = pd_trace.Timeline()
        elif kind == "trace":
            self.trace(r, wall)
        elif kind == "log" and r.get("text", "").startswith(balance.LEFT_LOG):
            self.left, self.held, self.active = r["text"].removeprefix("[PD] "), None, max(self.active, wall)

    def trace(self, r, wall):
        typ, raw = r.get("type"), r.get("raw")
        if typ == "VBUS" and raw:
            mv = int.from_bytes(bytes.fromhex(raw)[:2], "little")
            if self.vbus is not None and abs(mv - self.vbus) > STEADY_MV:
                self.active = max(self.active, wall)
            self.vbus, self.vmax = mv, max(self.vmax, mv)
        elif typ in ("SINK", "RESET", "CC"):
            self.active = max(self.active, wall)
        if typ == "RESET":
            self.epr_mode = False
        if typ not in ("RX", "TX", "SINK") or not raw:
            return
        code = next(k for k, v in pd_trace.TYPE_NAMES.items() if v == typ)
        ev = self.timeline.event(code, int(r["t_ms"] * 1000) & 0xFFFFFFFF, bytes.fromhex(raw))
        msg = ev.get("msg") or {}
        name = msg.get("name")
        if typ in ("RX", "TX") and name in EVENTS:
            self.active = max(self.active, wall)
        if typ == "RX" and msg.get("sop") == "SOP" and name == "Source_Capabilities" and msg.get("objects"):
            self.words, self.epr_mode = [int(o, 16) for o in msg["objects"]], False
        elif name == "EPR_Mode" and msg.get("sop") == "SOP" and msg.get("objects"):
            action = int(msg["objects"][0], 16) >> 24
            if action in (rig.EPR_MODE_ENTERED, rig.EPR_MODE_EXIT):
                self.epr_mode = action == rig.EPR_MODE_ENTERED
        elif (typ == "RX" and name == "EPR_Source_Capabilities" and self.epr_mode
              and not (msg.get("ext_header") or {}).get("request_chunk", True)
              and len(self.timeline.md.epr_buf) >= self.timeline.md.epr_total > 0):
            buf = self.timeline.md.epr_buf
            self.words = [int.from_bytes(buf[i:i + 4], "little") for i in range(0, self.timeline.md.epr_total - 3, 4)]
        elif typ == "TX" and name in ("Request", "EPR_Request") and msg.get("rdo"):
            rdo = msg["rdo"]
            caps = self.timeline.md.caps
            pdo = caps[rdo["pos"] - 1] if 1 <= rdo["pos"] <= len(caps) else {}
            self.asked = (rdo.get("mv", pdo.get("mv")), rdo.get("ma", rdo.get("op_ma")))
        elif typ == "SINK" and ev.get("sink"):
            s = ev["sink"]
            if s["state"] == "ready" and s["pos"] and self.asked:
                self.held = self.asked
            elif s["state"] in ("failed", "idle") and not s["held"]:
                self.held = None


class Explorer(rig.Rig):
    def __init__(self, env, ids, out, epr, hz, names, seed, repeats, minutes, races, mid):
        super().__init__(env, ids, out, epr, hz, names)
        self.seed, self.repeats, self.minutes, self.races, self.mid = seed, repeats, minutes, races, mid
        self.rng = random.Random(seed + 1)   # the races; the walk has its own
        self.info = {"seed": seed, "repeats": None if minutes else repeats, "minutes": minutes, "races": races, "mid": mid,
                     "epr": epr, "covered": 0, "total": 0, "dropped": 0}
        self.level, self.tails, self.fails, self.next_lease = {}, {}, 0, 0.0
        self.recovered = set()
        self.left = {}             # units that left by themselves since the last step row

    def run_record(self, label, status, reason):
        return dict(super().run_record(label, status, reason), balance=dict(self.info))

    # -- one step --

    def settle(self):
        """Records until every port is quiet. -> (quiet, ms)."""
        start = self.env.now()
        while True:
            self.env.sleep(TICK_S)
            self.watch_ports()
            now = self.env.now()
            quiet = now - max([start, *(t.active for t in self.tails.values())]) >= STEADY_S
            dark = any(self.dark(u) for u in self.ports)
            if quiet and not dark and now - start >= MIN_SETTLE_S:
                return True, round((now - start) * 1000)
            if now - start >= MAX_SETTLE_S:
                return quiet, round((now - start) * 1000)

    def watch_ports(self):
        self.check()
        if self.env.now() >= self.next_lease:
            self.lease()
            self.next_lease = self.env.now() + rig.LEASE_S
        for unit, tail in self.tails.items():
            tail.poll()
            why, tail.left = tail.left, None
            if why and self.level.get(unit, "off") != "off":
                self.level[unit] = "off"
                self.detached.add(unit)
                self.left[unit] = why
                self.note(f"step {self.n}: {self.who(unit)} left the charger by itself ({why}); the walk goes on with it off")
            limit = ABORT_MV.get(self.meta[unit]["ceiling_mv"], min(ABORT_MV.values()))
            if tail.vmax > limit:
                raise rig.Failed(f"{self.who(unit)}: VBUS {tail.vmax / 1000:.2f} V is over the {limit / 1000:g} V abort limit")

    def dark(self, unit):
        v = self.tails[unit].vbus
        return self.level.get(unit, "off") != "off" and v is not None and v < balance.DARK_MV

    def words_for(self, unit, action):
        """The k2_remote words of an action; an ask picks from the list the K2 holds now."""
        if action == "attach":
            return self.attach_words(unit)
        if action == "release":
            return list(rig.BACK_TO_5V)
        if action == "detach":
            return ["reboot"] if unit in self.no_pd_detach else ["pd", "detach"]
        return ["pd", "request", str(self.choose(unit, self.args_for(action))), "--confirm"]

    def args_for(self, action):
        """Which offer an ask takes. With --epr the best one up to 20 V and the best above it are two states."""
        return {"mv": MID_MV} if action == "mid" else {"over_mv": SPR_MV} if action == "epr" else {"max_mv": SPR_MV} if self.epr else {}

    def did(self, unit, action):
        self.level[unit] = "idle" if action == "recover" else balance.after(self.level[unit], action)
        if action in ("attach", "recover"):
            self.detached.discard(unit)

    def step(self, unit, action, part, words=None):
        """One action, then settle. -> it went through."""
        self.n += 1
        step = {"unit": unit, "action": action, "args": {"part": part}, "settle_s": 0}
        if action == "mid":
            step.update(action="ask", args={"part": part, "mv": MID_MV})
        elif action == "epr":
            step.update(action="ask", args={"part": part, "epr": True})
        self.step_row(self.n, step, "sent")
        cmd, rc, extra = [], 1, {}
        try:
            try:
                if action == "detach":
                    cmd = [self.detach(unit)]
                elif words is None and action in ("ask", "mid", "epr"):
                    self.request(unit, self.args_for(action), cmd)
                elif words is None and action == "release":
                    self.back_to_5v(unit, cmd)
                else:
                    words = words or self.words_for(unit, "attach" if action == "recover" else action)
                    cmd = [" ".join(words)]
                    self.send(unit, *words)
                rc = 0
                self.did(unit, action)
                self.fails = 0
            except rig.Failed as e:
                if action not in ("ask", "mid", "epr", "reask", "release"):   # only a request may be turned down and the walk go on
                    raise
                self.note(f"step {self.n}: {e}" if action == "epr" else str(e))
                self.fails += action != "epr"   # a charger may refuse EPR for ever: the walk leaves that state out
                if self.fails >= FAILS:
                    raise
            quiet, ms = self.settle()
            extra = {"settled": quiet, "settle_ms": ms, **self.fell()}
            self.note_cables()
        finally:
            self.step_row(self.n, dict(step, **extra, **self.gone()), "done", cmd, rc)
        return rc == 0

    def fell(self):
        """Ports the charger took out of EPR mode, for the step's row, by what they hold now."""
        out = {}
        for unit, tail in self.tails.items():
            if self.level[unit] == "epr" and not tail.epr_mode:
                mv = (tail.held or (0,))[0] or 0
                self.level[unit] = out[unit] = "idle" if mv <= 5000 else "mid" if self.mid and mv == MID_MV else "max"
                self.in_epr.discard(unit)
                self.note(f"step {self.n}: {self.who(unit)} is out of EPR mode, at {mv / 1000:g} V")
        return {"fell": out} if out else {}

    def gone(self):
        """For the step's row: who left by itself during it."""
        left, self.left = self.left, {}
        return {"left": left} if left else {}

    def note(self, text):
        if text not in self.notes:
            self.notes.append(text)

    # -- what follows a step --

    def wants_reask(self, unit):
        """A port that holds its best offer asks again when the list's best is no longer what it holds."""
        level, tail = self.level[unit], self.tails[unit]
        if level not in ("max", "mid", "epr") or not tail.words:
            return None
        offer = []
        for pos, w in enumerate(tail.words, 1):
            pdo = pd_trace.decode_pdo(w)[0] if w else {}
            if pdo.get("kind") == "fixed":
                offer.append((pos, pdo["mv"], pdo["ma"]))
        try:
            pos = rig.pick_pdo(offer, self.args_for({"max": "ask"}.get(level, level)), self.meta[unit]["ceiling_mv"], self.epr)
        except rig.Failed:
            return None
        want = next((mv, ma) for p, mv, ma in offer if p == pos)
        return None if tail.held == want else ["pd", "request", str(pos), "--confirm"]

    def follow_up(self):
        for unit in self.ports:
            words = self.wants_reask(unit)
            if words:
                self.step(unit, "reask", "followup", words)
        for unit in self.ports:
            if self.dark(unit):
                self.recover(unit)

    def recover(self, unit):
        """A port in use went dark: wait, attach once more, then give up. One new attach per unit and run, so that two
        ports that take each other's supply end the run."""
        if self.wait(SUPPLY_S, lambda: (self.watch_ports(), not self.dark(unit))[1]):
            return
        if unit in self.recovered:
            raise rig.Failed(f"{self.who(unit)} lost its supply a second time")
        self.recovered.add(unit)
        self.env.say(f"{self.who(unit)} lost its supply: attaching once more")
        self.note(f"{self.who(unit)} lost its supply for {SUPPLY_S:g} s and was attached again")
        self.step(unit, "recover", "followup")
        if self.dark(unit):
            raise rig.Failed(f"{self.who(unit)} lost its supply and did not get it back after a new attach")

    # -- the walk --

    def state(self):
        return tuple(self.level[u] for u in self.ports)

    def progress(self, planner, started, what):
        done, total = planner.done(), planner.total()
        spent = self.env.now() - started
        if self.minutes:
            left = max(self.minutes * 60 - spent, 0)
            tail = f"{done} transitions, {left / 60:.1f} min left"
        else:
            tail = f"covered {done}/{total}, about {(total - done) * spent / max(done, 1) / 60:.1f} min left"
        self.env.say(f"step {self.n} {what}; {tail}")

    def body(self):
        units = list(self.ports)
        self.level = {u: "off" for u in units}
        self.tails = {u: Tail(self.out / u) for u in units}
        started = self.env.now()
        self.start_detached()
        planner = balance.Planner(len(units), self.mid, None if self.minutes else self.repeats, self.seed, self.epr)
        self.info.update(total=0 if self.minutes else planner.total())
        # a time limit keeps room for the races at the end
        deadline = started + self.minutes * 60 - self.races * balance.EST_S["race"] if self.minutes else None
        while not (deadline and self.env.now() >= deadline):
            path = planner.path(self.state())
            if not path:
                break
            for i, action in path:
                if deadline and self.env.now() >= deadline:
                    break
                before, unit = self.state(), units[i]
                if action == "epr" and not (self.tails[unit].words and self.tails[unit].words[0] & rig.EPR_BIT):
                    planner.shut(before, i, action)
                    self.dropped(planner)
                    self.env.say(f"{unit}: no EPR offered here, so the walk leaves it out")
                    break
                went = self.step(unit, action, "cover")
                planner.took(before, i, action)   # a refused ask was tried: it is not tried for ever
                if action == "epr" and not went:
                    planner.shut(before, i, action)
                elif went and self.state() != balance.apply(before, i, action) and not self.gone_now(before, i, action):
                    planner.went(before, i, action, self.state())
                self.dropped(planner)
                self.follow_up()
                self.info["covered"] = planner.done()
                self.progress(planner, started, f"{unit} {action}" + ("" if went else " (refused)"))
                self.save()
                if self.state() != balance.apply(before, i, action):
                    break
        for k in range(1, self.races + 1):
            if self.minutes and self.env.now() >= started + self.minutes * 60:
                break
            if not self.race(k):
                break
            self.follow_up()
            self.save()

    def dropped(self, planner):
        self.info.update(dropped=planner.dropped, total=0 if self.minutes else planner.total(), covered=planner.done())

    def gone_now(self, before, i, action):
        """A port is off that the step did not detach: it left by itself, which says nothing about the walk."""
        return any(b != "off" and s == "off" and not (k == i and action == "detach") for k, (b, s) in enumerate(zip(before, self.state())))

    def race(self, k):
        """Two actions on two ports, a random gap apart. -> False when there are not two ports to race."""
        units = list(self.ports)
        if len(units) < 2:
            return False
        first, second = self.rng.sample(units, 2)
        acts, words = [], []
        gap = round(self.rng.uniform(0, 1500))
        for unit in (first, second):
            can = balance.actions(self.level[unit], self.mid)   # EPR mode takes two commands: a race neither enters nor leaves it
            action = self.rng.choice([a for a in can if self.level[unit] != "epr" or a == "detach"])
            try:
                words.append(self.words_for(unit, action))
            except rig.Failed as e:
                self.note(f"race {k} skipped: {e}")
                return True
            acts.append({"unit": unit, "action": action})
        self.env.say(f"race {k}/{self.races}: {first} {acts[0]['action']}, then {second} {acts[1]['action']} after {gap} ms")
        self.n += 1
        step = {"unit": None, "action": "race", "settle_s": 0,
                "args": {"part": "race", "first": acts[0], "second": acts[1], "gap_ms": gap}}
        self.step_row(self.n, step, "sent")
        rc, extra, reboots, refused = 1, {}, [], []
        try:
            for i, (a, w) in enumerate(zip(acts, words)):
                if w == ["pd", "detach"]:
                    self.unsure.add(a["unit"])
                elif w == ["reboot"]:
                    reboots.append((a["unit"], self.reboot_begins(a["unit"], i * gap / 1000.0)))
            self.sent = True
            results = self.env.pair(self.ports[first], words[0], self.ports[second], words[1], gap / 1000.0)
            for a, w, (code, _, err) in zip(acts, words, results):
                if not code:
                    self.did(a["unit"], a["action"])
                    self.fails = 0
                elif code == rig.REFUSED_RC or a["action"] in ("ask", "mid", "release"):
                    self.note(f"race {k}: {self.who(a['unit'])}: `{' '.join(w)}` turned down: exit {code} {err}".rstrip())
                    refused.append(a["unit"])
                    self.fails += 1
                else:
                    raise rig.Failed(f"{self.who(a['unit'])}: `{' '.join(w)}` failed: exit {code} {err}".rstrip())
            for unit, ask in reboots:
                if unit in refused:   # no reboot came of it
                    self.asked.remove(ask)
                    self.unsure.discard(unit)
                else:
                    self.reboot_ends(unit, ask)
            for a in acts:
                if a["action"] == "detach":
                    if a["unit"] not in refused:
                        self.detached.add(a["unit"])
                    self.unsure.discard(a["unit"])
            if self.fails >= FAILS:
                raise rig.Failed(f"the K2s refused {self.fails} actions in a row, the last in race {k}")
            rc = 0
            quiet, ms = self.settle()
            extra = {"settled": quiet, "settle_ms": ms, **self.fell(), **({"refused": refused} if refused else {})}
            self.note_cables()
        finally:
            self.step_row(self.n, dict(step, **extra, **self.gone()), "done", [" ".join(w) for w in words], rc)
        return True


def describe(units, mid, repeats, minutes, races, seed, epr=False):
    """The plan and how long it takes, said before anything starts."""
    head = f"seed {seed}: {units} ports, states {', '.join(balance.levels(mid, epr))}"
    if minutes:
        return [f"{head}; {minutes:g} min, of which the last {races * balance.EST_S['race'] / 60:.1f} min are {races} races"]
    out = []
    for alone in (False, True) if epr else (False,):
        walk = balance.plan(units, mid, repeats, seed, epr, alone)
        pd, reboot = (balance.estimate_s(walk, races, d) / 60 for d in ("detach", "reboot"))
        size = f"{walk['transitions']} transitions x {repeats} = {walk['steps']} steps, then {races} races"
        out += [f"with EPR offered only to a port that is alone in use: {size}" if alone else
                f"{head}; {'with EPR offered in every state: ' if epr else ''}{size}",
                f"about {pd:.0f} min with `pd detach`, {reboot:.0f} min where a detach needs a reboot"]
    return out


def seed_now():
    return int(time.time()) % 100000
