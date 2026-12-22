#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Yaraslau Furman
"""How a multi-port charger re-balances: the walk `k2_rig.py balance` takes, and the analysis of a recording. Pure code:
no K2, no files. analyse(data, rows) reads what k2_rig.collect() made (rig.json and the rows of rig.jsonl) and returns
balance.json; report_lines() words it for report.md.
"""
import bisect
import itertools
import random
from collections import Counter

# ---- port states and the walk -----------------------------------------------------------------------

LEVEL_WORDS = {"off": "off", "idle": "idle at 5 V", "mid": "holding 9 V", "max": "holding its best offer", "epr": "holding its best EPR offer"}
BEST = ("max", "epr")    # the levels of a port that asked for all it can get, without and with EPR
# what one action costs on the bench, in seconds: the command, then the adaptive settle
EST_S = {"attach": 4.5, "ask": 3.0, "mid": 3.0, "epr": 5.0, "release": 3.0, "detach": 3.0, "reboot": 10.0, "race": 7.0, "start": 6.0, "end": 5.0}


def levels(mid, epr=False):
    return ("off", "idle") + (("mid",) if mid else ()) + ("max",) + (("epr",) if epr else ())


def actions(level, mid=False, epr=False):
    """The actions a port in this state can take: attach, ask (its best offer; with epr the best up to 20 V), mid (9 V),
    epr (its best offer above 20 V; from 5 V only), release, detach."""
    return {"off": ["attach"], "idle": ["ask"] + (["mid"] if mid else []) + (["epr"] if epr else []) + ["detach"],
            "mid": ["ask", "release", "detach"], "max": ["release"] + (["mid"] if mid else []) + ["detach"],
            "epr": ["release", "detach"]}[level]


def after(level, action):
    return {"attach": "idle", "ask": "max", "mid": "mid", "epr": "epr", "release": "idle", "detach": "off"}.get(action, level)


def apply(state, unit, action):
    return state[:unit] + (after(state[unit], action),) + state[unit + 1:]


class Planner:
    """The next transition is the least visited one; the shortest path leads to it; ties go by the seeded RNG.
    repeats = None: no end (a time limit ends the run). What the charger does not allow is taken out as the walk meets it:
    shut() a transition it does not offer, went() one that ended in another state. States only those led to go with them."""

    def __init__(self, units, mid, repeats, seed, epr=False):
        self.units, self.mid, self.repeats, self.epr = units, mid, repeats, epr
        self.rng = random.Random(seed)
        self.counts = {(s, i, a): 0 for s in itertools.product(levels(mid, epr), repeat=units)
                       for i in range(units) for a in actions(s[i], mid, epr)}
        self.closed, self.leads = set(), {}
        self.dropped = 0           # transitions taken out

    def _to(self, state, i, a):
        return self.leads.get((state, i, a)) or apply(state, i, a)

    def _prune(self):
        start = ("off",) * self.units
        seen, todo = {start}, [start]
        while todo:
            s = todo.pop()
            for i in range(self.units):
                for a in actions(s[i], self.mid, self.epr):
                    t = self._to(s, i, a)
                    if (s, i, a) not in self.closed and t not in seen:
                        seen.add(t)
                        todo.append(t)
        kept = {k: n for k, n in self.counts.items() if k[0] in seen and k not in self.closed}
        self.dropped += len(self.counts) - len(kept)
        self.counts = kept

    def shut(self, state, i, a):
        self.closed.add((state, i, a))
        self._prune()

    def went(self, state, i, a, to):
        if (state, i, a) in self.counts and self._to(state, i, a) != to:
            self.leads[(state, i, a)] = to
            self._prune()

    def total(self):
        """transitions times repeats"""
        return len(self.counts) * (self.repeats or 1)

    def done(self):
        return sum(min(c, self.repeats or 1) for c in self.counts.values())

    def took(self, state, unit, action):
        if (state, unit, action) in self.counts:
            self.counts[(state, unit, action)] += 1

    def _next(self, state):
        out = [(i, a) for i in range(self.units) for a in actions(state[i], self.mid, self.epr) if (state, i, a) not in self.closed]
        self.rng.shuffle(out)
        return out

    def path(self, state):
        """-> [(unit, action), ...] ending in a least visited transition; [] when every one has had its repeats."""
        least = min(self.counts.values())
        if self.repeats is not None and least >= self.repeats:
            return []
        frontier, seen = [(state, [])], {state}
        while frontier:
            here = [(p, i, a) for s, p in frontier for i, a in self._next(s) if self.counts.get((s, i, a)) == least]
            if here:
                p, i, a = self.rng.choice(here)
                return p + [(i, a)]
            grown = []
            for s, p in frontier:
                for i, a in self._next(s):
                    t = self._to(s, i, a)
                    if t not in seen:
                        seen.add(t)
                        grown.append((t, p + [(i, a)]))
            frontier = grown
        return []


def plan(units, mid, repeats, seed, epr=False, alone=False):
    """The walk from all ports off, without a K2: -> {"transitions", "steps", "actions": Counter}. alone = a charger that
    offers EPR only to a port that is alone in use."""
    p, state, count = Planner(units, mid, repeats, seed, epr), ("off",) * units, Counter()
    for s, i, a in list(p.counts) if alone else ():
        if a == "epr" and any(x != "off" for k, x in enumerate(s) if k != i):
            p.shut(s, i, a)
    while True:
        path = p.path(state)
        if not path:
            return {"transitions": len(p.counts), "steps": sum(count.values()), "actions": count}
        for i, a in path:
            p.took(state, i, a)
            state = apply(state, i, a)
            count[a] += 1


def estimate_s(walk, races, detach="detach"):
    """Seconds for a plan() and its races. detach: "detach" (pd detach) or "reboot"."""
    s = sum(EST_S[detach if a == "detach" else a] * n for a, n in walk["actions"].items())
    return EST_S["start"] + s + races * (EST_S["race"] + (EST_S[detach] - EST_S["detach"]) / 3) + EST_S["end"]


# ---- reading a recording ----------------------------------------------------------------------------

DARK_MV = 4000           # VBUS under this = the port is dark
LEVEL_MV, LEVEL_PART = 500, 0.05   # a VBUS move beyond both is an effect
DIP_MV, DIP_PART = 300, 0.025      # VBUS this far down that comes back is a dip (readings wander 0.1 V at 20 V)
TRACE_GATE_MS = 50.0     # the K2 records a VBUS change at most this often: the resolution of a cut's length
LOG_RES_MS = 1.0
CLUSTER_S = 1.5          # a quiet gap this long ends one change made by hand
BIG = float("inf")
DIP = "a VBUS dip, no new list"
LEFT_LOG = "[PD] Contract released: Rd off"   # the K2 takes itself off the charger: nobody held the contract for 30 s
METHODS = ("nothing", DIP, "new list, contract kept", "new list, contract changed", "VBUS moved, no new list", "supply cut",
           "supply cut, Rp gone", "Hard Reset")   # worst last


def _v(mv):
    return f"{mv / 1000:g} V"


def whole(w):
    """Watts as every sentence says them: whole, half up (as the page's script rounds)."""
    return f"{int(w + 0.5)} W"


def contract_text(c):
    if not c:
        return "none"
    return " ".join(filter(None, (_v(c["mv"]) if c.get("mv") else "", f"{c['ma'] / 1000:g} A" if c.get("ma") else ""))) or f"PDO {c.get('pos')}"


def stats(values):
    """Median and range, never a mean alone; every value is kept."""
    v = sorted(x for x in values if x is not None)
    if not v:
        return None
    mid = len(v) // 2
    median = v[mid] if len(v) % 2 else (v[mid - 1] + v[mid]) / 2
    return {"n": len(v), "median": round(median, 1), "min": round(v[0], 1), "max": round(v[-1], 1), "values": [round(x, 1) for x in values if x is not None]}


def span_text(s, unit="ms"):
    """"620 ms (600 to 640, n=3)"; seconds from 2000 ms on."""
    if not s:
        return "not seen"
    k, u = (1000.0, "s") if unit == "ms" and s["median"] >= 2000 else (1.0, unit)
    f = lambda x: f"{x / k:.3g}" if k != 1 else f"{x:.0f}"
    rng = f"{f(s['min'])} to {f(s['max'])}, " if s["n"] > 1 and s["max"] > s["min"] else ""
    return f"{f(s['median'])} {u} ({rng}n={s['n']})"


class Unit:
    """One unit's rows and events, sorted by time, for windows."""

    def __init__(self, name, meta, rows, events):
        self.name, self.meta = name, meta
        self.events = [e for e in events if e["unit"] == name]
        self.rows = [r for r in rows if r.get("unit") == name and r["kind"] != "event"]
        self.et = [e["t"] for e in self.events]
        self.rt = [r["t"] for r in self.rows]
        self.volts = []   # (t, mv, "trace" or "power", the window's span ms, the window's min mv)
        for r in self.rows:
            if r["kind"] == "trace" and r.get("mv") is not None:
                self.volts.append((r["t"], r["mv"], "trace", 0, r["mv"]))
            elif r["kind"] == "power" and r.get("valid", True) and r.get("vbus_mv") is not None:
                self.volts.append((r["t"], r["vbus_mv"], "power", r.get("span_ms", 0), r.get("vbus_min", r["vbus_mv"])))
        self.volts.sort()
        self.vt = [v[0] for v in self.volts]

    def rows_in(self, a, b):
        return self.rows[bisect.bisect_left(self.rt, a):bisect.bisect_left(self.rt, b)]

    def events_in(self, a, b):
        return self.events[bisect.bisect_left(self.et, a):bisect.bisect_left(self.et, b)]

    def volts_in(self, a, b):
        return self.volts[bisect.bisect_left(self.vt, a):bisect.bisect_left(self.vt, b)]

    def level_before(self, t):
        i = bisect.bisect_left(self.vt, t)
        return self.volts[i - 1][1] if i else None

    def contract_at(self, t):
        for e in reversed(self.events[:bisect.bisect_left(self.et, t)]):
            if e["event"] in ("contract_made", "contract_changed", "contract_kept"):
                return {k: e.get(k) for k in ("pos", "mv", "ma")}
            if e["event"] in ("contract_dropped", "reboot"):
                return None
        return (self.meta.get("initial") or {}).get("contract")

    def offers_at(self, t):
        """-> (offer texts, offered W, EPR-capable bit or None) of the newest list before t, or None."""
        for e in reversed(self.events[:bisect.bisect_left(self.et, t)]):
            if e["event"] == "offers":
                return (tuple(e["new"]), e["new_w"], e.get("epr_bit"), bool(e.get("epr_mode")))
        first = self.meta.get("initial") or {}
        return (tuple(first["offer"]), first.get("offer_w", 0), None, False) if first.get("offer") else None


def dark_of(u, trigger, end):
    """How long VBUS stayed under 4 V after trigger: {"ms", "res_ms", "open"}; ms None with "max_ms" = a dip the samples
    saw but whose length nothing bounds closer. None = not dark, or dark already."""
    pre = u.level_before(trigger)
    if pre is None or pre < DARK_MV:
        return None
    total, since, res, last, dip, first = 0.0, None, TRACE_GATE_MS, trigger, None, None
    for t, mv, src, span, low in u.volts_in(trigger, end):
        if first is None and min(mv, low) < DARK_MV:
            first = t   # when the cut began, as far as the samples say
        if since is None and mv < DARK_MV:
            since, res = t, TRACE_GATE_MS if src == "trace" else max(span, 20.0)
        elif since is not None and mv >= DARK_MV:
            total, since = total + (t - since) * 1000, None
            res = max(res, TRACE_GATE_MS if src == "trace" else max(span, 20.0))
        elif since is None and low < DARK_MV:
            dip = max(dip or 0, span or 20)
        last = t
    if since is not None:
        total += (end - since) * 1000 if end != BIG else (last - since) * 1000
        return {"ms": round(total), "res_ms": res, "open": True, "at": first}
    if total:
        return {"ms": round(total), "res_ms": res, "open": False, "at": first}
    return {"ms": None, "max_ms": round(dip), "res_ms": dip, "open": False, "at": first} if dip else None


def _sample_ms(src, span):
    """How close one sample places a VBUS level in time: the trace records a change at most every 50 ms."""
    return TRACE_GATE_MS if src == "trace" else max(span, 20.0)


def dip_of(u, trigger, until):
    """VBUS that went down after trigger and came back, without going under 4 V: {"low_mv", "at_ms" (after the
    trigger), "ms" (how long, all of them), "max_ms", "res_ms"}; ms None with "max_ms" = only a window's minimum saw
    it. A level that stays down is no dip, and what goes under 4 V before it came back belongs to the cut."""
    level = u.level_before(trigger)
    if level is None or level < DARK_MV:
        return None
    floor = level - max(DIP_MV, level * DIP_PART)
    since, at, low_mv, total, res, hidden = None, None, None, 0.0, 0.0, 0.0
    for t, mv, src, span, low in u.volts_in(trigger, until):
        if min(mv, low) < DARK_MV:
            break
        if mv < floor:
            if since is None:
                since, res = t, max(res, _sample_ms(src, span))
        elif since is not None:
            total, since, res = total + (t - since) * 1000, None, max(res, _sample_ms(src, span))
        elif low < floor:
            hidden = max(hidden, _sample_ms(src, span))   # between two readings at the level: only the minimum saw it
        else:
            continue
        at = t if at is None else at
        low_mv = min(low, mv, level if low_mv is None else low_mv)
    if not total and not hidden:
        return None
    return {"low_mv": low_mv, "at_ms": round(max(at - trigger, 0) * 1000), "ms": round(total) if total else None,
            "max_ms": None if total else round(hidden), "res_ms": round(res or hidden)}


def moved_at(u, trigger, end, level):
    """The first sample that left the level for good, or went up and out of it: a dip that came back is not one."""
    th = max(LEVEL_MV, level * LEVEL_PART)
    seen = u.volts_in(trigger, end)
    stays = bool(seen) and level - seen[-1][1] > th
    return next((t for t, mv, _, _, low in seen if mv - level > th or (stays and level - low > th)), None)


def _rx(r, name):
    """A received PD message of this name (the trace line's third word; its notes may name other messages)."""
    return r["kind"] == "trace" and r.get("type") == "RX" and r.get("text", "").split()[2:3] == [name]


def effects(u, trigger, end, attached_before, attached_after, own, slack):
    """What one unit saw in [trigger, end). own = the action was this unit's: "attach", "ask", ... or None."""
    events, rows = u.events_in(trigger - slack, end), u.rows_in(trigger - slack, end)
    before, offers0 = u.contract_at(trigger - slack), u.offers_at(trigger - slack)
    after_c = u.contract_at(end) if attached_after else None
    offers1 = u.offers_at(end) if attached_after else None
    out = {"role": "self" if own else "other", "contract_before": before if attached_before else None, "contract_after": after_c,
           "w_before": offers0[1] if offers0 and attached_before else None, "w_after": offers1[1] if offers1 else None,
           "offers_before": list(offers0[0]) if offers0 and attached_before else None,
           "offers_after": list(offers1[0]) if offers1 else None,
           "epr_before": offers0[2] if offers0 and attached_before else None, "epr_after": offers1[2] if offers1 else None,
           "epr_mode_before": bool(offers0 and attached_before and offers0[3]), "epr_mode_after": bool(offers1 and offers1[3]), "react_ms": None, "renegotiate_ms": None, "total_ms": None,
           "dark_ms": None, "dark_res_ms": None, "dark_max_ms": None, "dark_open": False, "vbus_min_mv": None,
           "dip": None, "taken_away": False, "level_gone": False}
    if not attached_before and not own:
        out["method"] = "not in use"
        return out
    lows = [v[4] for v in u.volts_in(trigger, end)]
    out["vbus_min_mv"] = min(lows) if lows and attached_before else None
    firsts = []
    # an EPR list is a new list to a port in EPR mode; in SPR mode it is only read
    caps = next((r["t"] for r in rows if _rx(r, "Source_Capabilities")
                 or (out["epr_mode_before"] and _rx(r, "EPR_Source_Capabilities"))), None)
    reset = next((e["t"] for e in events if e["event"] == "hard_reset"), None)
    gone = next((e["t"] for e in events if e["event"] == "detached"), None)
    level = u.level_before(trigger)
    dark = dark_of(u, trigger, end) if attached_before and own != "detach" else None
    contract = [e for e in events if e["event"] in ("contract_made", "contract_changed", "contract_dropped", "contract_kept")]
    # a new list, a Hard Reset or a cut is the reaction; VBUS moving before it is not
    firsts = [t for t in (caps, reset, gone if own != "detach" else None, dark["at"] if dark else None) if t is not None]
    if level is not None and (own or not firsts):
        moved = moved_at(u, trigger, end, level)
        firsts += [] if moved is None else [moved]
    if own:
        firsts += [e["t"] for e in contract] + [e["t"] for e in events if e["event"] in ("attached", "vbus_back")]
    elif not firsts:
        firsts += [e["t"] for e in contract if e["event"] == "contract_dropped"]
    first = min(firsts) if firsts else None
    if dark:
        out.update(dark_ms=dark["ms"], dark_res_ms=dark["res_ms"], dark_max_ms=dark.get("max_ms"), dark_open=dark["open"])
    if attached_before and own != "detach":
        out["dip"] = dip_of(u, trigger, end)
    if own == "detach":
        out["method"] = "own detach"
        return out
    if first is not None:
        out["react_ms"] = round(max(first - trigger, 0) * 1000, 1)
        held = [e["t"] for e in contract if e["event"] in ("contract_made", "contract_changed") and e["t"] >= first]
        if held:
            done = held[-1]
        else:
            done = next((e["t"] for e in contract if e["event"] == "contract_kept" and e["t"] >= first), None)
            if done is None:
                done = next((r["t"] for r in rows if _rx(r, "PS_RDY") and r["t"] >= first), None)
        if done is not None:
            out["renegotiate_ms"] = round((done - first) * 1000, 1)
        out["total_ms"] = round(out["react_ms"] + (out["renegotiate_ms"] or 0), 1)
    changed = attached_before and attached_after and (before or {}) != (after_c or {}) and \
        any((before or {}).get(k) != (after_c or {}).get(k) for k in ("mv", "ma"))
    if reset is not None:
        method = "Hard Reset"
    elif dark:
        method = "supply cut, Rp gone" if gone is not None else "supply cut"
    elif own:
        method = f"own {own}"
    elif first is None:
        method = DIP if out["dip"] else "nothing"
    elif caps is None:
        method = "VBUS moved, no new list"
    else:
        method = "new list, contract changed" if changed else "new list, contract kept"
    out["method"] = method
    if not own and before and (before.get("mv") or 0) > 5000:
        fixed = {_split_offer(o)[0] for o in out["offers_after"] or ()}
        out["level_gone"] = bool(after_c and after_c.get("mv") and after_c["mv"] != before["mv"] and f"fixed {_v(before['mv'])}" not in fixed)
        out["taken_away"] = not after_c or (after_c.get("mv") or 0) < before["mv"] or (after_c.get("ma") or 0) < (before.get("ma") or 0)
    return out


def command_lag(steps, units):
    """-> (seconds from a step's start on the PC to the K2 acting on it, its spread ms), from the attach steps."""
    seen = []
    for s in steps:
        if s["action"] == "attach" and s["unit"] in units:
            r = next((r for r in units[s["unit"]].rows_in(s["t"], s["t"] + 5)
                      if r["kind"] == "log" and r.get("text", "").startswith("[RMT] pd attach ")), None)
            if r:
                seen.append(r["t"] - s["t"])
    if not seen:
        return 0.2, 200.0
    seen.sort()
    return seen[len(seen) // 2], max(20.0, round((seen[-1] - seen[0]) * 1000))


def trigger_of(u, action, t, end, lag):
    """The K2's own moment of the cause -> (t, source, resolution ms)."""
    rows = u.rows_in(t - 0.05, end)
    if action == "attach":
        for r in rows:
            if r["kind"] == "log" and r.get("text", "").startswith("[PD] Rd on"):
                return r["t"], "Rd on", LOG_RES_MS
        for e in u.events_in(t - 0.05, end):
            if e["event"] == "attached":
                return e["t"], "CC attached", 0.1
    elif action == "detach":
        for r in rows:
            if r["kind"] == "trace" and r.get("mark") and r["mark"][:2] == [10, 1]:
                return r["t"], "Rd off", 0.1
            if r["kind"] == "log" and r.get("text", "").startswith(("[PD] detach by command at", "[RMT] pd detach")):
                return r["t"], "Rd off", LOG_RES_MS
    else:
        if action == "epr":
            for r in rows:
                if r["kind"] == "trace" and r.get("type") == "TX" and "EPR_Mode Enter" in r.get("text", ""):
                    return r["t"], "EPR mode asked", 0.1
        for e in u.events_in(t - 0.05, end):
            if e["event"] == "request":
                return e["t"], "Request sent", 0.1
    return t + lag[0], "estimated from the command", lag[1]


# ---- the analysis -----------------------------------------------------------------------------------

def cause_text(names, unit, action):
    verb = {"attach": "attaches", "ask": "asks its best", "mid": "asks 9 V", "epr": "asks its best EPR offer", "release": "releases", "detach": "detaches",
            "reask": "asks again", "recover": "attaches again"}.get(action, action)
    return f"{names[unit]} {verb}"


def _action_of(step):
    if step["action"] == "ask":
        args = step.get("args") or {}
        return "epr" if args.get("epr") else "mid" if args.get("mv") == 9000 else "ask"
    return step["action"]


def _walk(data, units):
    """The steps as transitions: what was done, and each unit's port state before and after."""
    order = list(units)
    state = {u: "off" for u in order}
    steps = data.get("steps", [])
    out = []
    for i, s in enumerate(steps):
        end = steps[i + 1]["t"] if i + 1 < len(steps) else data.get("duration_s", BIG) + 1
        action, args = s["action"], s.get("args") or {}
        if action == "start":
            continue
        if action == "cleanup":
            break
        base = {"n": s["n"], "t": s["t"], "end": end, "before": dict(state), "settled": s.get("settled", True),
                "failed": bool(s.get("rc"))}
        if action == "watch" or action == "prompt":
            events = sorted((e for u in units.values() for e in u.events_in(s["t"], end) if e["event"] != "epr_list"),
                            key=lambda e: e["t"])
            clusters = []
            for e in events:
                if not clusters or e["t"] - clusters[-1][-1]["t"] > CLUSTER_S:
                    clusters.append([])
                clusters[-1].append(e)
            what = "outside" if action == "watch" else "by hand"
            if action == "prompt":
                state[s["unit"]] = "off" if args.get("do") == "unplug" else "idle"
                clusters = [events] if events else []
            for k, c in enumerate(clusters):
                stop = clusters[k + 1][0]["t"] if k + 1 < len(clusters) else end
                out.append(dict(base, t=c[0]["t"], end=stop, part="outside", actions=[], after=dict(state), what=what))
            continue
        refused = []
        if action == "race":
            asked = [(a["unit"], a["action"]) for a in (args.get("first"), args.get("second")) if a]
            refused = [(u, a) for u, a in asked if u in (s.get("refused") or ())]
            acts = [x for x in asked if x not in refused]
            part = "race"
            if not acts:   # the K2s refused both: nothing happened
                continue
        elif action in ("attach", "ask", "release", "detach", "reask", "recover"):
            acts, part = [(s["unit"], _action_of(s))], "followup" if action in ("reask", "recover") else "cover"
            if acts[0][1] == "ask" and any(e["event"] == "request" and (e.get("mv") or 0) > 20000
                                           for e in units[s["unit"]].events_in(s["t"], end)):
                acts = [(s["unit"], "epr")]   # a scenario's ask takes the highest offer of the list
        else:
            continue
        if not base["failed"] or part == "race":
            for u, a in acts:
                state[u] = "idle" if a == "recover" else after(state[u], a)
        fell = {u: level for u, level in (s.get("fell") or {}).items() if state.get(u, "off") != "off"}
        state.update(fell)   # the charger took EPR from the port: it holds less than it asked for
        left = dict(s.get("left") or {})
        for u in order:   # and as the recording has it, for scenarios and older runs
            if state[u] != "off":
                why = next((r["text"] for r in units[u].rows_in(s["t"], end)
                            if r["kind"] == "log" and r.get("text", "").startswith(LEFT_LOG)), None)
                if why:
                    left.setdefault(u, why.removeprefix("[PD] "))
        if left:   # a K2 took its own Rd off: it is off from here, and what this step shows is not the cause's alone
            state.update({u: "off" for u in left})
            base["failed"] = True
        base["left"], base["fell"] = left, fell
        out.append(dict(base, part=part, actions=acts, refused=refused, after=dict(state), gap_ms=args.get("gap_ms")))
    return out


def _transitions(data, units, names):
    lag = command_lag(data.get("steps", []), units)
    slack = data.get("sync_pair_ms", 0) / 1000.0
    out = []
    for w in _walk(data, units):
        t = {k: w[k] for k in ("n", "part", "settled", "failed")}
        t["left"], t["fell"] = w.get("left", {}), w.get("fell", {})
        t.update(before=w["before"], after=w["after"], t=w["t"])
        acts = w["actions"]
        t.update(times={}, refused=[list(x) for x in w.get("refused", ())])
        if not acts:   # made by hand: the first thing any unit saw starts the clock
            t.update(cause=w["what"], actor=None, action=w["what"], t_trigger=w["t"], trigger_src="first effect seen",
                     trigger_res_ms=data.get("sync_pair_ms", 0))
        else:
            unit, action = acts[0]
            found = {}
            for u, a in acts:
                kind = "ask" if a in ("mid", "reask") else "epr" if a == "epr" else "attach" if a == "recover" else a
                found[u] = trigger_of(units[u], kind, w["t"], w["end"], lag)
                t["times"][u] = [a, round(found[u][0], 4)]
            at, src, res = found[unit]
            cause = " and ".join([cause_text(names, u, a) for u, a in acts]
                                 + [f"{cause_text(names, u, a)} (refused)" for u, a in w.get("refused", ())])
            if w["part"] == "race":
                cause = f"race: {cause}, {w.get('gap_ms') or 0:.0f} ms apart"
            t.update(cause=cause, actor=unit, action=action, t_trigger=round(at, 4), trigger_src=src, trigger_res_ms=res)
        own = {u: a for u, a in acts}
        t["units"] = {}
        for name, u in units.items():
            mine = own.get(name)
            mine = {"mid": "request", "ask": "request", "epr": "request", "reask": "request", "recover": "attach"}.get(mine, mine)
            e = effects(u, t["t_trigger"], w["end"], w["before"][name] != "off" or not acts, w["after"][name] != "off" or not acts,
                        mine, slack if name != t["actor"] else 0.002)
            e["res_ms"] = LOG_RES_MS if name == t["actor"] else data.get("sync_pair_ms", 0)
            t["units"][name] = e
        t["end"] = None if w["end"] == BIG else round(w["end"], 4)
        out.append(t)
    return out, lag


def _offer_key(obs):
    return tuple(sorted((u, tuple(o["offers"]) if o else None) for u, o in obs.items()))


def _observations(transitions, names):
    """What each port showed in each state: at the end of a transition, after its follow-ups."""
    out, attached = [], []
    for i, t in enumerate(transitions):
        if t["part"] != "outside":
            for u in names:
                if t["after"][u] == "off" and u in attached:
                    attached.remove(u)
                elif t["after"][u] != "off" and u not in attached:
                    attached.append(u)
        if i + 1 < len(transitions) and transitions[i + 1]["part"] == "followup":
            continue
        obs = {}
        for u in names:   # None: the port is off, or showed no list
            e = t["units"][u]
            on = t["after"][u] != "off" or t["part"] == "outside"
            obs[u] = {"w": e["w_after"], "offers": e["offers_after"]} if on and e["offers_after"] is not None else None
        path = [x["cause"] for x in transitions[max(0, i - 2):i + 1]]
        state = None if t["part"] == "outside" else tuple(t["after"][u] for u in names)
        k = i   # a follow-up's end belongs to the step or race that asked for it
        while k and transitions[k]["part"] == "followup":
            k -= 1
        o = transitions[k]
        out.append({"n": o["n"], "part": o["part"], "state": state, "obs": obs, "path": path, "order": list(attached),
                    "settled": t["settled"], "failed": o["failed"], "index": k, "end": i})
    return out


def _complete(o):
    """every port in use showed a list"""
    return o["state"] is not None and all((o["state"][k] == "off") == (v is None) for k, v in enumerate(o["obs"].values()))


def state_text(names, state):
    on = [f"{names[u]} {LEVEL_WORDS[s]}" for u, s in zip(names, state) if s != "off"]
    return ", ".join(on) or "all ports free"


def watts_text(names, obs):
    on = [f"{names[u]} {whole(o['w'])}" for u, o in obs.items() if o]
    return ", ".join(on) or "all ports free"


def _states(observations, names):
    seen = {}
    for o in observations:
        if not _complete(o) or o["part"] == "race" or o["failed"]:
            continue
        s = seen.setdefault(o["state"], {"state": o["state"], "visits": 0, "variants": {}})
        s["visits"] += 1
        v = s["variants"].setdefault(_offer_key(o["obs"]), {"obs": o["obs"], "n": 0, "paths": [], "steps": [], "settled": True})
        v["n"] += 1
        v["steps"].append(o["n"])
        v["settled"] &= o["settled"]
        if o["path"] not in v["paths"]:
            v["paths"].append(o["path"])
    out = []
    for state in sorted(seen):
        s = seen[state]
        variants = sorted(s["variants"].values(), key=lambda v: -v["n"])
        out.append({"key": ",".join(state), "ports": dict(zip(names, state)), "text": state_text(names, state), "visits": s["visits"],
                    "consistent": len(variants) == 1,
                    "variants": [{"w": {u: (o or {}).get("w") for u, o in v["obs"].items()}, "text": watts_text(names, v["obs"]),
                                  "offers": {u: (o or {}).get("offers") for u, o in v["obs"].items()}, "n": v["n"],
                                  "paths": v["paths"][:4], "steps": v["steps"], "settled": v["settled"]} for v in variants]})
    return out


def _splits(observations, names):
    """States with the same offers are one split."""
    splits, where = [], {}
    for o in observations:
        if not (_complete(o) or (o["state"] is None and any(o["obs"].values()))) or o["part"] == "race" or o["failed"]:
            continue
        key = _offer_key(o["obs"])
        if key not in where:
            where[key] = len(splits)
            splits.append({"id": len(splits), "label": watts_text(names, o["obs"]),
                           "in_use": sum(1 for v in o["obs"].values() if v),
                           "w": {u: (v or {}).get("w") for u, v in o["obs"].items()},
                           "offers": {u: (v or {}).get("offers") for u, v in o["obs"].items()}, "states": [], "n": 0})
        s = splits[where[key]]
        s["n"] += 1
        text = state_text(names, o["state"]) if o["state"] is not None else f"after step {o['n']}"
        if text not in s["states"] and len(s["states"]) < 12:
            s["states"].append(text)
    labels = Counter(s["label"] for s in splits)
    nth = Counter()
    for s in splits:
        if labels[s["label"]] > 1:   # the same watts from different lists
            nth[s["label"]] += 1
            s["label"] += f" (list {nth[s['label']]})"
    return splits, where


def _worst(t):
    """The other port the change hit hardest -> (unit, effect), or the actor's own when no other was in use."""
    others = [(u, e) for u, e in t["units"].items() if e["role"] == "other" and e["method"] in METHODS and e["method"] != "nothing"]
    if others:
        return max(others, key=lambda x: (METHODS.index(x[1]["method"]), x[1]["total_ms"] or 0))
    own = t["units"].get(t["actor"])
    return (t["actor"], own) if own else (None, None)


def _arrows(transitions, observations, where):
    """Moves between splits, one arrow per (from, to, cause)."""
    at = {o["index"]: where.get(_offer_key(o["obs"])) for o in observations if o["part"] != "race" and not o["failed"]}
    arrows, last = {}, None
    for i, t in enumerate(transitions):
        here = at.get(i, "none")
        if t["part"] == "race" or t["failed"]:
            last = here if here != "none" else None
            continue
        if here == "none":   # a follow-up comes next: it carries the split
            continue
        if last is not None and here is not None and here != last:
            moved = [x for x in transitions[:i + 1] if x["part"] == "cover" or x["part"] == "outside"]
            main = moved[-1] if moved and t["part"] == "followup" else t
            unit, e = _worst(main)
            a = arrows.setdefault((last, here, main["cause"]), {"from": last, "to": here, "cause": main["cause"], "times": [],
                                                                "methods": Counter(), "unit": unit, "transitions": []})
            if e:
                a["times"].append(e["total_ms"])
                a["methods"][e["method"]] += 1
                a["unit"] = unit
            a["transitions"].append(main["n"])
        last = here
    out = []
    for a in arrows.values():
        methods = [m for m in a["methods"] if m in METHODS]
        out.append({"from": a["from"], "to": a["to"], "cause": a["cause"], "unit": a["unit"], "transitions": a["transitions"],
                    "n": len(a["transitions"]), "total_ms": stats(a["times"]),
                    "method": max(methods, key=METHODS.index) if methods else next(iter(a["methods"]), "nothing")})
    return sorted(out, key=lambda a: (a["from"], a["to"], a["cause"]))


def _dips_of(dips):
    """The dips of one group's repeats, or None."""
    seen = [d for d in dips if d]
    if not seen:
        return None
    return {"n": len(seen), "low_mv": min(d["low_mv"] for d in seen), "at_ms": stats([d["at_ms"] for d in seen]),
            "ms": stats([d["ms"] for d in seen]), "max_ms": max((d["max_ms"] for d in seen if d["max_ms"]), default=None),
            "res_ms": max(d["res_ms"] for d in seen)}


def dip_words(dips):
    """"down to 4.39 V for 200 ms (180 to 212, ±50 ms), starting 52 ms (21 to 67) after the trigger"."""
    def over(s):
        rng = f"{s['min']:.0f} to {s['max']:.0f}" if s["max"] > s["min"] else ""
        return f"{s['median']:.0f} ms", rng
    if dips["ms"]:
        typical, rng = over(dips["ms"])
        long = f"{typical} ({rng + ', ' if rng else ''}±{dips['res_ms']:.0f} ms)"
    else:
        long = f"under {dips['max_ms']:.0f} ms"
    typical, rng = over(dips["at_ms"])
    return f"down to {dips['low_mv'] / 1000:.2f} V for {long}, starting {typical}{f' ({rng})' if rng else ''} after the trigger"


def gone_levels(effects):
    """{("12 V" held, "5 V" now): times} of the ports whose level left the list: nobody lowered them, there was nothing to hold."""
    return Counter((_v(e["contract_before"]["mv"]), _v(e["contract_after"]["mv"])) for e in effects if e.get("level_gone"))


def _timing(transitions, names):
    """One row per cause and affected port over every repeat, sorted by the longest."""
    groups = {}
    for t in transitions:
        if t["part"] in ("race", "outside") or t["failed"]:
            continue
        for u, e in t["units"].items():
            if e["method"] in ("not in use", "own detach"):
                continue
            g = groups.setdefault((t["cause"], u), {"cause": t["cause"], "actor": t["actor"], "action": t["action"], "unit": u,
                                                     "role": e["role"], "eff": [], "transitions": []})
            g["eff"].append(e)
            g["transitions"].append(t["n"])
    out = []
    for g in groups.values():
        eff = g.pop("eff")
        methods = Counter(e["method"] for e in eff)
        out.append(dict(g, n=len(eff), methods=dict(methods), react_ms=stats([e["react_ms"] for e in eff]),
                        renegotiate_ms=stats([e["renegotiate_ms"] for e in eff]), total_ms=stats([e["total_ms"] for e in eff]),
                        dark_ms=stats([e["dark_ms"] for e in eff]),
                        dark_max_ms=max((e["dark_max_ms"] for e in eff if e["dark_max_ms"]), default=None),
                        dark_res_ms=max((e["dark_res_ms"] for e in eff if e["dark_res_ms"]), default=None),
                        vbus_min_mv=min((e["vbus_min_mv"] for e in eff if e["vbus_min_mv"] is not None), default=None),
                        res_ms=max((e["res_ms"] for e in eff), default=None),
                        dips=_dips_of([e["dip"] for e in eff]),
                        taken_away=sum(e["taken_away"] and not e["level_gone"] for e in eff),
                        gone=[[a, b, n] for (a, b), n in sorted(gone_levels(eff).items())],
                        repeats=[{"n": n, "react_ms": e["react_ms"], "renegotiate_ms": e["renegotiate_ms"],
                                  "total_ms": e["total_ms"], "dark_ms": e["dark_ms"]} for n, e in zip(g["transitions"], eff)]))
    out.sort(key=lambda g: (-(g["total_ms"] or {}).get("median", -1), g["cause"], g["unit"]))
    return out


# ---- findings ---------------------------------------------------------------------------------------

def _one(states):
    """{state: {unit: w}} of the states that showed the same offers every time."""
    return {tuple(s["ports"].values()): s for s in states if s["consistent"]}


RANK = ("off", "idle", "mid", "max", "epr")   # levels, lowest first


def _histories(transitions, names):
    """What the second port to attach found, after each transition. A port's record: its level, whether it asked for
    its best since it attached, the highest level it had ("top"), when it let its best go, and for a second port what the first one was like then."""
    fresh = {"on": False, "level": "off", "top": "off", "asked": False, "released": None, "join": None}
    ports, out = {u: dict(fresh) for u in names}, []
    for t in transitions:
        happened = {} if t["failed"] and t["part"] != "race" and not t["left"] else t["times"]
        for u, (action, at) in sorted(happened.items(), key=lambda x: x[1][1]):
            p = ports[u]
            if action in ("attach", "recover", "detach"):
                for other in ports.values():
                    if other["join"] and other["join"]["first"] == u:
                        other["join"] = None
                p.update(fresh)
                if action != "detach":
                    others = [x for x in names if x != u and ports[x]["on"]]
                    p.update(on=True, level="idle")
                    if len(others) == 1:
                        f = ports[others[0]]
                        since = 0.0 if f["level"] in BEST else None if f["released"] is None else at - f["released"]
                        p["join"] = {"first": others[0], "n": t["n"], "level": f["level"], "top": f["top"], "asked": f["asked"], "since": since}
            elif action in ("ask", "reask", "epr"):
                p.update(level=p["level"] if action == "reask" and p["on"] else after(p["level"], action), asked=True, released=None)
            elif action in ("release", "mid"):
                if p["level"] in BEST:
                    p["released"] = at
                p["level"] = "mid" if action == "mid" else "idle"
            p["top"] = max(p["top"], p["level"], key=RANK.index)
        for u, level in (t.get("fell") or {}).items():
            if level not in BEST and ports[u]["level"] in BEST:
                ports[u]["released"] = t["t"]
            ports[u]["level"] = level
        for u in t["left"]:
            ports[u] = dict(fresh)
        out.append({u: dict(p) for u, p in ports.items()})
    return out


def _visits(transitions, observations, names):
    """Every settled look at two ports in use: which came first, what each was offered, what the second one found."""
    past, out = _histories(transitions, names), []
    for o in observations:
        if o["state"] is None or o["failed"] or not o["settled"] or not _complete(o):
            continue
        on = [u for u, level in zip(names, o["state"]) if level != "off"]
        if len(on) != 2:
            continue
        second = next((u for u in on if past[o["end"]][u]["join"]), None)
        if second is None:
            continue
        join = past[o["end"]][second]["join"]
        first = join["first"]
        if first not in on or not o["obs"][first] or not o["obs"][second]:
            continue
        out.append(dict(join, n=o["n"], joined=join["n"], second=second, state=o["state"],
                        w=(o["obs"][first]["w"], o["obs"][second]["w"])))
    return out


def _joins(visits):
    """One per time a second port attached: what the first settled look after it showed."""
    first = {}
    for v in sorted(visits, key=lambda v: v["n"]):
        first.setdefault(v["joined"], v)
    return list(first.values())


def _how(v):
    """What the first port had done by the time the second attached."""
    return "held" if v["level"] in BEST else "never" if v["since"] is None else "released"


def _seconds(values):
    said = [f"{x:.1f}" for x in values[:5]]
    return _and(said) + (f" (and {len(values) - 5} more)" if len(values) > 5 else "") + " s"


def _after_release(joins, watts, high):
    """The joins after the first port had let its best go, by how long ago: no time limit is made up."""
    joins = sorted(joins, key=lambda v: v["since"])
    cut = next((i for i, v in enumerate(joins) if v["w"] != joins[0]["w"]), len(joins))
    soon, rest = joins[:cut], joins[cut:]
    head = f"after the first released it, {watts(soon[0]['w'])} in {len(soon)} of {len(soon)}"
    if not rest:
        a, b = soon[0]["since"], soon[-1]["since"]
        return head + (f", {a:.1f} s after" if len(soon) == 1 else f", {a:.1f} to {b:.1f} s after")
    head += f" up to {soon[-1]['since']:.1f} s after"
    count = Counter(v["w"] for v in rest)
    major = max(count, key=lambda w: (count[w], w == high))
    if len(count) == 1:
        return f"{head}, {watts(major)} in {len(rest)} of {len(rest)} from {rest[0]['since']:.1f} s after"
    odd = [v for v in rest if v["w"] != major]
    return (f"{head}; from {rest[0]['since']:.1f} to {rest[-1]['since']:.1f} s after, {watts(major)} in {count[major]} of "
            f"{len(rest)} and {watts(odd[0]['w'])} at {_seconds([v['since'] for v in odd])}, so there is no fixed time")


def _when(visits, names):
    """The visits of one variant of a state, in words: who attached second, and what the first had done."""
    said = []
    for second in sorted({v["second"] for v in visits}):
        mine = _joins([v for v in visits if v["second"] == second])
        first, parts = names[mine[0]["first"]], []
        if any(_how(v) == "held" for v in mine):
            parts.append("held its best")
        if any(_how(v) == "never" for v in mine):
            parts.append("had not asked")
        since = sorted(v["since"] for v in mine if _how(v) == "released")
        if since:
            span = f"{since[0]:.1f}" if len(since) == 1 else f"{since[0]:.1f} to {since[-1]:.1f}"
            parts.append(f"released it {span} s before")
        said.append(f"{names[second]} attached: {first} " + ", or ".join(parts))
    return "; ".join(said)


NO_RULE = "and there is no simple rule to give"


def _history(transitions, observations, states, names):
    """Where the same two ports were offered different watts, what tells the visits apart: by what the first port had
    done when the second attached. -> the finding (or None) and the states it explains; each of their variants gets its
    condition in words ("when")."""
    differ = [s for s in states if not s["consistent"] and sum(x != "off" for x in s["ports"].values()) == 2
              and len({tuple(v["w"].values()) for v in s["variants"]}) == len(s["variants"])]
    visits = _visits(transitions, observations, names)
    joins = _joins(visits)
    splits = sorted({v["w"] for v in joins}, key=lambda w: (sum(w), w[1]))
    if not differ or len(splits) < 2:
        return None, []
    head = "With two ports in use the offers depend on what happened before"
    classes = {"never": [v for v in joins if _how(v) == "never"], "held": [v for v in joins if v["level"] == "max"],
               "epr": [v for v in joins if v["level"] == "epr"], "released": [v for v in joins if _how(v) == "released"]}
    pure = all(len({v["w"] for v in mine}) == 1 for how, mine in classes.items() if mine and how != "released")
    if (len(splits) > 2 and not (classes["epr"] and pure and len({v["w"] for v in classes["released"]}) < 3)) or len(joins) < 4:
        return (f"{head}, {NO_RULE}: {len(splits)} different splits over {len(joins)} times a "
                "second port attached."), []
    high = splits[-1]
    alike = len({w[0] for w in splits}) == 1
    watts = (lambda w: f"{whole(w[1])}") if alike else (lambda w: f"{whole(w[0])} and {whole(w[1])}")
    clauses, majors, sure = [], {v["w"] for v in classes["released"]}, []
    for how, where in (("never", "the first had not asked for its best since it attached"), ("held", "the first held its best"),
                       ("epr", "the first held its best EPR offer")):
        mine = classes[how]
        if not mine:
            continue
        count = Counter(v["w"] for v in mine)
        major = max(count, key=lambda w: (count[w], w == high))
        odd = sorted(v["n"] for v in mine if v["w"] != major)
        clauses.append(f"{watts(major)} in {count[major]} of {len(mine)} where {where}"
                       + (f" (not at step{'s' if len(odd) > 1 else ''} {', '.join(map(str, odd[:8]))})" if odd else ""))
        majors.add(major)
        if len(mine) >= 4:
            sure.append(count[major] >= 0.9 * len(mine))
    if classes["released"]:
        clauses.append(_after_release(classes["released"], watts, high))
    fits = bool(sure) and all(sure) and len(majors) > 1
    lead = "the second port to attach gets" if alike else "the first and second port to attach get"
    opening = (f", and it is settled when the second port attaches ({len(joins)} times)" if fits
               else ", and no simple rule fits. By what the first port had done when the second attached")
    text = f"{head}{opening}: {lead} " + "; ".join(clauses) + "."
    per_join = {}
    for v in visits:
        per_join.setdefault(v["joined"], []).append(v["w"])
    later = sum(len(w) - 1 for w in per_join.values())
    if later and all(len(set(w)) == 1 for w in per_join.values()):
        text += f" The split set at that moment stays until a port leaves ({later} later visits)."
    if not fits:
        return text, []
    for s in differ:
        key = tuple(s["ports"].values())
        for variant in s["variants"]:
            mine = [v for v in visits if v["state"] == key and all(variant["w"][u] == v["w"][i]
                                                                  for i, u in enumerate((v["first"], v["second"])))]
            if mine:
                variant["when"] = _when(mine, names)
    return text, differ


def _find_order(states, observations, names):
    out, moving = [], []
    for s in states:
        if s["consistent"]:
            continue
        a, b = s["variants"][0], s["variants"][1]
        if not (a["settled"] and b["settled"]):   # read while the charger was still changing: says nothing about order
            moving.append(s["text"])
            continue
        same = any(p[-2:] == q[-2:] for p in a["paths"] for q in b["paths"])
        why = ("the same path led to both, so it needs more time or does not repeat" if same
               else "the order or the history matters, or it needs time")
        out.append(f"With {s['text']}, the offers differed between visits: {a['text']} (n={a['n']}, after {', then '.join(a['paths'][0])}) "
                   f"and {b['text']} (n={b['n']}, after {', then '.join(b['paths'][0])})" + (
                       " (the same watts from different lists)" if a["text"] == b["text"] else "") + f"; {why}.")
    if len(out) > 2:   # the map marks each of them; one line says so
        out = [out[0], f"The offers differed between visits in {len(out) - 1} more states; the power map marks them."]
    if moving:
        out.append(f"The offers differed between visits in {len(moving)} states, read while the charger was still changing: "
                   "no conclusion about order.")
    return out


def _find_pairs(states, observations, names):
    """Fixed priority or equal treatment of two ports in use together. Claimed only when both joined second at least once
    and every visit agreed."""
    out, same = [], []
    units = list(names)
    clean = {tuple(s["ports"].values()) for s in states if s["consistent"]}
    for x, y in itertools.combinations(range(len(units)), 2):
        pair = [o for o in observations if o["state"] in clean and _complete(o) and not o["failed"] and o["part"] != "race"
                and all((o["state"][k] != "off") == (k in (x, y)) for k in range(len(units)))]
        first = {o["order"][0] for o in pair if o["order"]}
        if not pair or not {units[x], units[y]} <= first:
            continue
        ws = {(o["obs"][units[x]]["w"], o["obs"][units[y]]["w"]) for o in pair}
        alone = {}
        for k in (x, y):
            w = {o["obs"][units[k]]["w"] for o in observations if o["state"] in clean and _complete(o)
                 and all((s != "off") == (j == k) for j, s in enumerate(o["state"]))}
            alone[k] = w.pop() if len(w) == 1 else None
        if len(ws) != 1:
            continue   # the order or what is asked changes it: other findings say so
        wx, wy = ws.pop()
        a, b = names[units[x]], names[units[y]]
        solo = (f" Alone, {a} offers {whole(alone[x])} and {b} {whole(alone[y])}." if alone[x] is not None and alone[y] is not None else "")
        if wx == wy:
            same.append((a, b, wx, alone[x], alone[y], len(pair), len(out)))
            less = alone[x] is not None and wx < alone[x]
            out.append(f"{a} and {b} are treated the same: with both in use each offers {whole(wx)}, whichever came first "
                       f"(n={len(pair)}).{solo}" if less or alone[x] is None or alone[y] is None or alone[x] == alone[y] else
                       f"With {a} and {b} both in use each offers {whole(wx)} (n={len(pair)}).{solo}")
        else:
            hi, lo, whi, wlo = (a, b, wx, wy) if wx > wy else (b, a, wy, wx)
            bigger = alone[x] is not None and alone[y] is not None and alone[x] != alone[y]
            head = f"{hi} keeps more than {lo}" if bigger else f"{hi} has fixed priority over {lo}"
            out.append(f"{head}: with both in use {hi} offers {whole(whi)} and {lo} {whole(wlo)}, whichever came first (n={len(pair)}).{solo}")
    # three ports alike: one line instead of one per pair
    if len(units) == 3 and len(same) == 3 and len({(s[2], s[3], s[4]) for s in same}) == 1 and same[0][3] == same[0][4] is not None:
        w, full, n = same[0][2], same[0][3], sum(s[5] for s in same)
        out = [f"All three ports are treated the same: with any two in use each offers {whole(w)}, whichever came first (n={n}). "
               f"Alone each offers {whole(full)}."]
    return out


def _find_count(states, observations, names):
    """By the number of ports in use, or by what is asked."""
    out = []
    clean = [s for s in states if s["consistent"]]
    by_set = {}
    for s in clean:
        on = tuple(u for u, level in s["ports"].items() if level != "off")
        by_set.setdefault(on, []).append(s)
    by_count = {}
    for on, group in by_set.items():
        for s in group if on else ():   # all ports free says nothing about a split
            by_count.setdefault(len(on), []).append((on, [s["variants"][0]["w"][u] for u in on]))
    if len(names) >= 3 and set(by_count) >= {1, 2, 3}:
        each = {}
        for k, seen in by_count.items():
            values = {w for _, ws in seen for w in ws}
            if len(values) == 1 and (k == len(names) or len({on for on, _ in seen}) >= 2):
                each[k] = values.pop()
        if set(each) == set(by_count) and len(set(each.values())) > 1:
            parts = ", ".join(f"{k} port{'s' if k > 1 else ''} in use: {whole(w)} each" for k, w in sorted(each.items()))
            out.append(f"The split follows the number of ports in use, whichever they are: {parts} "
                       f"({sum(len(v) for v in by_count.values())} states).")
    compared, differ = 0, None
    for on, group in by_set.items():
        if len(on) < 2 or len(group) < 2:
            continue
        compared += len(group) - 1
        base = group[0]
        for s in group[1:]:
            if differ is None and s["variants"][0]["offers"] != base["variants"][0]["offers"]:
                differ = (base, s)
    if differ:
        a, b = differ
        out.append(f"What the ports ask changes the split: with {a['text']} it is {a['variants'][0]['text']} (n={a['visits']}), "
                   f"with {b['text']} it is {b['variants'][0]['text']} (n={b['visits']}).")
    elif compared and len(clean) == len(states):
        out.append(f"What the ports ask does not change the offers: the split depends on which ports are in use "
                   f"({compared} pairs of states compared).")
    return out


def _short(offer):
    """"fixed 20 V 3 A" -> "20 V", "pps 5-21 V 3 A" -> "PPS 5-21 V"."""
    name = _split_offer(offer)[0]
    return name[6:] if name.startswith("fixed ") else name[:3].upper() + name[3:]


def _and(items):
    return ", ".join(items[:-1]) + (" and " if items[1:] else "") + items[-1]


def _came_back(before, after, epr_before, epr_after):
    """What a port's new list gave back, in words: the EPR-capable bit, offers, current."""
    x, y = dict(map(_split_offer, before)), dict(map(_split_offer, after))
    got = (["the EPR-capable bit"] if epr_after and epr_before is False else []) + [_short(o) for o in after if _split_offer(o)[0] not in x]
    more = [_short(o) for o in after if _split_offer(o)[0] in x and float(_split_offer(o)[1].split()[0]) > float(x[_split_offer(o)[0]].split()[0])]
    got += [f"more current at {_and(more)}"] if more else []
    lost = [_short(o) for o in before if _split_offer(o)[0] not in y]
    return (_and(got) if got else "another list") + " back" + (f" (in place of {_and(lost)})" if lost else "")


def _find_return(transitions, states, names):
    """After a port leaves, does the others' full offer come back, and how fast. -> the findings and the (cause, unit)
    whose list change they tell."""
    alone = {}
    for s in states:
        on = [u for u, level in s["ports"].items() if level != "off"]
        if len(on) == 1 and s["consistent"]:
            v = s["variants"][0]
            alone.setdefault(on[0], []).append((v["w"][on[0]], v["offers"][on[0]]))
    back, not_back = {}, {}
    for t in transitions:
        if t["action"] != "detach" or t["part"] != "cover" or t["failed"]:
            continue
        for u, e in t["units"].items():
            if e["role"] != "other" or u not in alone or e["w_before"] is None or e["w_after"] is None:
                continue
            if sum(1 for level in t["after"].values() if level != "off") != 1:
                continue
            watts, lists = min(w for w, _ in alone[u]), [offers for _, offers in alone[u]]
            lower = e["w_before"] < watts
            changed = e["offers_after"] in lists and (e["offers_before"] != e["offers_after"]
                                                      or (e["epr_after"] and e["epr_before"] is False))
            if e["w_after"] >= watts and (lower or changed):
                back.setdefault((t["actor"], u), []).append((e, lower))
            elif e["w_after"] < watts and lower:
                not_back.setdefault((t["actor"], u), []).append(e)
    out, told = [], set()
    pooled = [v for v in back.values() if all(lower and e["offers_before"] == e["offers_after"] for e, lower in v)]
    if len(back) > 2 and len(pooled) == len(back) and len({v[0][0]["w_after"] for v in back.values()}) == 1:
        times = stats([e["total_ms"] for v in back.values() for e, _ in v])
        out.append(f"After a port leaves, the other one in use gets its full {whole(next(iter(back.values()))[0][0]['w_after'])} "
                   f"back: {span_text(times)} after the Rd of the leaving port is off ({len(back)} pairs of ports).")
        back = {}
    for (a, u), seen in sorted(back.items()):
        watts, k, n = seen[0][0]["w_after"], sum(lower for _, lower in seen), len(seen)
        took = span_text(stats([e["total_ms"] for e, _ in seen]))
        words = Counter(_came_back(e["offers_before"], e["offers_after"], e["epr_before"], e["epr_after"])
                        for e, _ in seen if e["offers_before"] != e["offers_after"] or (e["epr_after"] and e["epr_before"] is False))
        if k == n:
            out.append(f"After {names[a]} leaves, {names[u]} gets its full {whole(watts)} back: {took} after {names[a]}'s Rd is off.")
            continue
        told.add((a, u))
        what = words.most_common(1)[0][0] if words else "the same list"
        was = sorted({e["w_before"] for e, lower in seen if lower})
        how = (f"In {k} of {n} its watts came back too ({', '.join(dict.fromkeys(whole(w)[:-2] for w in was))} to {whole(watts)}); in the other "
               f"{n - k} it had {whole(watts)} all along." if k else f"It had {whole(watts)} all along (n={n}).")
        out.append(f"After {names[a]} leaves, {names[u]} has its full list again, with {what}: {took} after {names[a]}'s Rd "
                   f"is off. {how}")
    out += [f"After {names[a]} leaves, {names[u]} stays at {whole(v[0]['w_after'])}: its full offer did not come back within "
            f"the step (n={len(v)})." for (a, u), v in sorted(not_back.items())]
    return out, told


def _find_cuts(timing, names):
    out = []
    others = [g for g in timing if g["role"] == "other"]
    for g in others:
        hard = g["methods"].get("Hard Reset", 0)
        cut = g["methods"].get("supply cut", 0) + g["methods"].get("supply cut, Rp gone", 0)
        if not hard and not cut:
            continue
        dark = (f"VBUS under 4 V for {span_text(g['dark_ms'])}" if g["dark_ms"] else
                f"VBUS dipped under 4 V for less than {g['dark_max_ms']:.0f} ms" if g["dark_max_ms"] else "VBUS stayed above 4 V")
        what = "a Hard Reset" if hard >= cut else "a supply cut" + (", with the Rp gone" if g["methods"].get("supply cut, Rp gone") else "")
        times = hard if hard >= cut else cut
        often = "" if times == g["n"] else f" in {times} of {g['n']}"
        out.append(f"{g['cause']}: {names[g['unit']]} got {what}{often}; {dark}.")
    hard = {g["cause"] for g in others if g["methods"].get("Hard Reset") or any(m.startswith("supply") for m in g["methods"])}
    moved = any(DIP in g["methods"] or "VBUS moved, no new list" in g["methods"] for g in others)
    soft = sorted({g["cause"] for g in others if set(g["methods"]) <= {"new list, contract kept", "new list, contract changed"}} - hard)
    if soft and not hard and len(soft) > 2:
        out.append("No power was cut on any other port: " + ("no Hard Reset, and VBUS never went under 4 V." if moved else
                                                             "every change reached it as a new list only."))
    elif soft:
        out.append(f"No power was cut when {' or '.join(soft)}: the other ports only got a new list.")
    missing = [f"{names[g['unit']]} from {a} to {b} when {g['cause']} ({n} of {g['n']})" for g in others for a, b, n in g["gone"]]
    if missing:
        out.append("A port's level was no longer offered, so it moved: " + "; ".join(missing) + ".")
    taken = [g for g in others if g["taken_away"]]
    if len(taken) > 2:
        out.append("A port got less than it was holding: " + "; ".join(
            f"{names[g['unit']]} when {g['cause']} ({g['taken_away']} of {g['n']})" for g in taken) + ".")
    else:
        out += [f"{g['cause']}: {names[g['unit']]} got less than it was holding ({g['taken_away']} of {g['n']})." for g in taken]
    return out


DIP_PORT = {k: v for k, v in LEVEL_WORDS.items() if k != "off"}
DIP_NOTE = "The samples are 20 ms apart, so a dip may be deeper than read."


def _find_dips(transitions, names):
    """When a port's VBUS dips: by the state of the port that dips and by what the other one did."""
    other = "the other one" if len(names) == 2 else "another port"
    verbs = {"attach": "attaches", "recover": "attaches again", "ask": "asks its best", "mid": "asks 9 V", "epr": "asks its best EPR offer", "release": "releases",
             "reask": "asks again"}
    seen, dips = {}, []
    for t in transitions:
        if t["part"] in ("race", "outside") or t["failed"]:
            continue
        for u, e in t["units"].items():
            if e["role"] != "other" or t["before"][u] == "off" or e["method"] == "not in use":
                continue
            what = verbs.get(t["action"]) or f"leaves while {DIP_PORT.get(t['before'][t['actor']], 'in use')}"
            k = seen.setdefault(t["before"][u], {}).setdefault(what, [0, 0])
            k[0], k[1] = k[0] + bool(e["dip"]), k[1] + 1
            if e["dip"]:
                dips.append(e["dip"])
    if not dips:
        return []

    def both(items):
        return ", ".join(items[:-1]) + (" or " if items[1:] else "") + items[-1]

    out, never = [], []
    for state, kinds in sorted(seen.items(), key=lambda x: -sum(h for h, _ in x[1].values())):
        hits, n = sum(h for h, _ in kinds.values()), sum(n for _, n in kinds.values())
        if not hits:
            never.append(f"A port {DIP_PORT[state]} never did (0 of {n}).")
            continue
        always = [w for w, (h, m) in kinds.items() if h == m]
        some = [f"{w} ({h} of {m})" for w, (h, m) in kinds.items() if 0 < h < m]
        none = [w for w, (h, _) in kinds.items() if not h]
        parts = []
        if always:
            parts.append(f"every time {other} {both(always)} ({sum(kinds[w][1] for w in always)} of "
                         f"{sum(kinds[w][1] for w in always)})")
        if some:
            parts.append(f"sometimes when it {both(some)}")
        if none:
            parts.append(f"never when it {both(none)} (0 of {sum(kinds[w][1] for w in none)})")
        out.append(f"VBUS dips on a port {DIP_PORT[state]}: {'; '.join(parts)}.")
    d = _dips_of(dips)
    out[0] += "".join(f" {s}" for s in never)
    out[0] += f" The dips go {dip_words(d)}. {DIP_NOTE}"
    return out


def _find_moves(timing, names):
    """VBUS on another port moved with no new list: a shared rail showing through."""
    return [f"{g['cause']}: {names[g['unit']]}'s VBUS moved (lowest {g['vbus_min_mv'] / 1000:.2f} V) with no new list "
            f"({g['methods']['VBUS moved, no new list']} of {g['n']})."
            for g in timing if g["role"] == "other" and g["methods"].get("VBUS moved, no new list") and g["vbus_min_mv"] is not None]


def _split_offer(text):
    """"fixed 20 V 3 A" -> ("fixed 20 V", "3 A"): the offer and how much it gives."""
    words = text.split()
    return (" ".join(words[:-2]), " ".join(words[-2:])) if len(words) > 3 else (text, "")


def diff_words(a, b):
    """Two offer lists in words, short: a current changed on many offers is said once, with the highest."""
    x, y = dict(map(_split_offer, a)), dict(map(_split_offer, b))
    changed = [k for k in x if k in y and x[k] != y[k]]
    parts = []
    if len(changed) > 2:
        top = next((k for k in reversed(changed) if k.startswith("fixed")), changed[-1])
        ups = {float(y[k].split()[0]) > float(x[k].split()[0]) for k in changed}
        word = "other limits" if len(ups) > 1 else "more current" if ups.pop() else "less current"
        parts.append(f"{word} on {len(changed)} offers, such as {top} {x[top]} to {y[top]}")
    else:
        parts += [f"{k} {x[k]} to {y[k]}" for k in changed]
    gained, lost = [f"{k} {v}".strip() for k, v in y.items() if k not in x], [f"{k} {v}".strip() for k, v in x.items() if k not in y]
    parts += [f"gained {', '.join(gained)}"] if gained else []
    parts += [f"lost {', '.join(lost)}"] if lost else []
    return "; ".join(parts) or "the same offers in another order"


def _find_changes(transitions, names, told=()):
    """What a cause changed in another port's offers, when its watts alone do not say. told = the (actor, unit) pairs
    whose list on a leave is said already."""
    seen = {}
    for t in transitions:
        if t["part"] in ("race", "followup") or t["failed"]:
            continue
        for u, e in t["units"].items():
            a, b = e["offers_before"], e["offers_after"]
            flipped = None not in (e["epr_before"], e["epr_after"]) and e["epr_before"] != e["epr_after"]
            if e["role"] != "other" or a is None or b is None or (a == b and not flipped) or e["w_before"] != e["w_after"]:
                continue   # a change in watts is in the map and the diagram
            if t["action"] == "detach" and (t["actor"], u) in told:
                continue
            x, y = [_split_offer(o)[0] for o in a], [_split_offer(o)[0] for o in b]
            new, gone = [_short(o) for o in b if _split_offer(o)[0] not in x], [_short(o) for o in a if _split_offer(o)[0] not in y]
            swapped = f"{_and(new)} in place of {_and(gone)}" if new and gone else None
            what = ([swapped or diff_words(a, b)] if a != b else []) + (
                [f"EPR-capable bit {'set' if e['epr_after'] else 'cleared'}"] if flipped else [])
            many = seen.setdefault((t["cause"], u, e["w_after"]), Counter())
            many[", ".join(what)] += 1
    return [f"{cause}: {names[u]}'s list changes at the same {whole(w)}: "
            + "; ".join(f"{what} (n={n})" for what, n in many.most_common()) + "." for (cause, u, w), many in list(seen.items())[:12]]


def _find_slowest(timing, names):
    rows = [g for g in timing if g["role"] == "other" and g["total_ms"]
            and set(g["methods"]) - {"nothing", DIP, "VBUS moved, no new list"}]
    if len(rows) < 2:
        return []
    g = rows[0]
    return [f"The slowest change on another port: {g['cause']}, {names[g['unit']]} settled after {span_text(g['total_ms'])}."]


def _races(transitions, observations, states, names):
    """Each race's end against what the same state showed in the other steps."""
    known = {tuple(s["ports"].values()): s for s in states}
    out = []
    for o in observations:
        t = transitions[o["index"]]
        if o["part"] != "race" or t["left"]:
            continue
        ref = known.get(o["state"])
        race = {"n": o["n"], "cause": t["cause"], "state": state_text(names, o["state"]), "seen": watts_text(names, o["obs"]),
                "expected": None, "same": None, "settled": o["settled"]}
        if ref and ref["consistent"]:
            want = ref["variants"][0]
            got = {u: (v or {}).get("offers") for u, v in o["obs"].items()}
            race.update(expected=want["text"], same=got == want["offers"])
        out.append(race)
    return out


def _find_races(races):
    out = []
    checked = [r for r in races if r["same"] is not None]
    bad = [r for r in checked if not r["same"]]
    for r in bad:
        out.append(f"A race ended differently (step {r['n']}, {r['cause'][6:]}): with {r['state']} the ports showed {r['seen']}; "
                   f"the other steps showed {r['expected']}" + (" (another list)" if r["seen"] == r["expected"] else "") + ".")
    if checked and not bad:
        out.append(f"All {len(checked)} races with a known end state ended with the offers that state showed before.")
    if len(races) > len(checked):
        out.append(f"{len(races) - len(checked)} of {len(races)} races ended in a state with no single known answer: not checked.")
    return out


LIMIT = ("The K2s draw no current. A charger that re-balances on measured current looks static here: these results show "
         "what it does on attach, on a request and on a leave.")


def _find_cables(units, names):
    """Which built-in cable each port presented, when any did: nothing here is compared across cables without it."""
    said = {u: (units[u].get("cable", "none"), units[u].get("cable_read")) for u in names}
    if all(c == "none" for c, _ in said.values()):
        return []
    if len({c for c, _ in said.values()}) > 1:
        each = ", ".join(f"{names[u]}: {c}" for u, (c, _) in said.items())
        out = f"The ports did not present the same cable ({each}), so a difference between them may come from that."
    else:
        out = f"Every port presented the {next(iter(said.values()))[0]} cable (the K2's own e-marker, no real cable)."
    for read, verb in ((True, "read it"), (False, "did not read it")):
        which = [names[u] for u, (c, r) in said.items() if c != "none" and bool(r) == read]
        out += f" The charger {verb} on {_and(which)}." if which else ""
    return [out]


def _find_epr(data, units, transitions, names):
    """What --epr came to: whether a port offered EPR, whether anything above 20 V was held, and what a join did to a port
    in EPR mode."""
    if not (data.get("epr") or (data.get("balance_run") or {}).get("epr")):
        return []
    said = [u for u in names if any(e["event"] == "offers" and e.get("epr_bit") for e in units[u].events)]
    tried = [t for t in transitions if t["action"] == "epr"]
    got = [t for t in tried if not t["failed"]]
    if not said:
        return ["--epr was asked for, but no port offered EPR: nothing above 20 V was asked."]
    out = []
    bad = [t for t in tried if t["failed"] and not t["left"]]
    if bad:
        out.append(f"EPR was asked for and not reached in {len(bad)} of {len(tried)} tries (step{'s' if len(bad) > 1 else ''} "
                   f"{', '.join(str(t['n']) for t in bad[:8])}; the notes say why).")
    if not got and any(t["action"] in ("ask", "epr") for t in transitions):
        out.append(f"--epr was asked for and {_and([names[u] for u in said])} offered EPR, but no port held more than 20 V: "
                   "nothing above 20 V was measured.")
    met = [(t["units"][u], t["after"][u]) for t in transitions if t["action"] == "attach" and t["part"] == "cover" and not t["failed"]
           for u in names if u != t["actor"] and t["before"][u] == "epr"]
    if met:
        kept = [e for e, level in met if level == "epr"]
        watts = sorted({(e["w_before"], e["w_after"]) for e in kept}, key=str)
        out.append((f"When another port attached, a port in EPR mode stayed in it in {len(kept)} of {len(met)}" if kept else
                    f"When another port attached, a port in EPR mode lost EPR every time ({len(met)} of {len(met)})")
                   + (": its offer went " + _and([f"from {whole(a)[:-2]} to {whole(b)}" if a != b else f"on at {whole(a)}" for a, b in watts
                                                 if a is not None and b is not None]) if kept else "") + ".")
    return out


def analyse(data, rows):
    """rig.json and the rows of rig.jsonl -> balance.json."""
    names = {u: (m.get("port_name") or u) for u, m in sorted(data.get("units", {}).items())}
    units = {u: Unit(u, data["units"][u], rows, data.get("events", [])) for u in names}
    transitions, lag = _transitions(data, units, names)
    observations = _observations(transitions, names)
    states = _states(observations, names)
    splits, where = _splits(observations, names)
    arrows = _arrows(transitions, observations, where)
    timing = _timing(transitions, names)
    races = _races(transitions, observations, states, names)
    findings = _find_cables(data.get("units", {}), names)
    findings += _find_epr(data, units, transitions, names)
    unsettled = [t for t in transitions if not t["settled"]]
    if unsettled:
        findings.append(f"{len(unsettled)} step{'s were' if len(unsettled) > 1 else ' was'} still changing after 15 s: "
                        + "; ".join(f"step {t['n']}, {t['cause']}" for t in unsettled[:6])
                        + (f"; and {len(unsettled) - 6} more" if len(unsettled) > 6 else "") + ".")
    for u in names:
        gone = [t for t in transitions if u in t["left"]]
        if gone:
            findings.append(f"{names[u]} left the charger by itself {len(gone)} time{'s' if len(gone) > 1 else ''} (step "
                            f"{', '.join(str(t['n']) for t in gone[:8])}; the K2: {gone[0]['left'][u]}). The walk went on with "
                            "it off, and those steps are not counted.")
    failed = [t for t in transitions if t["failed"] and not t["left"]]
    if failed:
        findings.append(f"{len(failed)} action{'s' if len(failed) > 1 else ''} did not go through: "
                        + "; ".join(f"step {t['n']}, {t['cause']}" for t in failed[:6]) + ".")
    rule, explained = _history(transitions, observations, states, names)
    findings += [rule] if rule else []
    findings += _find_order([s for s in states if s not in explained], observations, names)
    refused = [t for t in transitions if t["refused"]]
    if refused:
        findings.append(f"The K2 refused {len(refused)} action{'s' if len(refused) > 1 else ''} in a race, and the walk went on: "
                        + "; ".join(f"step {t['n']}, {', '.join(cause_text(names, u, a) for u, a in t['refused'])}"
                                    for t in refused[:6]) + ".")
    findings += _find_pairs(states, observations, names)
    findings += _find_count(states, observations, names)
    returned, told = _find_return(transitions, states, names)
    findings += returned + _find_changes(transitions, names, told)
    findings += _find_cuts(timing, names)
    findings += _find_dips(transitions, names)
    findings += _find_moves(timing, names)
    findings += _find_slowest(timing, names)
    findings += _find_races(races)
    others = [g for g in timing if g["role"] == "other"]
    if others and all(set(g["methods"]) == {"nothing"} for g in others):
        findings.append(f"No step changed anything on another port ({sum(g['n'] for g in others)} chances).")
    cables = {u: data["units"][u].get("cable", "none") for u in names}
    return {"units": list(names), "names": names, "limit": LIMIT, "findings": findings, "run": data.get("balance_run"),
            "cables": cables,
            "command_lag_ms": {"median": round(lag[0] * 1000), "spread": round(lag[1])},
            "states": states, "splits": splits, "arrows": arrows, "timing": timing, "races": races, "transitions": transitions}


def report_lines(b):
    """The balance part of report.md."""
    md = ["## Balance", "", f"- limit: {b['limit']}"]
    if b.get("summary"):
        md.append("- in short: " + " ".join(filter(None, (b["summary"]["headline"] + ".", b["summary"].get("total"), b["summary"]["lead"], *b["summary"].get("rules", ())))))
    run = b.get("run")
    if run:
        md.append(f"- walk: seed {run['seed']}, "
                  + (f"{run['repeats']} repeats of each transition" if run.get("repeats") else f"{run['minutes']:g} min")
                  + f", {run['races']} races" + (", with 9 V" if run.get("mid") else "") + (", EPR allowed" if run.get("epr") else "")
                  + (f"; covered {run['covered']} of {run['total']}" if run.get("total") else "")
                  + (f"; {run['dropped']} transitions left out, because the charger did not offer EPR there or took it away" if run.get("dropped") else ""))
    md += ["", "### Findings", ""] + [f"- {f}" for f in b["findings"] or ["Nothing to say yet."]]
    if b["states"]:
        md += ["", "### States", ""]
        for s in b["states"]:
            flag = "" if s["consistent"] else " (offers differed between visits)"
            seen = "; ".join(f"{v['text']} (n={v['n']})" for v in s["variants"])
            md.append(f"- {s['text']}{flag}" + (f": {seen}" if seen.split(" (")[0] != s["text"] else f" (n={s['visits']})"))
    moved = [g for g in b["timing"] if g["role"] == "other" and set(g["methods"]) != {"nothing"}]
    if moved:
        md += ["", "### Timing on the other ports", ""]
        for g in moved:
            how = "; ".join(f"{m} {n}" for m, n in g["methods"].items())
            said = ([f"first effect {span_text(g['react_ms'])}, renegotiated in {span_text(g['renegotiate_ms'])}"
                     + (f", dark {span_text(g['dark_ms'])} ±{g['dark_res_ms']:.0f} ms" if g["dark_ms"] else "")]
                    if g["react_ms"] else [])
            if g["dips"]:
                said.append(f"a VBUS dip in {g['dips']['n']} of {g['n']}: {dip_words(g['dips'])}")
            md.append(f"- {g['cause']}, {b['names'][g['unit']]} ({how}): {'; '.join(said) or 'no time to give'}"
                      f"; times across units ±{g['res_ms']:.0f} ms")
    quiet = [g for g in b["timing"] if g["role"] == "other" and set(g["methods"]) == {"nothing"}]
    if quiet:
        md += ["", "- no change seen: " + "; ".join(f"{g['cause']} on {b['names'][g['unit']]} (n={g['n']})" for g in quiet)]
    return md
