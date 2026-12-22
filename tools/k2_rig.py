#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Yaraslau Furman
"""One to three K2s on the ports of one multi-port charger: one script, one recording each, one timeline.

  k2_rig.py --list
  k2_rig.py run ask-both --a 1-1.2 --b 1-1.3 --out runs/rig [--epr] [--dry-run]
  k2_rig.py run ... --c 1-1.4 --name-a C1 --name-b C2 --name-c A    a third unit, and the charger's port names
  k2_rig.py watch --a 1-1.2 --b 1-1.3 --out runs/rig [--web]  attach at 5 V and record until Ctrl-C
  k2_rig.py balance --a 1-1.2 --b 1-1.3 --name-a C1 --name-b C2 --out runs/bal [--web] [--dry-run]
                    walk every port state, measure how the charger re-balances (balance.json, view.html)
  k2_rig.py report runs/rig                  rebuilds rig.jsonl, rig.json, balance.json, report.md and view.html, no hardware
  k2_rig.py view runs/rig                    writes view.html: every port on one time axis, opens by double click
  k2_rig.py run ask-both ... --web [--port N]   serves that page on 127.0.0.1 while the run goes

A scenario starts with every unit off the charger: `pd detach`, or on firmware without it a reboot, which drops the
K2's Rd until the next `pd attach`. Every K2 must be powered from the host.
"""
import argparse
import bisect
import copy
import json
import os
import signal
import subprocess
import sys
import threading
import time
from collections import deque
from pathlib import Path

TOOLS = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, TOOLS)
if __name__ == "__main__":   # k2_rig_explore imports this module: it must get this one, not a second copy
    sys.modules["k2_rig"] = sys.modules[__name__]
import k2_lock  # noqa: E402
import k2_remote as kr  # noqa: E402
import k2_rig_balance as balance  # noqa: E402
import k2_rig_model  # noqa: E402
import k2_rig_web  # noqa: E402
import k2_select  # noqa: E402
import k2_stream  # noqa: E402
import pd_trace  # noqa: E402
from k2_caps import VBUS_LO, list_diff  # noqa: E402

UNITS = ("A", "B", "C")
WINDOW_MS = 20000.0      # the clock envelope looks this far ahead
CUT_MV = 3000
OFF_MV = 1000            # VBUS under this = no Rd of ours on the port
LET_GO_MV = 3000         # after `pd detach`: under this the source has let go; the rest bleeds off alone, 1 V after about 6 s
REBOOT_S = 40.0          # a rebooted K2 is back and streaming within about 8 s
DETACH_S = 5.0           # after `pd detach`: VBUS is gone well within this
# how a new word is turned down: k2_remote.py on older firmware, its own `pd detach` refusal, an older k2_remote.py
UNSUPPORTED = ("unknown command", "not supported by this firmware", "invalid choice")
BUSY_WORDS, BUSY_TRIES = ("busy", "owns the ports"), 3   # a K2 still reading the charger turns an action down for a moment
REFUSED_RC = 5             # k2_remote.py: the K2 said no and changed nothing
NO_CABLE = "none"          # no built-in e-marker presented on the port
# back to 5 V with the contract still held: after a bare `pd release` the K2 leaves on its own 30 s later
BACK_TO_5V = ["pd", "request", "1"]
EPR_WAIT_S = 5.0         # for the EPR list after `pd request 0`, and for the SPR one after leaving EPR mode
RELEASE_WAIT_S = 2.0       # at the end, after `pd attach`: the list is in before `pd release` lets the hold go
SAVE_S = 5.0             # `watch` writes run.json this often, so a killed one still reports
EPR_BIT = 1 << 23        # PDO 1: the source says it can do EPR
EPR_MODE_ENTERED, EPR_MODE_EXIT = 3, 5
TICK_S, LEASE_S, HELLO_S, BUSY_S = 0.5, 5.0, 15.0, 10.0
ACTIONS = ("attach", "ask", "release", "detach", "hold", "prompt")
SETTLE_S = {"attach": 5, "ask": 8, "release": 8, "detach": 5, "hold": 30, "prompt": 8}
QUIET = ("REG", "IRQ", "POLL", "STATUS0", "TX_RESULT", "EDGES")   # trace types a viewer does not need
KEEP = {"log": ("text",), "run": ("code", "a", "b", "c", "d", "text"), "trace": ("type", "text", "detail"),
        "gap": ("text", "marker"), "boot": ("text", "marker"), "hello": ("text",),
        "power": ("valid", "span_ms", "vbus_mv", "ibus_ma", "vbus_min", "vbus_max", "ibus_min", "ibus_max", "cc1_mv", "cc2_mv", "dp_mv", "dm_mv")}


class Refused(Exception):
    """Nothing was sent."""


class Failed(Exception):
    """The run cannot go on."""


# ---- clock ---------------------------------------------------------------------------------------

class Clock:
    """K2 ms to PC ms for one boot of one unit. A row is received late, never early, and the K2's millis now and then
    loses ticks (the offset steps up), so the offset at t is the smallest wall - t_ms of the rows in the window after t."""

    def __init__(self, samples):   # (t_ms, wall_ms - t_ms)
        s = sorted(samples)
        self.samples = s
        self.t = [t for t, _ in s]
        self.env = [0.0] * len(s)
        low = deque()              # indices; offsets ascend from the left
        for i in range(len(s) - 1, -1, -1):
            while low and s[low[-1]][1] >= s[i][1]:
                low.pop()
            low.append(i)
            while s[low[0]][0] > s[i][0] + WINDOW_MS:
                low.popleft()
            self.env[i] = s[low[0]][1]
        self.shift_ms = self.env[-1] - self.env[0] if s else 0.0   # how far the K2 clock fell behind the PC's

    def offset(self, t_ms):
        return self.env[min(bisect.bisect_left(self.t, t_ms), len(self.env) - 1)]

    def spread_ms(self, samples):
        """90th percentile of how late rows are against the envelope: the honest timing uncertainty."""
        r = sorted(off - self.offset(t) for t, off in samples)
        return max(2.0, r[int(0.9 * (len(r) - 1))]) if r else 2.0


def _stamped(r):
    return r["kind"] not in ("gap", "boot", "hello") and "wall" in r   # those carry a copied or restarted t_ms


def _sample(r):
    return r["t_ms"], r["wall"] * 1000.0 - r["t_ms"]


def _replayed(rows):
    """ids of the rows a recorder drained after a (re)connect: the K2 logged them before the hello, so their lateness
    is the age of the backlog, not clock jitter"""
    hellos = [(r.get("boot_index", 1), r["t_ms"], r["wall"]) for r in rows if r["kind"] == "hello" and "wall" in r]
    return {id(r) for r in rows if _stamped(r) and any(
        b == r.get("boot_index", 1) and r["t_ms"] < t and r["wall"] >= w for b, t, w in hellos)}


def align(rows):
    """-> ({id(row): wall s}, {boot_index: Clock})."""
    old = _replayed(rows)
    by_boot = {}
    for r in rows:
        if _stamped(r):
            live, late = by_boot.setdefault(r.get("boot_index", 1), ([], []))
            (late if id(r) in old else live).append(_sample(r))
    clocks = {b: Clock(live or late) for b, (live, late) in by_boot.items()}
    at = {}
    for r in rows:
        c = clocks.get(r.get("boot_index", 1))
        if _stamped(r) and c:
            at[id(r)] = (r["t_ms"] + c.offset(r["t_ms"])) / 1000.0
        else:
            at[id(r)] = r.get("wall", 0.0)
    return at, clocks


def sync_of(clocks, start):
    boots = []
    for b, c in sorted(clocks.items()):
        s = [(t, off) for t, off in c.samples if (t + off) / 1000.0 >= start]   # t + off is the receive time
        boots.append({"boot": b, "rows": len(s), "spread_ms": round(c.spread_ms(s), 1), "shift_ms": round(c.shift_ms, 1)})
    return {"spread_ms": max((b["spread_ms"] for b in boots), default=2.0), "boots": boots}


# ---- offers --------------------------------------------------------------------------------------

def pdo_text(d):
    k = d.get("kind")
    if k == "fixed":
        return f"fixed {d['mv'] / 1000:g} V {d['ma'] / 1000:g} A"
    if k == "pps":
        return f"pps {d['min_mv'] / 1000:g}-{d['max_mv'] / 1000:g} V {d['max_ma'] / 1000:g} A"
    if k == "variable":
        return f"variable {d['min_mv'] / 1000:g}-{d['max_mv'] / 1000:g} V {d['max_ma'] / 1000:g} A"
    if k == "battery":
        return f"battery {d['min_mv'] / 1000:g}-{d['max_mv'] / 1000:g} V {d['max_mw'] / 1000:g} W"
    if k == "epr-avs":
        return f"epr-avs {d['min_mv'] / 1000:g}-{d['max_mv'] / 1000:g} V {d['pdp_w']:g} W"
    if k == "spr-avs":
        return f"spr-avs 9-15 V {d['ma_9_15v'] / 1000:g} A, 15-20 V {d['ma_15_20v'] / 1000:g} A"
    return k or "?"


def offer_texts(words):
    return [pdo_text(pd_trace.decode_pdo(w)[0]) for w in words if w]


def offered_w(words):
    """The largest fixed offer (or EPR AVS PDP): PPS current times its top voltage over-states a port."""
    best = 0.0
    for w in words:
        d = pd_trace.decode_pdo(w)[0] if w else {}
        if d.get("kind") == "fixed":
            best = max(best, d["mv"] * d["ma"] / 1e6)
        elif d.get("kind") == "battery":
            best = max(best, d["max_mw"] / 1000)
        elif d.get("kind") == "epr-avs":
            best = max(best, float(d["pdp_w"]))
    return round(best, 2)


def pick_pdo(offer, args, ceiling, epr):
    """offer = [(pos, mv, ma)] of the fixed PDOs the charger lists now -> the position to request."""
    ok = [(p, mv, ma) for p, mv, ma in offer if mv <= ceiling and (epr or (p <= 7 and mv <= 20000))
          and args.get("over_mv", 0) < mv <= args.get("max_mv", ceiling)]
    if "pdo" in args:
        ok = [o for o in ok if o[0] == args["pdo"]]
    if "mv" in args:
        ok = [o for o in ok if o[1] == args["mv"]]
    if not ok:
        listed = ", ".join(f"{p}: {mv / 1000:g} V" for p, mv, _ in offer) or "none"
        what = f"more than {args['over_mv'] / 1000:g} V" if "over_mv" in args else {k: v for k, v in args.items() if k != "max_mv"} or "the highest"
        raise Failed(f"no fixed offer for {what} within {ceiling / 1000:g} V"
                     f"{'' if epr else ' SPR (--epr allows more)'}; listed: {listed}")
    return max(ok, key=lambda o: (o[1], o[2]))[0]


# ---- events --------------------------------------------------------------------------------------

def _v(mv):
    return f"{mv / 1000:.1f} V"


def _within(start_t, t):
    return f" (some time in the {t - start_t:.1f} s before)" if t - start_t >= 0.5 else ""


def events_of(unit, rows, snap, start, at=None, asked=()):
    """Events of one unit from its recorded rows. snap = {"offer": words by position, "contract": {pos,mv,ma} or None}
    taken before the run; rows before start only prime the decoder and the VBUS state. asked = [(from, to)] wall times
    of the reboots the script asked for."""
    at = at or align(rows)[0]
    out, offer, contract = [], list(snap.get("offer") or []), snap.get("contract")
    pending, vbus_on, cut_t = None, None, 0.0
    level, power_t, rebooted, epr_mode = None, None, False, False   # level = the last settled VBUS
    offer_epr = False   # the list in hand came in EPR mode

    def new_timeline():
        tl = pd_trace.Timeline()
        tl.md.caps = [pd_trace.decode_pdo(w)[0] for w in offer]
        return tl

    def emit(t, event, text, **kw):
        out.append(dict(t=round(t - start, 4), unit=unit, event=event, text=text, **kw))

    def expected(t):
        return any(a <= t <= b for a, b in asked)

    def offers(t, words):
        old, new = offer_texts(offer), offer_texts(words)
        bit = epr_mode or bool(words[0] & EPR_BIT)   # a port in EPR mode has EPR, whatever its list's first word says
        flipped = bool(offer) and (offer_epr or bool(offer[0] & EPR_BIT)) != bit
        if old == new and not flipped:
            return
        a, b = offered_w(offer), offered_w(words)
        diff = list_diff(old, new) if old else []
        if not old:
            text = f"offers listed, {balance.whole(b)}: {', '.join(new)}"
        else:
            text = f"offers changed, {balance.whole(a)} to {balance.whole(b)}: {', '.join(diff) or ('same list' if old == new else 'order')}"
            if flipped:
                text += "; EPR-capable bit " + ("set again" if bit else "cleared")
        emit(t, "offers", text, old=old, new=new, old_w=a, new_w=b, diff=diff, epr_bit=bit, epr_mode=epr_mode)

    rtypes = {v: k for k, v in pd_trace.TYPE_NAMES.items()}
    tl = new_timeline()
    for r in sorted(rows, key=lambda r: at[id(r)]):
        t, kind, live = at[id(r)], r["kind"], at[id(r)] >= start
        if kind == "boot" and r.get("marker") == "boot_boundary":
            if live:
                emit(t, "reboot", "the K2 rebooted" + (" (asked, to detach)" if expected(t) else ""))
                if contract:
                    emit(t, "contract_dropped", "contract dropped")
            offer, contract, pending, epr_mode, offer_epr, rebooted = [], None, None, False, False, True
            tl = new_timeline()
        elif kind == "gap":
            m = (r.get("marker") or {}).get("marker")
            names = {"link_lost": "link lost", "link_back": "link back", "gave_up": "link gave up"}
            if live and m in names and not (m != "gave_up" and expected(t)):
                emit(t, names[m].replace(" ", "_"), names[m])
        elif kind == "power" and r.get("valid"):
            mv = r["vbus_mv"]
            # A folded row stands for span_ms; after a reboot nothing was seen since the old boot's last row.
            since = t - r.get("span_ms", 0) / 1000.0
            if rebooted and power_t is not None:
                since = power_t
            power_t, rebooted = t, False
            if vbus_on is None:
                vbus_on, level = mv >= CUT_MV, mv if mv >= VBUS_LO else None
            cut = vbus_on and r.get("vbus_min", mv) < CUT_MV
            if cut:
                vbus_on, level, cut_t = False, None, t
                if live:
                    emit(t, "vbus_cut", "VBUS cut" + _within(since, t))
            if not vbus_on and mv >= VBUS_LO:
                vbus_on, level = True, mv
                if live:
                    gap = round((t - cut_t) * 1000) if cut_t and not cut else None
                    emit(t, "vbus_back", "VBUS back" + (f" after {gap} ms" if gap is not None else ""), gap_ms=gap)
            want = pending[1] if pending else (contract or {}).get("mv")
            if vbus_on and want and level is not None and abs(mv - want) <= max(300, want * 3 // 100) and abs(mv - level) > 1000:
                if live:
                    emit(t, "vbus_level", f"VBUS {_v(level)} to {_v(mv)}", from_mv=level, to_mv=mv)
                level = mv
        elif kind == "trace" and r.get("type") in rtypes and r.get("raw") is not None:
            typ = r["type"]
            ev = tl.event(rtypes[typ], int(r["t_ms"] * 1000) & 0xFFFFFFFF, bytes.fromhex(r["raw"]))
            msg = ev.get("msg") or {}
            name = msg.get("name")
            if name == "EPR_Mode" and msg.get("sop") == "SOP" and msg.get("objects"):
                action = int(msg["objects"][0], 16) >> 24
                if action in (EPR_MODE_ENTERED, EPR_MODE_EXIT):
                    epr_mode = action == EPR_MODE_ENTERED
            if typ == "RX" and msg.get("sop") == "SOP":
                if name == "Source_Capabilities":
                    words, epr_mode = [int(o, 16) for o in msg.get("objects", [])], False
                    if words:
                        if live:
                            offers(t, words)
                        offer, offer_epr = words, False
                elif (name == "EPR_Source_Capabilities" and not (msg.get("ext_header") or {}).get("request_chunk", True)
                      and len(tl.md.epr_buf) >= tl.md.epr_total > 0):
                    words = [int.from_bytes(tl.md.epr_buf[i:i + 4], "little") for i in range(0, tl.md.epr_total - 3, 4)]
                    if epr_mode:
                        if live:
                            offers(t, words)
                        offer, offer_epr = words, True
                    elif live and any(words[7:]):   # read for information: nothing above 20 V can be asked from it
                        emit(t, "epr_list", "EPR list read: " + ", ".join(offer_texts(words[7:])), pdos=offer_texts(words[7:]))
            elif typ == "TX" and name in ("Request", "EPR_Request") and msg.get("rdo"):
                rdo = msg["rdo"]
                caps = tl.md.caps
                pdo = caps[rdo["pos"] - 1] if 1 <= rdo["pos"] <= len(caps) else {}
                pending = (rdo["pos"], rdo.get("mv", pdo.get("mv")), rdo.get("ma", rdo.get("op_ma")))
                if live:
                    emit(t, "request", f"request sent: PDO {pending[0]}" + _va(pending[1], pending[2]), pos=pending[0],
                         mv=pending[1], ma=pending[2])
            elif typ == "SINK" and ev.get("sink"):
                s = ev["sink"]
                if pending and s["state"] in ("ready", "failed") and s["result"] not in ("ok", "none"):
                    if live:
                        emit(t, "request_refused", f"request not granted: {s['result']}", pos=pending[0], result=s["result"])
                    pending = None
                pos = s["pos"]
                # "held" is the host's raise: a release ends in a ready contract at PDO 1 that is not held
                if s["state"] == "ready" and pos and (s["held"] or contract or (pending and pending[0] == pos)):
                    answered = bool(pending and pending[0] == pos)
                    if answered:
                        new = {"pos": pos, "mv": pending[1], "ma": pending[2]}
                        pending = None
                    elif contract and contract["pos"] == pos:
                        new = contract
                    else:
                        pdo = tl.md.caps[pos - 1] if 1 <= pos <= len(tl.md.caps) else {}
                        new = {"pos": pos, "mv": pdo.get("mv"), "ma": pdo.get("ma")}
                    if new != contract:
                        how = "changed" if contract else "made"
                        if live:
                            emit(t, f"contract_{how}", f"contract {how}: PDO {pos}" + _va(new["mv"], new["ma"]), **new)
                        contract = new
                    elif answered and live:
                        emit(t, "contract_kept", f"contract unchanged: PDO {pos}" + _va(new["mv"], new["ma"]), **new)
                elif contract and (s["state"] == "failed" or (s["state"] == "idle" and not s["held"])):
                    if live:
                        emit(t, "contract_dropped", "contract dropped")
                    contract = None
            elif typ == "RESET" and ev.get("reset") and ev["reset"].startswith("Hard"):
                epr_mode = False
                if live:
                    emit(t, "hard_reset", ev["reset"])
            elif typ == "CC" and live:
                what = "attached" if r["raw"].startswith("01") else "detached"
                emit(t, what, f"CC {what}")
    return out


def _va(mv, ma):
    return (f", {mv / 1000:g} V" if mv else "") + (f" {ma / 1000:g} A" if ma else "")


# ---- report --------------------------------------------------------------------------------------

def _jsonl(path):
    try:
        lines = Path(path).read_text().splitlines()
    except OSError:
        return []
    out = []
    for line in lines:
        try:
            out.append(json.loads(line))
        except ValueError:
            pass
    return out


def load_run(out):
    """run.json. One that never got its end (killed, or still going) ends at the last thing recorded."""
    out = Path(out)
    run = json.loads((out / "run.json").read_text())
    if run["status"] == "running":
        walls = [r.get("wall", 0) for u in run["units"] for r in k2_stream.load_rows(out / u)]
        walls += [s["wall"] for s in _jsonl(out / "steps.jsonl")]
        run.update(status="unfinished", reason="the run never wrote its end: killed, or still going",
                   end_wall=max([run["end_wall"], *walls]))
    return run


def build(out):
    out = Path(out)
    data, merged = collect(out, load_run(out))
    (out / "rig.jsonl").write_text("".join(json.dumps(r, sort_keys=True) + "\n" for r in merged))
    rig_json = {k: v for k, v in data.items() if k != "balance"}
    (out / "rig.json").write_text(json.dumps(rig_json, indent=1, sort_keys=True) + "\n")
    (out / "balance.json").write_text(json.dumps(data["balance"], indent=1, sort_keys=True) + "\n")
    (out / "report.md").write_text(report_md(data))
    return data


def _trace_extra(r):
    """What the analysis needs from a trace row beyond its text: a VBUS record's mV, a mark's code and words."""
    raw = bytes.fromhex(r.get("raw") or "")
    if r.get("type") == "VBUS" and len(raw) >= 2:
        return {"mv": int.from_bytes(raw[:2], "little")}
    if r.get("type") == "MARK" and len(raw) >= 5:
        return {"mark": [raw[0], int.from_bytes(raw[1:3], "little"), int.from_bytes(raw[3:5], "little")]}
    return {}


def collect(out, run):
    """The recordings and the run record (run.json's content) -> (rig.json with "balance", the rows of rig.jsonl). Writes
    nothing."""
    out = Path(out)
    start = run["start_wall"]
    merged, events, units = [], [], {}
    asked = {}
    for w in run.get("asked_reboots", []):
        asked.setdefault(w["unit"], []).append((w["sent"], w["done"] or run["end_wall"]))
    for name, meta in run["units"].items():
        rows = k2_stream.load_rows(out / name)
        at, clocks = align(rows)
        first = run["initial"].get(name, {})
        words = first.get("offer") or []
        units[name] = dict(meta, sync=sync_of(clocks, start), initial={
            "offer": offer_texts(words), "offer_w": offered_w(words), "contract": first.get("contract")})
        events += events_of(name, rows, run["initial"].get(name, {}), start, at, asked.get(name, ()))
        for r in rows:
            t = at[id(r)] - start
            if r["kind"] in KEEP and t >= 0 and not (r["kind"] == "trace" and r.get("type") in QUIET):
                merged.append(dict(t=round(t, 4), unit=name, kind=r["kind"], **{k: r[k] for k in KEEP[r["kind"]] if k in r},
                                   **(_trace_extra(r) if r["kind"] == "trace" else {})))
    steps = {}
    for s in _jsonl(out / "steps.jsonl"):
        t = round(s["wall"] - start, 4)
        st = steps.setdefault(s["n"], {"n": s["n"], "unit": s["unit"], "action": s["action"], "args": s["args"], "t": t,
                                       "settle_s": s["settle_s"], "cmd": [], "rc": None})
        if s["phase"] == "done":
            st.update(done_t=t, cmd=s["cmd"], rc=s["rc"])
            st.update({k: s[k] for k in ("settled", "settle_ms", "refused", "left", "fell") if k in s})
        merged.append(dict(t=t, unit=s["unit"], kind="step", n=s["n"], action=s["action"], phase=s["phase"], cmd=s.get("cmd")))
    events.sort(key=lambda e: (e["t"], e["unit"]))
    merged += [dict({k: v for k, v in e.items() if k != "text"}, kind="event", text=e["text"]) for e in events]
    merged.sort(key=lambda r: (r["t"], r["unit"] or ""))
    pair = round(sum(sorted((u["sync"]["spread_ms"] for u in units.values()), reverse=True)[:2]), 1)
    data = {"scenario": run["scenario"], "status": run["status"], "reason": run["reason"], "notes": run["notes"],
            "start_wall": start, "duration_s": round(run["end_wall"] - start, 3), "units": units, "sync_pair_ms": pair,
            "steps": [steps[n] for n in sorted(steps)], "events": events}
    data["outline"] = outline(data)
    if run.get("balance"):
        data["balance_run"] = run["balance"]
    if run.get("epr"):
        data["epr"] = True
    data["balance"] = k2_rig_model.extend(balance.analyse(data, merged), data["units"])
    return data, merged


def outline(d):
    """The steps with what each unit showed during each, in words: report.md and the web view print the same."""
    bounds = [s["t"] for s in d["steps"]] + [float("inf")]
    before = [{"unit": e["unit"], "text": f"+{e['t'] * 1000:.0f} ms: {e['text']}"} for e in d["events"] if e["t"] < bounds[0]]
    steps = []
    for i, s in enumerate(d["steps"]):
        window = [e for e in d["events"] if s["t"] <= e["t"] < bounds[i + 1]]
        asked = next((e for e in window if e["unit"] == s["unit"] and e["event"] == "request"), None)
        units, notes = {}, []
        for name in d["units"]:
            mine = [e for e in window if e["unit"] == name]
            lines = units[name] = []
            for e in mine:
                after = f"+{(e['t'] - s['t']) * 1000:.0f} ms"
                if asked and name != s["unit"] and e["t"] >= asked["t"]:
                    after += f" ({(e['t'] - asked['t']) * 1000:.0f} ms after {s['unit']}'s Request)"
                lines.append(f"{after}: {e['text']}")
            if not mine:
                lines.append("no change")
            elif all(e["event"] == "request" for e in mine):
                lines.append("no outcome seen for the request")
        for x, y in zip(window, window[1:]):
            if x["unit"] != y["unit"] and (y["t"] - x["t"]) * 1000 < d["sync_pair_ms"]:
                notes.append("order not resolved: " + " / ".join(f"{e['unit']} {e['event'].replace('_', ' ')}" for e in (x, y)))
        steps.append({"n": s["n"], "unit": s["unit"], "action": s["action"], "t": s["t"],
                      "title": " ".join(filter(None, (s["unit"], s["action"]))),
                      "args": json.dumps(s["args"]) if s["args"] else "", "cmd": "; ".join(s["cmd"]) or "no command",
                      "rc": s["rc"] or 0, "units": units, "notes": notes})
    return {"before": before, "steps": steps}


def unit_title(units, name):
    """"A", or "A (C1)" when the run named the charger port."""
    port = (units.get(name) or {}).get("port_name")
    return f"{name} ({port})" if port else name


def report_md(d):
    md = [f"# K2 rig: {d['scenario']}", "", f"- status: {d['status']}" + (f" ({d['reason']})" if d["reason"] else "")]
    for name, u in d["units"].items():
        c = u.get("charger") or {}
        shift = sum(b["shift_ms"] for b in u["sync"]["boots"])
        md.append(f"- unit {unit_title(d['units'], name)}: K2 {u['id']}, {u.get('chip')}, firmware {u.get('firmware')}; charger "
                  + (f"{c.get('vendor')} {c.get('model')} {c.get('vid', 0):04x}:{c.get('pid', 0):04x}" if c else "not identified")
                  + (f"; cable presented: {u['cable']}" if "cable" in u else "")   # older runs did not record one
                  + ("" if u.get("cable", NO_CABLE) == NO_CABLE else
                     " (the charger read it)" if u.get("cable_read") else " (the charger did not read it)")
                  + f"; sync spread {u['sync']['spread_ms']:g} ms"
                  + (f"; detaches with {u['detach_with']}" if u.get("detach_with") else "")
                  + (f"; the K2 clock moved {shift:+.0f} ms against the PC (mapped)" if abs(shift) >= u["sync"]["spread_ms"] else ""))
    md.append(f"- events of different units closer than {d['sync_pair_ms']:g} ms have no known order")
    md += [f"- note: {n}" for n in d["notes"]]
    o = d.get("outline") or outline(d)
    if o["before"]:
        md += ["", "## Before the first step", ""]
        md += [f"- {b['unit']} {b['text']}" for b in o["before"]]
    for s in o["steps"]:
        md += ["", f"## Step {s['n']}: {s['title']}" + (f" {s['args']}" if s["args"] else ""), ""]
        md.append(f"- at {s['t']:.3f} s: {s['cmd']}" + (f" (exit {s['rc']})" if s["rc"] else ""))
        for name, lines in s["units"].items():
            md += [f"- {name} {line}" if line.startswith("+") else f"- {name}: {line}" for line in lines]
        md += [f"- {n}" for n in s["notes"]]
    if d.get("balance"):
        md[md.index("") if "" in md else len(md):0] = [""] + balance.report_lines(d["balance"])   # before the steps
    return "\n".join(md) + "\n"


# ---- scenarios -----------------------------------------------------------------------------------

def _s(unit, action, **args):
    return {"unit": unit, "action": action, "args": args}


def _swap(steps):
    return [dict(s, unit={"A": "B", "B": "A"}.get(s["unit"], s["unit"])) for s in steps]


_ATTACH = [_s("A", "attach"), _s("B", "attach")]
_BOTH = [_s("A", "ask"), _s("B", "ask"), _s("A", "release"), _s("B", "release")]
BUILTIN = {
    "baseline": ("both attached, hold", _ATTACH + [_s("A", "hold")]),
    "ask": ("B asks its highest fixed offer, then back to 5 V", _ATTACH + [_s("B", "ask"), _s("B", "release")]),
    "ask-both": ("A asks high, then B, then they release in the same order", _ATTACH + _BOTH),
    "swap": ("ask-both with the units exchanged", _swap(_ATTACH + _BOTH)),
    "replug": ("B lets go of its port (Rd off) and attaches again", _ATTACH + [_s("B", "detach"), _s("B", "attach")]),
    "join-leave": ("A attaches, B joins, B leaves, A leaves", _ATTACH + [_s("B", "detach"), _s("A", "detach")]),
}


def load_scenario(name, settle=None):
    """A built-in name or a JSON file -> (name, steps), validated as a whole."""
    if name in BUILTIN:
        label, steps = name, BUILTIN[name][1]
    else:
        try:
            doc = json.loads(Path(name).read_text())
            label, steps = str(doc.get("name") or Path(name).stem), list(doc["steps"])
        except (OSError, ValueError, KeyError, TypeError, AttributeError) as e:
            raise Refused(f"no built-in scenario {name!r} and not a scenario file: {e}") from e
    out = []
    for n, s in enumerate(steps, 1):
        def bad(why):
            raise Refused(f"scenario step {n}: {why}")
        if not isinstance(s, dict) or s.get("action") not in ACTIONS:
            bad(f"action must be one of {', '.join(ACTIONS)}")
        action, args, unit = s["action"], s.get("args") or {}, s.get("unit")
        if unit not in UNITS and not (action == "hold" and unit is None):
            bad(f"unit must be one of {', '.join(UNITS)}")
        allowed = {"ask": ("pdo", "mv"), "prompt": ("do", "timeout_s")}.get(action, ())
        if not isinstance(args, dict) or any(k not in allowed for k in args):
            bad(f"{action} takes {', '.join(allowed) or 'no args'}")
        if action == "prompt" and args.get("do") not in ("plug", "unplug"):
            bad('prompt needs "do": "plug" or "unplug"')
        wait = settle if settle is not None else s.get("settle_s", SETTLE_S[action])
        if not isinstance(wait, (int, float)) or wait < 0:
            bad("settle_s must be a number of seconds")
        out.append({"unit": unit, "action": action, "args": dict(args), "settle_s": wait})
    if not out:
        raise Refused("the scenario has no steps")
    return label, out


# ---- runner --------------------------------------------------------------------------------------

def remote_cmd(port, words):
    return [sys.executable, os.path.join(TOOLS, "k2_remote.py"), "--json", "--k2", port, *words]


def recorder_cmd(port, out, hz):
    return [sys.executable, os.path.join(TOOLS, "k2_stream.py"), "record", "--out", str(out), "--k2", port,
            "--kinds", f"log,trace,run,power={hz}", "--quiet", "--reconnect-wait", "30"]


class Recorder:
    def __init__(self, port, out, hz):
        self.log = open(f"{out}.recorder.log", "w")
        self.p = subprocess.Popen(recorder_cmd(port, out, hz), stdout=self.log, stderr=subprocess.STDOUT,
                                  env=dict(os.environ, K2_DEVICE=port), start_new_session=True)

    def poll(self):
        return self.p.poll()

    def stop(self):
        if self.p.poll() is None:
            self.p.terminate()
            try:
                self.p.wait(10)
            except subprocess.TimeoutExpired:
                self.p.kill()
                self.p.wait()
        self.log.close()
        return self.p.returncode


class Env:
    """Everything that touches the PC or a K2; tests replace it."""
    list_k2s = staticmethod(k2_select.list_k2s)
    probe = staticmethod(k2_lock.probe)
    spawn = staticmethod(Recorder)
    now = staticmethod(time.time)
    sleep = staticmethod(time.sleep)

    def say(self, text):
        print(text, flush=True)

    def pair(self, port1, words1, port2, words2, gap_s):
        """Two commands gap_s apart, each on its own K2, neither waiting for the other. -> the two results of run()."""
        out = [None, None]

        def one(i, port, words):
            out[i] = self.run(port, words)

        first = threading.Thread(target=one, args=(0, port1, words1))
        first.start()
        time.sleep(gap_s)
        one(1, port2, words2)
        first.join()
        return out

    def run(self, port, words):
        end = time.monotonic() + BUSY_S
        try:
            while True:
                r = subprocess.run(remote_cmd(port, words), capture_output=True, text=True, timeout=30,
                                   env=dict(os.environ, K2_DEVICE=port), start_new_session=True)
                # 2 = nothing was sent: the K2's lock or port is taken, or this k2_remote.py does not know the word
                if r.returncode != 2 or "invalid choice" in r.stderr or time.monotonic() >= end:
                    break
                time.sleep(0.5)
        except subprocess.TimeoutExpired:
            return 124, None, "host timeout"
        try:
            data = json.loads(r.stdout)
        except ValueError:
            data = None
        return r.returncode, data, (r.stderr.strip().splitlines() or [""])[-1]


def cable_id(text):
    """'none', or a built-in e-marker by id, name or label (with or without "builtin:") -> 'none' or its id; None when
    it is neither."""
    t = str(text).strip().lower().removeprefix("builtin:")
    if t == NO_CABLE:
        return NO_CABLE
    i = kr.parse_builtin(t)
    if i is None:
        i = next((k for k, label in kr.BUILTIN_LABELS.items() if label.lower() == t), None)
    return 4 if i == 3 else i       # 3 is retired: the K2 reads it as 4


def cable_label(i):
    return NO_CABLE if i == NO_CABLE else kr.BUILTIN_LABELS[i]


def cables_of(a, ids):
    """--cable and --cable-a/-b/-c -> {unit: 'none' or a built-in id}."""
    out = {}
    for u in UNITS:
        said = getattr(a, f"cable_{u.lower()}")
        if said is not None and u not in ids:
            raise Refused(f"--cable-{u.lower()} without --{u.lower()}")
        if u in ids:
            said = said if said is not None else a.cable if a.cable is not None else NO_CABLE
            out[u] = cable_id(said)
            if out[u] is None:
                raise Refused(f"unknown cable {said!r}: none, or a built-in by id or name "
                              f"({', '.join(sorted(kr.BUILTIN_NAMES))})")
    return out


class Rig:
    def __init__(self, env, ids, out, epr, hz, names=None):
        self.env, self.ids, self.out, self.epr, self.hz = env, ids, out, epr, hz
        self.names = names or {}
        self.cables = {}            # unit -> 'none' or a built-in id (--cable)
        self.cable_fw = set()       # units whose firmware can present one: every attach says which
        self.no_pd_detach = set()   # units whose firmware has no `pd detach`: they reboot instead
        self.ports, self.meta, self.initial = {}, {}, {}
        self.recorders, self.notes, self.detached = {}, [], set()
        self.in_epr = set()         # units that asked for EPR mode and have not left it
        self.unsure, self.asked = set(), []   # a detach sent but not confirmed; the reboots asked for
        self.sent, self.start, self.n = False, None, 0
        self.recording, self.label = False, None

    def who(self, unit):
        return f"unit {unit} ({self.ports[unit]})"

    def ask_k2(self, unit, *words):
        rc, data, err = self.env.run(self.ports[unit], list(words))
        if rc or data is None:
            raise Failed(f"{self.who(unit)} does not answer `{' '.join(words)}`: exit {rc} {err}".rstrip())
        return data

    def preflight(self):
        """Every reason to refuse, before anything is sent."""
        k2s = self.env.list_k2s()
        for unit, ident in self.ids.items():
            if ident.strip() in ("", k2_select.ANY):
                raise Refused(f"unit {unit}: name one K2 (port path), not {ident!r}")
            try:
                k = k2_select.find(ident, k2s)
            except k2_select.K2SelectError as e:
                raise Refused(f"unit {unit}: {e}") from e
            if k["port"] in self.ports.values():
                raise Refused(f"unit {unit}: {ident} is the same K2 as another unit")
            self.ports[unit] = k["port"]
            if k["mode"] != "app":
                raise Refused(f"{self.who(unit)} is in {k['mode']} mode, not the app")
            holder = self.env.probe(k["port"])
            if holder:
                raise Refused(f"{self.who(unit)} is busy: {holder}")
        try:
            for unit in self.ids:
                self.read_unit(unit)
        except Failed as e:
            raise Refused(str(e)) from e

    def read_unit(self, unit):
        state = self.ask_k2(unit, "state")
        if state.get("inline") is not False:
            raise Refused(f"{self.who(unit)} is inline (a live sink is attached) or does not say; both need the charger alone")
        if state.get("busy", "none") != "none":
            raise Refused(f"{self.who(unit)} is running {state['busy']}: a release would cancel it")
        ping = self.ask_k2(unit, "ping")
        pdos = self.ask_k2(unit, "pdos")
        pd = self.ask_k2(unit, "pd", "status")
        if pd.get("pin") != 0:
            raise Refused(f"{self.who(unit)} is powered by the charger (or does not say): every run starts by detaching "
                          "it, and it would go dark. Power it from the host")
        wanted = self.cables.get(unit, NO_CABLE)
        if "cable" in pd:
            self.cable_fw.add(unit)
        elif wanted != NO_CABLE:   # an older K2 might drop the choice and attach without the cable
            raise Refused(f"{self.who(unit)}: --cable is not supported by this firmware")
        live = pdos.get("valid") and not (pdos.get("stale") or pdos.get("waiting"))
        self.initial[unit] = {
            "offer": [p["raw"] for p in pdos.get("pdos", [])] if live else [],
            "contract": {k: pd[k] for k in ("pos", "mv", "ma")} if pd.get("held") and pd.get("pos") else None}
        monitor = ping.get("monitor")
        self.meta[unit] = {"id": self.ports[unit], "chip": monitor, "hw": ping.get("hw"), "firmware": ping.get("version"),
                           "charger": self.charger(unit), "ceiling_mv": kr.request_ceiling_mv(monitor)}
        self.meta[unit]["cable"] = cable_label(wanted)
        if wanted != NO_CABLE:
            self.meta[unit]["cable_read"] = False
        if self.names.get(unit):
            self.meta[unit]["port_name"] = self.names[unit]

    def charger(self, unit):
        d = self.ask_k2(unit, "identity")
        return {k: d.get(k) for k in ("vid", "pid", "vendor", "model")} if d.get("valid") else None

    # -- the cable a port presents --

    def attach_words(self, unit, cable=None):
        if unit not in self.cable_fw:
            return ["pd", "attach"]
        return ["pd", "attach", "--cable", str(self.cables.get(unit, NO_CABLE) if cable is None else cable)]

    def note_cables(self):
        """After a step: each attached unit with a cable still presents it, and has the charger read it?"""
        for unit, wanted in self.cables.items():
            if wanted == NO_CABLE or unit in self.detached or unit in self.unsure:
                continue
            pd = self.ask_k2(unit, "pd", "status")
            if cable_id(pd.get("cable")) not in (wanted, None):
                raise Failed(f"{self.who(unit)} presents cable {pd.get('cable')!r}, not {cable_label(wanted)}")
            if pd.get("cable_asked"):
                self.meta[unit]["cable_read"] = True

    # -- steps --

    def try_send(self, unit, words):
        """One command; a K2 that says a scan still owns its ports (the read after an attach) is asked again."""
        self.sent = True
        for again in range(BUSY_TRIES, -1, -1):
            rc, data, err = self.env.run(self.ports[unit], list(words))
            if not rc or not again or not any(w in err for w in BUSY_WORDS):
                return rc, data, err
            self.env.sleep(1.0)

    def send(self, unit, *words):
        rc, data, err = self.try_send(unit, words)
        if rc:
            raise Failed(f"{self.who(unit)}: `{' '.join(words)}` failed: exit {rc} {err}".rstrip())
        return data

    def step_row(self, n, step, phase, cmd=(), rc=None):
        with open(self.out / "steps.jsonl", "a") as f:
            f.write(json.dumps(dict(step, n=n, phase=phase, cmd=list(cmd), rc=rc, wall=self.env.now())) + "\n")

    def act(self, n, step):
        unit, action, args = step["unit"], step["action"], step["args"]
        self.step_row(n, step, "sent")
        cmd, rc = [], None
        try:
            if action == "attach":
                words = self.attach_words(unit)
                cmd = [" ".join(words)]
                self.send(unit, *words)
                self.detached.discard(unit)
            elif action == "release":
                self.back_to_5v(unit, cmd)
            elif action == "ask":
                self.request(unit, args, cmd)
            elif action == "detach":
                cmd = [self.detach(unit)]
            elif action == "prompt":
                self.prompt(unit, args)
            rc = 0
        finally:
            self.step_row(n, step, "done", cmd, rc)

    def request(self, unit, args, cmd):
        """Asks an offer of the list. With --epr, a charger that says it can do EPR and whose EPR list is not known yet is
        asked for it first: `pd request 0` enters EPR mode and the list comes with it. cmd gets the words sent."""
        d = self.ask_k2(unit, "pdos")
        most = args.get("max_mv", self.meta[unit]["ceiling_mv"])
        if (self.epr and "pdo" not in args and "mv" not in args and most > 20000 and not self.epr_known(d)
                and self.offers_epr(d)):
            self.enter_epr(unit, cmd)
        pos = self.choose(unit, args)
        cmd.append(f"pd request {pos} --confirm")
        if pos > 7:
            self.in_epr.add(unit)
        self.send(unit, "pd", "request", str(pos), "--confirm")

    @staticmethod
    def offers_epr(d):
        return bool(d.get("valid") and d.get("pdos") and d["pdos"][0]["raw"] & EPR_BIT)

    @staticmethod
    def epr_known(d):
        """`pdos` holds an EPR list that counts now: the live one in EPR mode, or one read before."""
        return len(d.get("pdos", [])) > 7 or bool((d.get("epr_list") or {}).get("listed"))

    def enter_epr(self, unit, cmd):
        cmd.append("pd request 0 --confirm")
        self.in_epr.add(unit)
        rc, _, err = self.try_send(unit, ["pd", "request", "0", "--confirm"])
        if not rc and self.wait(EPR_WAIT_S, lambda: len(self.ask_k2(unit, "pdos").get("pdos", [])) > 7):
            return
        self.in_epr.discard(unit)
        cmd.append(" ".join(BACK_TO_5V))
        self.try_send(unit, BACK_TO_5V)   # the hold, which the K2 may have dropped with the refused entry
        raise Failed(f"{self.who(unit)}: EPR mode not entered: " + (f"`pd request 0` failed: exit {rc} {err}".rstrip() if rc else
                     f"no EPR list {EPR_WAIT_S:g} s after `pd request 0`"))

    def back_to_5v(self, unit, cmd):
        """5 V with the contract held. `pd request 1` alone would stay in EPR mode, with the EPR list: `pd release` leaves it."""
        if unit in self.in_epr:
            cmd.append("pd release")
            self.send(unit, "pd", "release")
            if not self.wait(EPR_WAIT_S, lambda: 0 < len(self.ask_k2(unit, "pdos").get("pdos", [])) <= 7):
                self.notes.append(f"{self.who(unit)}: still on its EPR list {EPR_WAIT_S:g} s after `pd release`")
            self.in_epr.discard(unit)
        cmd.append(" ".join(BACK_TO_5V))
        self.send(unit, *BACK_TO_5V)

    def detach(self, unit):
        """Takes the unit off the charger: `pd detach`, else a reboot. -> the words that were sent."""
        self.in_epr.discard(unit)
        if unit not in self.no_pd_detach:
            self.unsure.add(unit)   # a Ctrl-C from here on: release() must cover both ends
            rc, _, err = self.try_send(unit, ["pd", "detach"])
            if not rc:
                self.meta[unit]["detach_with"] = "pd detach"
                if not self.wait(DETACH_S, lambda: self.ask_k2(unit, "state").get("vbus_mv", LET_GO_MV) < LET_GO_MV):
                    raise Failed(f"{self.who(unit)}: VBUS is still up {DETACH_S:g} s after `pd detach`")
                self.detached.add(unit)
                self.unsure.discard(unit)
                return "pd detach"
            self.unsure.discard(unit)   # refused: the K2 did nothing
            if not any(w in err for w in UNSUPPORTED):
                raise Failed(f"{self.who(unit)}: `pd detach` failed: exit {rc} {err}".rstrip())
            self.no_pd_detach.add(unit)
            self.env.say(f"{self.who(unit)}: this firmware has no `pd detach`, detaching by reboot")
        self.reboot_off(unit)
        self.meta[unit]["detach_with"] = "reboot"
        return "reboot"

    def reboot_off(self, unit):
        """Reboot: the K2 drops Rd and stays off the port until `pd attach`. Its own VBUS says whether it did."""
        ask = self.reboot_begins(unit)
        self.send(unit, "reboot")
        self.reboot_ends(unit, ask)

    def reboot_begins(self, unit, later=0.0):
        ask = {"unit": unit, "sent": self.env.now() + later, "done": None}
        self.asked.append(ask)
        self.unsure.add(unit)
        self.save()   # a killed run's report must still know this reboot was asked for
        return ask

    def reboot_ends(self, unit, ask):
        last = {}

        def off():
            rows = k2_stream.load_rows(self.out / unit)
            boots = [r for r in rows if r.get("marker") == "boot_boundary" and r.get("wall", 0) >= ask["sent"]]
            power = [r for r in rows if r["kind"] == "power" and r.get("valid")
                     and boots and r.get("boot_index", 1) >= boots[-1].get("boot_index", 1)]
            if power:
                last["mv"] = power[-1]["vbus_mv"]
            return bool(power) and last["mv"] < OFF_MV

        if not self.wait(REBOOT_S, off):
            seen = f"it still sees {_v(last['mv'])}" if last else "its recorder did not see it come back"
            raise Failed(f"{self.who(unit)}: not detached after the reboot: {seen}")
        ask["done"] = self.env.now()
        self.unsure.discard(unit)
        self.detached.add(unit)
        self.save()

    def start_detached(self):
        """Step 0: the first attach shows the charger's full list only if neither unit is on it."""
        step = {"unit": None, "action": "start", "args": {}, "settle_s": SETTLE_S["detach"]}
        self.step_row(0, step, "sent")
        cmd, rc = [], None
        try:
            for unit in self.ports:
                if self.ask_k2(unit, "state").get("vbus_mv", OFF_MV) < OFF_MV:
                    self.detached.add(unit)
            for unit in self.ports:
                if unit not in self.detached:
                    cmd.append(f"{unit}: {self.detach(unit)}")
            rc = 0
        finally:
            self.step_row(0, step, "done", cmd or ["all already detached"], rc)
        if cmd:
            self.wait(step["settle_s"])

    def choose(self, unit, args):
        d = self.ask_k2(unit, "pdos")
        if not d.get("valid") or d.get("stale") or d.get("waiting"):
            raise Failed(f"{self.who(unit)} has no current offer list to choose from")
        words = {i + 1: p["raw"] for i, p in enumerate(d.get("pdos", []))}
        epr_list = d.get("epr_list") or {}
        # the K2 keeps the list it read even after the charger withdraws EPR (a second port taken)
        if epr_list.get("listed") and not epr_list.get("held") and words.get(1, 0) & EPR_BIT:
            for p in epr_list.get("pdos", []):
                words.setdefault(p["pos"], p["raw"])
        offer = []
        for pos, w in sorted(words.items()):
            pdo = pd_trace.decode_pdo(w)[0] if w else {}
            if pdo.get("kind") == "fixed":
                offer.append((pos, pdo["mv"], pdo["ma"]))
        try:
            return pick_pdo(offer, args, self.meta[unit]["ceiling_mv"], self.epr)
        except Failed as e:
            raise Failed(f"{self.who(unit)}: {e}") from e

    def prompt(self, unit, args):
        """The operator moves a cable; the unit's own recording says when."""
        do, timeout = args["do"], args.get("timeout_s", 60)
        since = self.env.now()
        self.env.say(f">>> {do.upper()} {self.who(unit)} {'into' if do == 'plug' else 'from'} the charger now ({timeout:g} s)")
        want = ("attached", "vbus_back") if do == "plug" else ("detached", "vbus_cut")

        def seen():
            events = events_of(unit, k2_stream.load_rows(self.out / unit), self.initial[unit], since)
            return any(e["event"] in want for e in events)

        if not self.wait(timeout, seen):
            raise Failed(f"{self.who(unit)}: no {do} seen within {timeout:g} s")

    # -- watching --

    def check(self):
        for unit, rec in self.recorders.items():
            if rec.poll() is not None:
                raise Failed(f"{self.who(unit)}: its recorder stopped (see {unit}.recorder.log)")
            asks = [(a["sent"], a["done"] or float("inf")) for a in self.asked if a["unit"] == unit]
            boots = [r.get("wall", 0) for r in _jsonl(self.out / unit / "boot.jsonl")
                     if r.get("marker") == "boot_boundary" and r.get("wall", 0) >= self.start]
            mine = [sum(a <= w <= b for w in boots) for a, b in asks]
            if sum(mine) != len(boots):
                raise Failed(f"{self.who(unit)} rebooted")
            if any(n > 1 for n in mine):
                raise Failed(f"{self.who(unit)} rebooted twice after one asked reboot")
            for r in _jsonl(self.out / unit / "gaps.jsonl"):
                m, wall = (r.get("marker") or {}).get("marker"), r.get("wall", 0)
                if wall >= self.start and (m == "gave_up" or (m == "link_lost" and not any(a <= wall <= b for a, b in asks))):
                    raise Failed(f"{self.who(unit)}: link lost")

    def lease(self):
        """Reading the lease also refreshes it: a raised output is dropped by the K2 after 30 s of silence."""
        for unit in self.ports:
            d = self.ask_k2(unit, "lease")
            if d.get("ended") in ("expired", "host gone"):
                note = f"{self.who(unit)}: the K2 ended its host lease ({d['ended']}) and may have released by itself"
                if note not in self.notes:
                    self.notes.append(note)

    def wait(self, s, done=None, lease=True):
        """Records for s seconds, or until done(); every unit watched and its lease kept."""
        end = self.env.now() + s
        next_lease = self.env.now() + LEASE_S
        while self.env.now() < end:
            self.env.sleep(min(TICK_S, max(0.01, end - self.env.now())))
            self.check()
            if lease and self.env.now() >= next_lease:
                self.lease()
                next_lease += LEASE_S
            if done and done():
                return True
        if lease:
            self.lease()
        return False

    def record(self):
        for unit, port in self.ports.items():
            self.recorders[unit] = self.env.spawn(port, self.out / unit, self.hz)
        end = self.env.now() + HELLO_S
        for unit, rec in self.recorders.items():
            while not _jsonl(self.out / unit / "boot.jsonl"):
                if rec.poll() is not None or self.env.now() >= end:
                    raise Failed(f"{self.who(unit)}: the recorder got no hello (see {unit}.recorder.log)")
                self.env.sleep(0.1)

    def release(self):
        """Every unit back on the charger at 5 V and released, each tried whatever the other does. `pd attach` on a unit
        that is attached already is a hold, which the next run would trip over, so the release always comes last.
        A unit that presented a cable is attached once more without it. -> (commands, what failed)."""
        off = [u for u in self.ports if u in self.unsure or u in self.detached or self.cables.get(u, NO_CABLE) != NO_CABLE]
        todo = [(u, self.attach_words(u, NO_CABLE)) for u in off] + [(u, ["pd", "release"]) for u in self.ports]
        cmds, bad = [], []
        for k, (unit, words) in enumerate(todo):
            if off and k == len(off):
                self.env.sleep(RELEASE_WAIT_S)
            cmds.append(f"{unit}: {' '.join(words)}")
            try:
                rc, _, err = self.env.run(self.ports[unit], words)
                if rc:
                    self.env.sleep(1.0)
                    rc, _, err = self.env.run(self.ports[unit], words)
            except Exception as e:   # noqa: BLE001 - the other unit must still be tried
                rc, err = -1, repr(e)
            if rc:
                bad.append(f"`{' '.join(words)}` failed on {self.who(unit)}: exit {rc} {err}; check it by hand".rstrip())
        return cmds, bad

    def steps(self, steps):
        self.start_detached()
        for n, step in enumerate(steps, 1):
            self.n = n
            self.env.say(f"step {n}/{len(steps)}: {step['unit'] or ''} {step['action']}")
            self.act(n, step)
            self.check()
            self.wait(step["settle_s"])
            self.note_cables()
            unit = step["unit"]
            if step["action"] == "attach" and self.meta[unit]["charger"] is None:
                self.meta[unit]["charger"] = self.charger(unit)
            self.save()

    def watch(self):
        """Attaches every unit at 5 V, then only records, until Ctrl-C."""
        for n, unit in enumerate(self.ports, 1):
            self.n = n
            step = {"unit": unit, "action": "attach", "args": {}, "settle_s": SETTLE_S["attach"]}
            self.act(n, step)
            self.wait(step["settle_s"], lease=False)   # 5 V holds need no lease, and watch sends nothing else
            self.note_cables()
            if self.meta[unit]["charger"] is None:
                self.meta[unit]["charger"] = self.charger(unit)
        self.n += 1
        step = {"unit": None, "action": "watch", "args": {}, "settle_s": 0}
        self.step_row(self.n, step, "sent")
        self.save()
        self.env.say("watching: plug and unplug what you like on the other ports; Ctrl-C ends")
        next_save = self.env.now() + SAVE_S
        try:
            while True:
                self.env.sleep(TICK_S)
                self.check()
                if self.env.now() >= next_save:
                    self.save()
                    next_save = self.env.now() + SAVE_S
        finally:
            self.step_row(self.n, step, "done", ["no command"], 0)

    def execute(self, label, body, stopped=("failed", "interrupted")):
        """Records, runs body, releases. stopped = the status and reason a Ctrl-C ends with."""
        status, reason = "ok", ""
        self.label = label
        self.start = self.env.now()
        try:
            self.record()
            self.start = self.env.now()
            self.recording = True
            self.save()
            body()
        except Failed as e:
            status, reason = "failed", str(e)
        except KeyboardInterrupt:
            status, reason = stopped
        except Exception as e:   # noqa: BLE001 - the units must still be released
            status, reason = "failed", f"{type(e).__name__}: {e}"
        finally:
            old = {s: signal.signal(s, signal.SIG_IGN) for s in STOP_SIGNALS}
            try:
                self.finish(status, reason)
            finally:
                for s, h in old.items():
                    signal.signal(s, h)

    def run_record(self, label, status, reason):
        return {"scenario": label, "status": status, "reason": reason, "notes": self.notes, "start_wall": self.start,
                "end_wall": self.env.now(), "units": self.meta, "initial": self.initial, "asked_reboots": self.asked, "epr": self.epr}

    def save(self, status="running", reason=""):
        """run.json, replaced whole: written at the start, after each step and at the end."""
        tmp = self.out / "run.json.tmp"
        tmp.write_text(json.dumps(self.run_record(self.label, status, reason), indent=1) + "\n")
        os.replace(tmp, self.out / "run.json")

    def snapshot(self, label):
        """The run record so far, for the live view. None before both recorders are up."""
        if not self.recording:
            return None
        try:
            return copy.deepcopy(self.run_record(label, "running", ""))
        except RuntimeError:   # the runner changed a list while we copied; the next cycle takes it
            return None

    def finish(self, status, reason):
        if self.sent:
            step = {"unit": None, "action": "cleanup", "args": {}, "settle_s": 2}
            self.step_row(self.n + 1, step, "sent")
            cmds, bad = self.release()
            self.notes += bad
            if bad:
                status, reason = "failed", reason or bad[0]
            self.env.sleep(2)
            self.step_row(self.n + 1, step, "done", cmds, 1 if bad else 0)
        for unit, rec in self.recorders.items():
            rec.stop()
        for unit in self.recorders:
            if self.meta[unit]["charger"] is None:
                try:
                    self.meta[unit]["charger"] = self.charger(unit)
                except Failed:
                    pass
        self.save(status, reason)


STOP_SIGNALS = (signal.SIGINT, signal.SIGTERM, signal.SIGHUP)


def _interrupt(signum, frame):
    raise KeyboardInterrupt


def dry_run(env, ids, label, steps, out, hz, watch=False, cables=None):
    out = Path(out or "OUT")
    env.say(f"dry run of {label}: nothing is touched")
    for u, i in ids.items():
        env.say(f"recorder {u}: {' '.join(recorder_cmd(i, out / u, hz))}")
    for u, i in ids.items():
        env.say(f"preflight {u}: {' '.join(remote_cmd(i, []))} state | ping | pdos | pd status | identity")
    words = {"attach": "pd attach", "release": "pd request 1 (5 V, still held)", "ask": "pdos, then pd request <highest fixed offer> --confirm",
             "detach": "pd detach (without it: reboot), then wait for its VBUS near 0", "hold": "(wait)", "prompt": "(operator)"}
    if not watch:
        env.say("0. start: each unit that sees VBUS: pd detach (without it: reboot), then wait for its VBUS near 0")
    for n, s in enumerate(steps, 1):
        w = words[s["action"]]
        cable = (cables or {}).get(s["unit"], NO_CABLE)
        if s["action"] == "attach" and cable != NO_CABLE:
            w += f" --cable {cable}"
        if s["args"]:
            w += f" {json.dumps(s['args'])}"
        head = f"{n}. {s['unit'] or '-'} {s['action']}"
        cmd = "" if s["action"] in ("hold", "prompt") else " ".join(remote_cmd(ids[s["unit"]], [])) + " "
        env.say(f"{head}: {cmd}{w}; then {s['settle_s']:g} s")
    if watch:
        env.say("then: record only, nothing is sent, until Ctrl-C")
        env.say("end, and on any failure: pd release on each unit")
    else:
        env.say("end, and on any failure: pd attach on each detached unit (one with a cable: once more without it), then "
                "pd release on each; lease read every 5 s while waiting")


def show_end(env, server, out):
    """The run is over: the final state to an open page and into view.html. The run's result stands if this fails."""
    try:
        data, rows = collect(out, load_run(out))
        server.publish(*k2_rig_web.texts(out, data, rows), done=True)
        env.say(f"view: {k2_rig_web.write_view(out, data, rows)}")
        server.drain()
    except KeyboardInterrupt:
        pass
    except Exception as e:   # noqa: BLE001
        print(f"k2_rig: web view not written: {type(e).__name__}: {e}", file=sys.stderr)
    finally:
        server.close()


def main(argv=None, env=None):
    env = env or Env()
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--list", action="store_true", help="print the built-in scenarios")
    sub = ap.add_subparsers(dest="cmd")
    def hardware(p, hz=20):
        for u in UNITS:
            p.add_argument(f"--{u.lower()}", required=u == "A", help=f"K2 of unit {u} (port path, k2_select.py list)")
            p.add_argument(f"--name-{u.lower()}", help=f"name of the charger port unit {u} is on, such as C1")
        p.add_argument("--cable", help="e-marker every unit presents on its top plug: none (default) or a built-in by id or "
                                       "name, such as epr-50v")
        for u in UNITS:
            p.add_argument(f"--cable-{u.lower()}", help=f"the same for unit {u} alone")
        p.add_argument("--out")
        p.add_argument("--hz", type=int, default=hz, help="power samples per second")
        p.add_argument("--dry-run", action="store_true")
        p.add_argument("--web", action="store_true", help="serve the view on 127.0.0.1 while the run goes")
        p.add_argument("--port", type=int, help="port of --web (default: any free one)")

    run = sub.add_parser("run", help="run a scenario")
    run.add_argument("scenario", help="a built-in name or a JSON file")
    hardware(run)
    run.add_argument("--epr", action="store_true", help="allow requests above 20 V")
    run.add_argument("--settle", type=float, help="seconds to wait after every step")
    watch = sub.add_parser("watch", help="attach every unit at 5 V and record until Ctrl-C")
    hardware(watch)
    bal = sub.add_parser("balance", help="walk the port states and record how the charger re-balances")
    hardware(bal, hz=50)   # 20 ms windows; unchanged samples fold, so three units add little to the link
    goal = bal.add_mutually_exclusive_group()
    goal.add_argument("--repeats", type=int, default=3, help="times each transition is taken (default 3)")
    goal.add_argument("--minutes", type=float, help="stop after this long instead")
    bal.add_argument("--races", type=int, default=10, help="pairs of actions close together, after the walk (default 10)")
    bal.add_argument("--seed", type=int, help="ties of the walk and the races (printed and stored)")
    bal.add_argument("--mid", action="store_true", help="add the 9 V state")
    bal.add_argument("--epr", action="store_true", help="allow requests above 20 V")
    rep = sub.add_parser("report")
    rep.add_argument("out")
    view = sub.add_parser("view", help="write view.html from a run directory")
    view.add_argument("out")
    a = ap.parse_args(argv)

    if a.list:
        for name, (what, steps) in BUILTIN.items():
            env.say(f"{name}: {what} ({', '.join(f'{s['unit']} {s['action']}' for s in steps)})")
        return 0
    if a.cmd in ("report", "view"):
        if not (Path(a.out) / "run.json").is_file():
            print(f"k2_rig: no run.json in {a.out}", file=sys.stderr)
            return 2
        if a.cmd == "view":
            env.say(str(k2_rig_web.write_view(a.out, *collect(a.out, load_run(a.out)))))
        else:
            env.say(f"{Path(a.out) / 'report.md'}: {build(a.out)['status']}")
            env.say(f"view: {k2_rig_web.write_view(a.out, *collect(a.out, load_run(a.out)))}")
        return 0
    if a.cmd not in ("run", "watch", "balance"):
        ap.print_help()
        return 2

    ids = {u: getattr(a, u.lower()) for u in UNITS if getattr(a, u.lower())}
    names = {u: getattr(a, f"name_{u.lower()}") for u in ids}
    server = None
    try:
        cables = cables_of(a, ids)
        if a.cmd == "run":
            label, steps = load_scenario(a.scenario, a.settle)
            missing = sorted({s["unit"] for s in steps if s["unit"]} - set(ids))
            if missing:
                raise Refused(f"scenario {label} uses unit {', '.join(missing)}: give {', '.join('--' + u.lower() for u in missing)}")
        elif a.cmd == "watch":
            label, steps = "watch", [_s(u, "attach") | {"settle_s": SETTLE_S["attach"]} for u in ids]
        else:
            import k2_rig_explore as explore
            if (a.repeats < 1) or (a.minutes is not None and a.minutes <= 0) or a.races < 0:
                raise Refused("--repeats, --minutes and --races must be positive (--races may be 0)")
            seed = a.seed if a.seed is not None else explore.seed_now()
            label, steps = "balance", []
            for line in explore.describe(len(ids), a.mid, a.repeats, a.minutes, a.races, seed, a.epr):
                env.say(line)
        if a.dry_run:
            if a.cmd == "balance":
                env.say("dry run: nothing is touched. Start: pd detach on each unit (without it: reboot); each step: one of "
                        "pd attach, pd request <offer> --confirm, pd request 1, pd detach"
                        + (", and for EPR pd request 0 --confirm, pd release" if a.epr else "") + "; end: every unit back at 5 V, released"
                        + "".join(f"; unit {u} attaches with --cable {c}" for u, c in cables.items() if c != NO_CABLE))
            else:
                dry_run(env, ids, label, steps, a.out, a.hz, watch=a.cmd == "watch", cables=cables)
            return 0
        if not a.out:
            raise Refused(f"{a.cmd} needs --out DIR")
        out = Path(a.out)
        if any((out / n).exists() for n in ("run.json", "steps.jsonl", *UNITS)):
            raise Refused(f"{out} already holds a run")
        if a.cmd == "balance":
            rig = explore.Explorer(env, ids, out, a.epr, a.hz, names, seed, a.repeats, a.minutes, a.races, a.mid)
        else:
            rig = Rig(env, ids, out, getattr(a, "epr", False), a.hz, names)
        rig.cables = cables
        if a.web:   # before preflight: a busy port refuses with nothing sent
            try:
                server = k2_rig_web.Server(a.port or 0)
            except (OSError, OverflowError) as e:
                raise Refused(f"--web: cannot listen on 127.0.0.1:{a.port}: {e}") from e
        elif a.port is not None:
            raise Refused("--port needs --web")
        rig.preflight()
    except Refused as e:
        print(f"k2_rig: refused: {e}", file=sys.stderr)
        if server:
            server.close()
        return 2
    out.mkdir(parents=True, exist_ok=True)
    live = None
    if server:
        env.say(f"web view: {server.url}")
        live = k2_rig_web.Live(server, out, lambda: rig.snapshot(label), lambda run: collect(out, run))
        live.start()
    old = {s: signal.signal(s, _interrupt) for s in STOP_SIGNALS}
    try:
        if a.cmd == "watch":
            rig.execute(label, rig.watch, stopped=("ok", ""))
        elif a.cmd == "balance":
            rig.execute(label, rig.body, stopped=("stopped", "interrupted"))
        else:
            rig.execute(label, lambda: rig.steps(steps))
    finally:
        for s, h in old.items():
            signal.signal(s, h)
        if live:
            live.stop()
    d = build(out)
    if a.cmd == "balance":
        for f in d["balance"]["findings"]:
            env.say(f"- {f}")
    env.say(f"{d['status']}: {out / 'report.md'}" + (f" ({d['reason']})" if d["reason"] else ""))
    if server:
        show_end(env, server, out)
    elif a.cmd == "balance":
        try:
            env.say(f"view: {k2_rig_web.write_view(out, *collect(out, load_run(out)))}")
        except Exception as e:   # noqa: BLE001 - the run's result stands without its page
            print(f"k2_rig: view.html not written: {type(e).__name__}: {e}", file=sys.stderr)
    return 0 if d["status"] in ("ok", "stopped") else 1


if __name__ == "__main__":
    sys.exit(main())
