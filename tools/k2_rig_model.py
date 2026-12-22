#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Yaraslau Furman
"""What the page's charger diagram and summary read: every situation a balance run recorded, with what followed. Pure code
over balance.json (k2_rig_balance.analyse()): extend(b, units) adds "schema", "model" and "summary".

model["moves"]["<levels before>|<unit> <action>|<split before>"] is one situation:
  same    True: every recording of it ended alike, whatever came before it. "cases" holds that one answer.
          False: they differ. "by" holds the cases per history of the ports in use, "<unit>:<flag>" in attach order:
          h holds its best, R let it go (the last port to do so), r let it go earlier, n has not asked for it since it attached.
          A "+" after it: the port has been at its best EPR offer since it attached and is lower now.
  strict  an answer needs a recorded history even when all of them ended alike: this charger is known to look at it.
A case covers a range of times since the R port let go ("from", "to" in s; None without one) and has "outcomes", the
likeliest first. Nothing here is computed for a situation without a recording.
"""
from collections import Counter

import k2_rig_balance as balance

SCHEMA = 3
ENOUGH = 3               # recordings of each case before a rule gets a headline: fewer is said as "not enough to tell"
QUIET = ("nothing", balance.DIP, "VBUS moved, no new list")
DID = {"attach": "plugged in", "ask": "asked for its best offer", "mid": "asked for 9 V", "epr": "asked for its best EPR offer", "release": "went back to 5 V", "detach": "left"}
CAUSE = {"attach": "A device plugs in", "ask": "A device asks for its best offer", "mid": "A device asks for 9 V",
         "epr": "A device asks for its best EPR offer", "release": "A device goes back to 5 V", "detach": "A device leaves"}
COUNT = {1: "one", 2: "two", 3: "three"}


def watts(w):
    return "no offer" if w is None else balance.whole(w)


def secs(ms):
    return f"{ms / 1000:.2f} s" if ms < 9995 else f"{ms / 1000:.0f} s"


def _median(s):
    return s["median"] if s else 0


def _most(values):
    seen = Counter(repr(v) for v in values)
    return max(values, key=lambda v: seen[repr(v)]) if values else None


def _volts(b):
    """The voltage behind "its best offer" and "its best EPR offer" as held in the recordings, where the run has more than
    one level above 5 V: then the voltage says which. {} otherwise."""
    held = {}
    for t in b["transitions"]:
        for u, e in t["units"].items():
            if t["after"][u] in ("mid", *balance.BEST) and e["contract_after"] and e["contract_after"].get("mv"):
                held.setdefault(t["after"][u], []).append(e["contract_after"]["mv"])
    return {level: f"{_most(mv) / 1000:g} V" for level, mv in held.items()} if len(held) > 1 else {}


def _aims(b, volts):
    """What a port asks for at each level, in words: the voltage, or "its best offer up to 20 V" where it got other ones too."""
    got = {}
    for t in b["transitions"]:
        for u, e in t["units"].items():
            if t["action"] in ("ask", "epr") and u == t["actor"] and e["contract_after"] and (e["contract_after"].get("mv") or 0) > 5000:
                got.setdefault(t["after"][u], set()).add(e["contract_after"]["mv"])
    several = {level: f"its best offer up to {max(mv) / 1000:g} V" for level, mv in got.items() if level in balance.BEST and len(mv) > 1}
    return {**volts, **several}


def _worded(texts, volts):
    return {**texts, **{a: texts[a].replace("its best offer" if a == "ask" else "its best EPR offer", volts[level])
                        for a, level in (("ask", "max"), ("epr", "epr")) if level in volts}}


# ---- the recordings, one record per step ------------------------------------------------------------

def _hit(e):
    """What a change did to a port beyond a new list."""
    return "reset" if e["method"] == "Hard Reset" else "cut" if e["method"].startswith("supply cut") else None


def _dead(effects):
    """The port lost its supply and had not got it back when the recording of the step ended."""
    lost = False
    for e in effects:
        lost = e["dark_open"] if e["role"] == "other" else lost and not e["contract_after"]
    return lost


def _flags(order, ports):
    let_go = [u for u in order if ports[u]["released"] is not None and ports[u]["level"] not in balance.BEST]
    last = max(let_go, key=lambda u: ports[u]["released"], default=None)
    return " ".join(f"{u}:" + ("h" if ports[u]["level"] in balance.BEST else "R" if u == last else "r" if u in let_go else "n")
                    + ("+" if ports[u]["top"] == "epr" != ports[u]["level"] else "") for u in order), last


def _records(b, observations):
    """Every counted step of the walk: the situation before it, and what each port had after it and its follow-ups."""
    names, steps = b["names"], b["transitions"]
    past, orders, order = balance._histories(steps, names), [], []
    for t in steps:
        orders.append(list(order))
        if t["part"] != "outside":
            order = [u for u in order if t["after"][u] != "off"] + [u for u in names if t["after"][u] != "off" and u not in order]
    out = []
    for o in observations:
        t = steps[o["index"]]
        if o["part"] != "cover" or o["failed"] or t["actor"] is None:
            continue
        before = [u for u in orders[o["index"]] if t["before"][u] != "off"]
        hist, last = _flags(before, past[o["index"] - 1]) if before and o["index"] else ("", None)
        since = None
        if last and t["action"] == "attach":
            since = round(t["times"][t["actor"]][1] - past[o["index"] - 1][last]["released"], 1)
        ports = {}
        for u in names:
            e = t["units"][u]
            end = [steps[i]["units"][u] for i in range(o["index"], o["end"] + 1)]
            seen, on = o["obs"][u], steps[o["end"]]["after"][u] != "off"
            asked = {steps[i]["action"] for i in range(o["index"] + 1, o["end"] + 1) if steps[i]["actor"] == u}
            dead = on and _dead(end)   # its last list is history: it offers nothing now
            ports[u] = {"level": steps[o["end"]]["after"][u], "w": seen["w"] if seen and not dead else None,
                        "offers": seen["offers"] if seen else None, "dead": dead,
                        "contract": end[-1]["contract_after"] if on and not dead else None, "epr": end[-1]["epr_after"] if on else None,
                        "mode": bool(on and end[-1].get("epr_mode_after")), "mode0": bool(e.get("epr_mode_before")),
                        "w0": e["w_before"], "contract0": e["contract_before"], "epr0": e["epr_before"], "offers0": e["offers_before"],
                        "react_ms": e["react_ms"], "renegotiate_ms": e["renegotiate_ms"], "dark_ms": e["dark_ms"],
                        "dark_max_ms": e["dark_max_ms"], "dark_open": e["dark_open"], "hit": _hit(e) if e["role"] == "other" else None,
                        "dropped": bool(e["taken_away"]), "gone": e["contract_after"]["mv"] if e.get("level_gone") else None, "again": "attach" if "recover" in asked else "ask" if "reask" in asked else None}
        out.append({"n": t["n"], "unit": t["actor"], "action": t["action"], "before": t["before"], "hist": hist, "since": since,
                    "settled": o["settled"], "ports": ports})
    return out


# ---- one outcome ------------------------------------------------------------------------------------

def _alike(a, b):
    """The same end for every port. An EPR-capable bit the recording had not read yet says nothing."""
    return all(p["offers"] == q["offers"] and p["level"] == q["level"] and (p["hit"], p["dead"]) == (q["hit"], q["dead"])
               and (p["epr"] is None or q["epr"] is None or p["epr"] == q["epr"])
               for p, q in ((a["ports"][u], b["ports"][u]) for u in a["ports"]))


def _group(records):
    groups = []
    for r in sorted(records, key=lambda r: sum(p["epr"] is None for p in r["ports"].values())):
        home = next((g for g in groups if _alike(g[0], r)), None)
        if home:
            home.append(r)
        else:
            groups.append([r])
    return sorted((sorted(g, key=lambda r: r["n"]) for g in groups), key=lambda g: (-len(g), g[0]["n"]))


def _port(seen):
    known = [p["epr"] for p in seen if p["epr"] is not None]
    was = [p["epr0"] for p in seen if p["epr0"] is not None]
    dark = balance.stats([p["dark_ms"] for p in seen])
    return {"level": seen[0]["level"], "w": seen[0]["w"], "epr": known[0] if known else None, "contract": _most([p["contract"] for p in seen]),
            "mode": seen[0]["mode"], "mode0": seen[0]["mode0"], "w0": seen[0]["w0"], "contract0": _most([p["contract0"] for p in seen]), "epr0": _most(was) if was else None,
            "listed": any(p["offers"] != p["offers0"] for p in seen if p["offers0"] is not None),
            "react_ms": balance.stats([p["react_ms"] for p in seen]), "renegotiate_ms": balance.stats([p["renegotiate_ms"] for p in seen]),
            "dark_ms": dark, "dark_max_ms": max((p["dark_max_ms"] or 0 for p in seen), default=0) or None,
            "dark_open": any(p["dark_open"] for p in seen), "hit": seen[0]["hit"], "dead": seen[0]["dead"],
            "dropped": sum(p["dropped"] for p in seen), "gone": _most([p["gone"] for p in seen]), "again": _most([p["again"] for p in seen])}


def _after(p):
    """When the port had its new contract, or when the change reached it."""
    ms = _median(p["react_ms"]) + _median(p["renegotiate_ms"])
    return f" after {secs(ms)}" if ms else ""


def _dark(p):
    return (f"had no power for {secs(p['dark_ms']['median'])}" if p["dark_ms"] else
            f"had a power dip shorter than {secs(p['dark_max_ms'])}" if p["dark_max_ms"] else "")


def _other_text(name, p):
    """One other port's part of the sentence."""
    if p["level"] == "off":
        return f"{name} was off the charger afterwards"
    at = f" after {secs(_median(p['react_ms']))}" if p["react_ms"] else ""
    now = f"now has {watts(p['w'])}"
    if p["dead"]:
        return f"{name} lost power{at} and did not get it back by itself"
    if p["again"] == "attach":
        return f"{name} lost power{at}, came back only when it attached again, and {now}"
    if p["hit"]:
        what = "got a Hard Reset" if p["hit"] == "reset" else "lost power"
        dark = _dark(p) if p["hit"] == "reset" else f"for {secs(p['dark_ms']['median'])}" if p["dark_ms"] else ""
        if p["hit"] == "cut":
            return f"{name} lost power{at}{', ' + dark + ',' if dark else ''} and {now}"
        return f"{name} {what}{at}{', ' + dark if dark else ''} and {now}"
    held, holds = p["contract0"], p["contract"]
    cut = ("" if not p["dropped"] or held == holds else
           f"; its level was no longer offered ({held['mv'] / 1000:g} V), it went to {p['gone'] / 1000:g} V"
           + (f" and got {holds['mv'] / 1000:g} V when it asked again" if p["again"] == "ask" and holds else "") if p["gone"] else
           f", so its contract went from {balance.contract_text(held)} to {balance.contract_text(holds)}")
    if p["mode0"] and p["mode"]:
        return (f"{name} stayed in EPR mode " + (f"and went from {watts(p['w0'])} to {watts(p['w'])}{_after(p)}" if p["w"] != p["w0"] else
                                                 f"with {watts(p['w'])}") + cut)
    if p["w0"] is not None and watts(p["w"]) != watts(p["w0"]):
        epr = " and lost EPR" if p["epr0"] and p["epr"] is False else " and got EPR back" if p["epr0"] is False and p["epr"] else ""
        return f"{name} went from {watts(p['w0'])} to {watts(p['w'])}{epr}{_after(p)}{cut}"
    if p["epr0"] and p["epr"] is False:
        return f"{name} kept {watts(p['w'])} and lost EPR{_after(p)}{cut}"
    if p["epr0"] is False and p["epr"]:
        return f"{name} kept {watts(p['w'])} and got EPR back{_after(p)}"
    if p["listed"]:
        return f"{name} kept {watts(p['w'])} with other offers{_after(p)}{cut}"
    return f"{name} kept {watts(p['w'])}{cut}"


def _own_text(name, action, p):
    if action == "detach":
        return ""
    if action == "attach":
        return f"{name} got {watts(p['w'])}" + (" and EPR" if p["epr"] else "")
    said = f"{name} got {balance.contract_text(p['contract'])}" if p["contract"] else f"{name} got no contract"
    return said + (f" and is now offered {watts(p['w'])}" if p["w"] != p["w0"] and p["w0"] is not None else "")


def _say(names, unit, action, ports, did):
    """One plain sentence: who did what, what the others saw, what the port itself got."""
    others = [_other_text(names[u], p) for u, p in ports.items() if u != unit and p["w0"] is not None]
    own = _own_text(names[unit], action, ports[unit])
    if not others:
        if action == "release":
            return f"{names[unit]} went back to 5 V."
        return f"{names[unit]} {did[action]}" + (f" and {own[len(names[unit]) + 1:]}" if own else "") + "."
    if action == "release":
        own = ""
    return f"{names[unit]} {did[action]}: " + "; ".join(others + ([own] if own else [])) + "."


def _labels(outcomes, names, unit):
    """Each outcome in the few words that tell it from the others."""
    order = [unit] + [u for u in names if u != unit]
    def bits(o, u):
        p = o["ports"][u]
        hit = {"reset": ", Hard Reset", "cut": ", power cut"}.get(p["hit"], "")
        return ("off" if p["level"] == "off" else "no power" if p["dead"] else watts(p["w"])) + (" and EPR" if p["epr"] else "") + hit
    differ = [u for u in order if len({bits(o, u) for o in outcomes}) > 1]
    for k, o in enumerate(outcomes, 1):
        o["label"] = ", ".join(f"{names[u]} {bits(o, u)}" for u in differ) or f"list {k}"


def _outcomes(records, names, splits, did):
    out = []
    for g in _group(records):
        unit, action = g[0]["unit"], g[0]["action"]
        ports = {u: _port([r["ports"][u] for r in g]) for u in names}
        out.append({"n": len(g), "steps": [r["n"] for r in g], "split": splits.id({u: p["offers"] for u, p in g[0]["ports"].items()}),
                    "ports": ports, "say": _say(names, unit, action, ports, did), "settled": all(r["settled"] for r in g)})
    if len(out) > 1:
        _labels(out, names, records[0]["unit"])
    return out


class _Splits:
    """The offers of all ports at one time, numbered: the page compares numbers, not lists."""

    def __init__(self):
        self.seen = {}

    def id(self, offers):
        key = tuple(tuple(o) if o is not None else None for o in offers.values())
        return self.seen.setdefault(key, len(self.seen))


def _cases(records, names, splits, did):
    """By how long ago the best offer was let go, when that is known: the recordings up to the first one that ended
    differently, and the ones from there on. The limits are recorded times, never a made-up threshold."""
    timed = sorted((r for r in records if r["since"] is not None), key=lambda r: r["since"])
    if len(timed) != len(records):
        return [{"from": None, "to": None, "n": len(records), "outcomes": _outcomes(records, names, splits, did)}]
    cut = next((i for i, r in enumerate(timed) if not _alike(r, timed[0])), len(timed))
    return [{"from": part[0]["since"], "to": part[-1]["since"], "n": len(part), "outcomes": _outcomes(part, names, splits, did)}
            for part in (timed[:cut], timed[cut:]) if part]


def _stops(records, names):
    """The states each port was seen in, with the contracts it held there."""
    out = {}
    for u in names:
        held = {}
        for r in records:
            p = r["ports"][u]
            if p["level"] != "off" and p["contract"] and p["contract"].get("mv"):
                held.setdefault(p["level"], []).append((p["contract"]["mv"], p["contract"].get("ma") or 0))
        out[u] = [{"level": "off", "mv": [], "w": 0, "epr": False, "n": sum(r["ports"][u]["level"] == "off" for r in records)}]
        for level in ("idle", "mid", *balance.BEST):
            if level in held:
                mv = sorted({m for m, _ in held[level]})
                out[u].append({"level": level, "mv": mv, "w": max(m * a for m, a in held[level]) / 1e6, "epr": mv[-1] > 20000, "n": len(held[level])})
    return out


def _model(b, records, units, strict):
    names, splits, found = b["names"], _Splits(), {}
    start, did = splits.id({u: None for u in names}), _worded(DID, _aims(b, _volts(b)))
    for r in records:
        before = splits.id({u: r["ports"][u]["offers0"] for u in names})
        found.setdefault((",".join(r["before"][u] for u in names), f"{r['unit']} {r['action']}", before), []).append(r)
    moves = {}
    for (levels, act, before), seen in found.items():
        hists = {}
        for r in seen:
            hists.setdefault(r["hist"], []).append(r)
        m = {"n": len(seen), "same": len(_group(seen)) == 1, "strict": strict and act.endswith(" attach") and "" not in hists, "hists": sorted(hists)}
        if m["same"]:
            since = [r["since"] for r in seen if r["since"] is not None]
            m["cases"] = [{"from": min(since) if len(since) == len(seen) else None, "to": max(since) if len(since) == len(seen) else None,
                           "n": len(seen), "outcomes": _outcomes(seen, names, splits, did)}]
        else:
            m["by"] = {h: _cases(rs, names, splits, did) for h, rs in sorted(hists.items())}
        moves[f"{levels}|{act}|{before}"] = m
    totals = [sum(p["w"] or 0 for p in r["ports"].values()) for r in records if r["settled"]]
    cables = [{"unit": u, "name": names[u], "cable": units.get(u, {}).get("cable", "none"), "read": units.get(u, {}).get("cable_read")} for u in names]
    epr = any(p["epr"] for r in records for p in r["ports"].values())
    asks = {a: did[a].replace("asked", "asks") for a in ("ask", "mid", "epr")}   # for a move the page has no recording of
    return {"epr": epr, "asks": asks, "ports": cables, "stops": _stops(records, names), "start": start, "budget_w": max(totals, default=0), "moves": moves}


# ---- the summary ------------------------------------------------------------------------------------

def _range(values):
    lo, hi = min(values), max(values)
    if _near(lo, hi):
        return watts(lo)
    return f"{watts(lo)[:-2]} to {watts(hi)}"


def _near(lo, hi):
    """One power: offers come in 10 mA steps, so 120.12 + 20.04 W is the 140 W of 100 + 40.05 W."""
    return hi - lo <= max(0.5, 0.01 * hi)


def _looks(b, observations):
    """Settled looks of the walk with their ports in attach order: {"on", "levels", "w" by port, "rank" by attach order}."""
    out, steps = [], b["transitions"]
    for o in observations:
        if (o["part"] == "cover" and o["settled"] and not o["failed"] and balance._complete(o) and any(o["obs"].values())
                and not any(_dead([steps[i]["units"][u] for i in range(o["index"], o["end"] + 1)]) for u in b["names"])):
            on = [u for u in b["names"] if o["obs"][u]]
            order = [u for u in o["order"] if u in on]
            out.append({"on": tuple(on), "levels": o["state"], "n": o["n"], "w": tuple(o["obs"][u]["w"] for u in on), "order": tuple(order),
                        "rank": tuple(o["obs"][u]["w"] for u in order), "epr": [steps[o["end"]]["units"][u]["epr_after"] for u in on],
                        "mode": [bool(steps[o["end"]]["units"][u].get("epr_mode_after")) for u in on]})
    return out


def _rows(looks, key, value, text, names):
    """One row per condition, its splits with their counts. names(look) -> the segments' names."""
    groups = {}
    for x in looks:
        groups.setdefault(key(x), []).append(x)
    rows = []
    for k, seen in sorted(groups.items(), key=lambda g: (len(g[1][0]["on"]), str(g[0]))):
        count = Counter(value(x) for x in seen)
        rows.append({"cond": text(seen[0]), "n": len(seen), "splits": [
            {"w": list(w), "total": round(sum(w), 1), "n": n, "names": names(next(x for x in seen if value(x) == w))} for w, n in count.most_common()]})
    return rows


def _sure(rows):
    return all(len(r["splits"]) == 1 for r in rows)


def _ranks(x):
    return ["First port", "Second port", "Third port"][:len(x["on"])]


def _in_use(names, on):
    said = balance._and([names[u] for u in on])
    return f"{said} in use"


def _case(v):
    """What the first port had done when the second one attached: ("held" | "lower" | "never", the highest level it had asked
    for since it attached). "never": not above the middle level."""
    top = v["top"]
    return ("never" if top not in balance.BEST else "held" if v["level"] == top else "lower"), top


def _join_rows(joins, volts):
    """One row per highest level of the first port, and for its best offers one for holding it and one for being lower now.
    Without volts the run has one level above 5 V, and "its best offer" says it. -> [(case, row)]"""
    if volts:
        most = " at most" if any(v["top"] == "epr" for v in joins) else ""
        at = {level: volts.get(level, "its best offer") for level in ("mid", *balance.BEST)}
        cases = [(("never", "idle"), "The first port never went above 5 V"), (("never", "mid"), f"The first port went to {at['mid']} at most"),
                 (("lower", "max"), f"The first port went to {at['max']}{most} and is lower now"), (("held", "max"), f"The first port holds {at['max']}"
                                                                                                    + (" and went no higher" if most else "")),
                 (("lower", "epr"), f"The first port went to {at['epr']} and is lower now"), (("held", "epr"), f"The first port holds {at['epr']}")]
    else:
        cases = [(("never", "idle"), "The first port never asked for its best offer"), (("lower", "max"), "The first port had gone back from its best offer"),
                 (("held", "max"), "The first port holds its best offer"), (("held", "epr"), "The first port holds its best EPR offer"),
                 (("lower", "epr"), "The first port had gone back from its best EPR offer")]
    rows = []
    for case, text in cases:
        mine = [v for v in joins if _case(v) == case]
        count = Counter(v["w"] for v in mine)
        if mine:
            rows.append((case, {"cond": text, "n": len(mine), "splits": [
                {"w": list(w), "total": round(sum(w), 1), "n": n, "names": ["First port", "Second port"]} for w, n in count.most_common()]}))
    return rows


def _rules(rows, volts):
    """The rows with enough recordings as sentences; a level that is lower now is said with its exceptions."""
    if not volts:
        return []
    groups, higher = {}, any(top == "epr" for (_, top), _ in rows)
    for (kind, top), r in rows:
        first = r["splits"][0]
        if r["n"] >= ENOUGH and first["n"] >= (0.5 if kind == "lower" else 0.9) * r["n"]:
            groups.setdefault((kind, tuple(first["w"]), top if kind == "lower" else ""), []).append((top, first["n"], r["n"]))
    said = []
    for (kind, w, _), at in groups.items():
        where = " or ".join("5 V" if top == "idle" else volts.get(top, "its best offer") for top, _, _ in at)
        n, of = sum(x[1] for x in at), sum(x[2] for x in at)
        gets = f"both ports get {watts(w[0])}" if w[0] == w[1] else f"it gets {watts(w[0])} and the second port {watts(w[1])}"
        below = higher and at[0][0] == "max" and len(at) == 1   # what it held before would change the answer
        cond = {"never": f"has only been at {where}", "held": f"holds {where}" + (" and went no higher" if below else ""),
                "lower": f"went to {where}{' at most' if below else ''} and is lower now"}[kind]
        said.append(f"If the first port {cond}, {gets}" + (f" ({n} of {of})" if n < of else "") + ".")
    return said if len(said) > 1 else []


def _verdict(joins):
    """Does what the first port did decide the split? "history" (yes), "none" (no: the same case ended in both splits) or
    "thin" (not enough recordings of each case). Each case needs ENOUGH recordings, nine in ten alike. A port that is lower
    now is left out: a charger may forget what it had."""
    cases = {}
    for v in joins:
        if _case(v)[0] != "lower":
            cases.setdefault(_case(v), []).append(v["w"])
    usual = {c: Counter(ws).most_common(1)[0] for c, ws in cases.items() if len(ws) >= ENOUGH}
    if any(n < 0.9 * len(cases[c]) for c, (_, n) in usual.items()):
        return "none"
    if len({w for w, _ in usual.values()}) > 1:
        return "history"
    return "none" if usual and len(usual) == len(cases) > 1 else "thin"


def _decider(joins):
    """Which one fact about the first port tells what the second one gets: the highest level it asked for since it
    attached, or the level it holds. It must be right in nine of ten joins, and ENOUGH times more often than the other."""
    i = 1 if len({v["w"][1] for v in joins}) > 1 else 0

    def right(key):
        groups = {}
        for v in joins:
            groups.setdefault(v[key], Counter())[v["w"][i]] += 1
        return sum(max(c.values()) for c in groups.values())
    top, level = right("top"), right("level")
    if max(top, level) >= 0.9 * len(joins) and abs(top - level) >= ENOUGH:
        return ("The highest level the first device asked for decides the split" if top > level else
                "The level the first device holds decides the split")
    return "What the first device did decides what the second one gets"


def _forget(joins, volts):
    """The joins after the first port let its best go, by time. A time limit gets the title only with ENOUGH recordings on
    each side and no overlap; an overlap says there is none; anything else is not enough to tell. Where a port also asked
    for its best EPR offer, only those that never did count: two levels are two stories."""
    usual = {}
    for kind in ("held", "never"):
        ws = [v["w"] for v in joins if _case(v)[0] == kind and v["top"] != "epr"]
        if len(set(ws)) > 1 and Counter(ws).most_common(1)[0][1] < 0.9 * len(ws):
            return None
        if ws:
            usual[kind] = Counter(ws).most_common(1)[0][0]
    best = volts.get("max", "its best offer") if any(v["top"] == "epr" for v in joins) else "its best offer"
    seen = sorted((v for v in joins if _case(v) == ("lower", "max")), key=lambda v: v["since"])
    kinds = {v["w"] for v in seen}
    if len(kinds) != 2 or not usual or len(set(usual.values())) < len(usual) or not set(usual.values()) <= kinds:
        return None
    held = usual.get("held") or next(w for w in kinds if w != usual["never"])
    soon, late = [v["since"] for v in seen if v["w"] == held], [v["since"] for v in seen if v["w"] != held]
    if min(soon) > max(late):   # forgets the wrong way round: no story to tell
        return None
    other = next(w for w in kinds if w != held)
    alike = held[0] == other[0]
    text = (lambda w: watts(w[1])) if alike else (lambda w: f"{watts(w[0])} and {watts(w[1])}")
    who = "the second port got" if alike else "the two ports got"
    ran = lambda v: f"{v[0]:.1f} s" if f"{v[0]:.1f}" == f"{v[-1]:.1f}" else f"{v[0]:.1f} to {v[-1]:.1f} s"
    said = f"Each dot is one time a second device plugged in after the first port had gone back from {best}. "
    if max(soon) > min(late):
        title = "There is no fixed time"
        said += (f"{who.capitalize()} {text(held)} in {len(soon)} of {len(seen)}, {ran(soon)} after that, and {text(other)} in "
                 f"{len(late)} of {len(seen)}, {ran(late)} after. The times overlap.")
    else:
        sure = min(len(soon), len(late)) >= ENOUGH
        title = (f"Time counts: the split changed between {soon[-1]:.1f} and {late[0]:.1f} s" if sure else
                 f"{len(seen)} recordings, not enough to tell")
        said += f"{who.capitalize()} {text(held)} {ran(soon)} after that ({len(soon)} of {len(soon)}) and {text(other)} {ran(late)} after ({len(late)} of {len(late)})."
        if not sure:
            said += f" A time limit needs at least {ENOUGH} recordings on each side."
    rows = sorted(kinds, key=lambda w: (-sum(w), w))
    return {"title": title, "text": said, "rows": [f"{'Second port' if alike else 'Ports'} {text(w)}" for w in rows],
            "n": len(seen), "axis": f"Time since the first port left {best}",
            "dots": [{"s": round(v["since"], 1), "row": rows.index(v["w"]), "step": v["joined"]} for v in seen]}


def _total(many):
    """All splits seen add up to the same power, when there is more than one split."""
    found = {tuple(sorted(x["w"])): sum(x["w"]) for x in many}
    if len(found) < 2 or not _near(min(found.values()), max(found.values())):
        return ""
    return f"{'Both' if len(found) == 2 else f'All {len(found)}'} splits add up to {_range(list(found.values()))}."


def _epr_text(b, looks, volts):
    """When EPR is offered, by the data: to a port alone, to one that shares, and to one already in EPR mode."""
    bits = {True: set(), False: set()}
    for x in looks:
        bits[len(x["on"]) == 1] |= {e for e, mode in zip(x["epr"], x["mode"]) if e is not None and not mode}
    met = [t["after"][u] == "epr" for t in b["transitions"] if t["action"] == "attach" and t["part"] == "cover" and not t["failed"]
           for u in b["names"] if u != t["actor"] and t["before"][u] == "epr"]
    if bits != {True: {True}, False: {False}}:
        return ""
    if not met:
        return " EPR is offered only while one port is in use. No port was in EPR mode when another one attached."
    how = f"stayed there in {sum(met)} of {len(met)}" if any(met) else f"lost it every time ({len(met)} of {len(met)})"
    at = f"at {volts['epr']}" if "epr" in volts else "in EPR mode"
    return f" EPR is offered to a port only while it is the only one in use. A port already {at} {how} when another one attached."


def _open(t, e):
    """The step ended with the offers still changing: its times are not those of a finished change. A port left dark counts."""
    return not t["settled"] and not e["dark_open"]


def _lanes(b, volts):
    """How a change reaches the ports already in use, pooled over ports: one lane per cause and kind of change."""
    causes = _worded(CAUSE, _aims(b, volts))
    groups, chances = {}, Counter()
    for t in b["transitions"]:
        if t["part"] != "cover" or t["failed"] or t["action"] not in CAUSE:
            continue
        for e in t["units"].values():
            if e["role"] != "other" or e["method"] == "not in use" or _open(t, e):
                continue
            chances[t["action"]] += 1
            hit = _hit(e)
            if e["method"] in QUIET or (not hit and e["offers_before"] == e["offers_after"] and not e["taken_away"]
                                        and t["action"] not in ("attach", "detach")):
                continue
            groups.setdefault((t["action"], hit or "list"), []).append((t["n"], e))
    out = []
    for (action, kind), seen in sorted(groups.items(), key=lambda g: (list(CAUSE).index(g[0][0]) if g[0][0] != "detach" else 1, -len(g[1]))):
        eff = [e for _, e in seen]
        react, again = balance.stats([e["react_ms"] for e in eff]), balance.stats([e["renegotiate_ms"] for e in eff])
        dark, short = balance.stats([e["dark_ms"] for e in eff]), max((e["dark_max_ms"] or 0 for e in eff), default=0)
        dropped, of = sum(e["taken_away"] and not e.get("level_gone") for e in eff), chances[action]
        said = f"A port in use gets {'a Hard Reset' if kind == 'reset' else 'its supply cut' if kind == 'cut' else 'a new list'}"
        said += f" after {secs(_median(react))}" if react else ""
        said += f" and has its contract {secs(again['median'])} later." if again else " and makes no new contract by itself."
        dead = sum(e["dark_open"] for e in eff)
        if kind == "list":
            said += " Its power stays on."
        elif dead:
            said += f" In {dead} of {len(eff)} its power had not come back when the recording of the step ended."
        elif dark:
            said += f" It has no power for {secs(dark['median'])}."
        elif short:
            said += f" Its power dips for less than {secs(short)}."
        lowered = sum(bool(e["contract_after"]) and e["taken_away"] and e["contract_after"].get("mv") == e["contract_before"]["mv"] for e in eff)
        if dropped:
            said += (f" Its current was lowered at the same voltage in {dropped} of {len(eff)}." if lowered == dropped else
                     f" It got less than it held in {dropped} of {len(eff)}.")
        for (held, now), n in sorted(balance.gone_levels(eff).items()):
            said += f" In {n} of {len(eff)} its level was no longer offered ({held}), it went to {now}."
        out.append({"title": causes[action], "kind": kind, "n": len(eff), "of": of, "steps": sorted({n for n, _ in seen}), "text": said,
                    "dead": dead * 2 > len(eff), "react_ms": react, "renegotiate_ms": again, "dark_ms": dark, "total_ms": _median(react) + _median(again)})
    return out


def _summary(b, observations):
    names, looks, volts = b["names"], _looks(b, observations), _volts(b)
    alone = {u: sorted({x["w"][0] for x in looks if x["on"] == (u,) and not x["mode"][0]}) for u in names}
    in_epr = {u: sorted({x["w"][0] for x in looks if x["on"] == (u,) and x["mode"][0]}) for u in names}
    many = [x for x in looks if len(x["on"]) > 1]
    out = {"kind": "single", "headline": "No two ports were in use together", "lead": "", "rules": [], "total": _total(many), "title": "What each port is offered", "by": "port", "rows": [], "forget": None, "lanes": _lanes(b, volts),
           "alone": [{"unit": u, "name": names[u], "w": w[-1]} for u, w in alone.items() if w]
                    + [{"unit": u, "name": names[u], "w": w[-1], "at": volts.get("epr", "its best EPR offer")} for u, w in in_epr.items() if w]}
    if looks:
        plain = [x for x in looks if len(x["on"]) > 1 or not x["mode"][0]] or looks
        totals = {k: _range([sum(x["w"]) for x in plain if len(x["on"]) == k]) for k in sorted({len(x["on"]) for x in plain})}
        parts = [f"{t} with {COUNT.get(k, k)} port{'s' if k > 1 else ''} in use" for k, t in totals.items()]
        out["lead"] = "The charger offers " + (balance._and(parts) if len(set(totals.values())) > 1 or len(totals) < 2 else
                                               f"{next(iter(totals.values()))} in total, however many ports are in use") + "."
        most = sorted({w for ws in in_epr.values() for w in ws})
        if most:
            out["lead"] += f" At {volts.get('epr', 'its best EPR offer')} a port alone is offered {_range(most)}."
        out["lead"] += _epr_text(b, looks, volts)
    still = sum(t["part"] == "cover" and not t["failed"] and t["action"] in CAUSE and any(e["role"] == "other" and _open(t, e) for e in t["units"].values())
                for t in b["transitions"])
    if still:
        out["lead"] += f" In {still} step{'s' if still > 1 else ''} the offers were still changing at the end; the changeover times leave {'them' if still > 1 else 'it'} out."
    if not many:
        if any(sum(level != "off" for level in t["after"].values()) > 1 and any(e["dark_open"] for e in t["units"].values()) for t in b["transitions"]):
            out.update(kind="dead", headline="A device that plugs in takes the power of a port in use")
        elif any(sum(v is not None for v in o["obs"].values()) > 1 and not o["settled"] for o in observations):
            out.update(kind="unsettled", headline="With two ports in use the offers never settled")
        return out
    joins = balance._joins(balance._visits(b["transitions"], observations, names))
    verdict = _verdict(joins)
    by_count = _rows(many, lambda x: len(x["on"]), lambda x: x["rank"], lambda x: f"{COUNT.get(len(x['on']), len(x['on'])).capitalize()} ports in use", _ranks)
    by_ports = _rows(many, lambda x: x["on"], lambda x: x["w"], lambda x: _in_use(names, x["on"]), lambda x: [names[u] for u in x["on"]])
    by_ask = _rows(many, lambda x: x["levels"], lambda x: x["w"], lambda x: balance.state_text(names, x["levels"]), lambda x: [names[u] for u in x["on"]])
    if len(many) < ENOUGH:
        out.update(kind="thin", rows=by_ports, headline=f"{COUNT[len(many)].capitalize()} recording{'s' if len(many) > 1 else ''} with several ports in use, not enough to tell")
    elif _sure(by_count) and all(len(set(r["splits"][0]["w"])) == 1 for r in by_count):
        full = all(len(alone[u]) == 1 and x["w"][x["on"].index(u)] == alone[u][0] for x in many for u in x["on"])
        out.update(kind="even", by="any", rows=by_count, headline="Every port keeps its full power when others are in use" if full else
                   "The ports in use share the power evenly")
    elif _sure(by_ports):
        wins = {x["on"][x["w"].index(max(x["w"]))] for x in many if len(set(x["w"])) > 1}
        out.update(kind="port", rows=by_ports, headline=f"{names[next(iter(wins))]} gets more power than the other port{'s' if len(names) > 2 else ''}"
                   if len(wins) == 1 else "Each port has its own share")
    elif _sure(by_count):
        first = all(x["rank"][0] == max(x["rank"]) for x in many)
        out.update(kind="order", by="rank", rows=by_count, headline="The first device to plug in gets the most power" if first else
                   "The order the devices plug in decides the split")
    elif _sure(by_ask) and len(many) >= 2 * len(by_ask):   # one visit each would explain anything
        out.update(kind="ask", rows=by_ask, headline="What the devices ask for decides the split")
    elif verdict != "none" and joins and len({v["w"] for v in joins}) > 1:
        rows = _join_rows(joins, volts)
        out.update(kind=verdict, by="rank", title="When a second device plugs in", rows=[r for _, r in rows], forget=_forget(joins, volts),
                   headline=_decider(joins) if verdict == "history" else
                   "Too few recordings to say what decides the split")
        if verdict == "history":
            out["rules"] = _rules(rows, volts)
        else:
            out["lead"] += f" A rule needs at least {ENOUGH} recordings of each case."
    else:
        out.update(kind="none", by="rank", rows=by_count, headline="The split varies, and no simple rule explains it")
    return out


def extend(b, units=None):
    """balance.json's content -> the same with "schema", "model" and "summary". units = rig.json's, for the cables."""
    names = b["names"]
    observations = balance._observations(b["transitions"], names)
    summary = _summary(b, observations)
    records = _records(b, observations)
    if summary["kind"] == "history":   # the older search knows one best level only: no second opinion on the page
        b["findings"] = [f if balance.NO_RULE not in f else f"{summary['headline']}. {' '.join(summary['rules'])}".rstrip() for f in b.get("findings", ())]
    b.update(schema=SCHEMA, summary=summary, model=_model(b, records, units or {}, summary["kind"] in ("history", "none", "thin")))
    return b
