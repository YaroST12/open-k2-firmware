#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Yaraslau Furman
"""What the page's charger diagram and summary read: every situation a balance run recorded, with what followed. Pure code
over balance.json (k2_rig_balance.analyse()): extend(b, units) adds "schema", "model" and "summary".

model["moves"]["<levels before>|<unit> <action>|<split before>"] is one situation:
  same    True: every recording of it ended alike, whatever came before it. "cases" holds that one answer.
          False: they differ. "by" holds the cases per history of the ports in use, "<unit>:<flag>" in attach order:
          h holds its best, R let it go (the last port to do so), r let it go earlier, n has not asked for it since it attached.
  strict  an answer needs a recorded history even when all of them ended alike: this charger is known to look at it.
A case covers a range of times since the R port let go ("from", "to" in s; None without one) and has "outcomes", the
likeliest first. Nothing here is computed for a situation without a recording.
"""
from collections import Counter

import k2_rig_balance as balance

SCHEMA = 2
QUIET = ("nothing", balance.DIP, "VBUS moved, no new list")
DID = {"attach": "plugged in", "ask": "asked for its best offer", "mid": "asked for 9 V", "release": "went back to 5 V", "detach": "left"}
CAUSE = {"attach": "A device plugs in", "ask": "A device asks for its best offer", "mid": "A device asks for 9 V",
         "release": "A device goes back to 5 V", "detach": "A device leaves"}
COUNT = {1: "one", 2: "two", 3: "three"}


def watts(w):
    return "no offer" if w is None else f"{round(w)} W" if abs(w - round(w)) < 0.1 else f"{w:.1f} W"


def secs(ms):
    return f"{ms / 1000:.2f} s" if ms < 9995 else f"{ms / 1000:.0f} s"


def _median(s):
    return s["median"] if s else 0


def _most(values):
    seen = Counter(repr(v) for v in values)
    return max(values, key=lambda v: seen[repr(v)]) if values else None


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
    let_go = [u for u in order if ports[u]["released"] is not None and ports[u]["level"] != "max"]
    last = max(let_go, key=lambda u: ports[u]["released"], default=None)
    return " ".join(f"{u}:" + ("h" if ports[u]["level"] == "max" else "R" if u == last else "r" if u in let_go else "n")
                    for u in order), last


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
                        "w0": e["w_before"], "contract0": e["contract_before"], "epr0": e["epr_before"], "offers0": e["offers_before"],
                        "react_ms": e["react_ms"], "renegotiate_ms": e["renegotiate_ms"], "dark_ms": e["dark_ms"],
                        "dark_max_ms": e["dark_max_ms"], "dark_open": e["dark_open"], "hit": _hit(e) if e["role"] == "other" else None,
                        "dropped": bool(e["taken_away"]), "again": "attach" if "recover" in asked else "ask" if "reask" in asked else None}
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
            "w0": seen[0]["w0"], "contract0": _most([p["contract0"] for p in seen]), "epr0": _most(was) if was else None,
            "listed": any(p["offers"] != p["offers0"] for p in seen if p["offers0"] is not None),
            "react_ms": balance.stats([p["react_ms"] for p in seen]), "renegotiate_ms": balance.stats([p["renegotiate_ms"] for p in seen]),
            "dark_ms": dark, "dark_max_ms": max((p["dark_max_ms"] or 0 for p in seen), default=0) or None,
            "dark_open": any(p["dark_open"] for p in seen), "hit": seen[0]["hit"], "dead": seen[0]["dead"],
            "dropped": sum(p["dropped"] for p in seen), "again": _most([p["again"] for p in seen])}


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
    cut = (f", so its contract went from {balance.contract_text(held)} to {balance.contract_text(holds)}"
           if p["dropped"] and held != holds else "")
    if p["w"] != p["w0"] and p["w0"] is not None:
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


def _say(names, unit, action, ports):
    """One plain sentence: who did what, what the others saw, what the port itself got."""
    others = [_other_text(names[u], p) for u, p in ports.items() if u != unit and p["w0"] is not None]
    own = _own_text(names[unit], action, ports[unit])
    if not others:
        if action == "release":
            return f"{names[unit]} went back to 5 V."
        return f"{names[unit]} {DID[action]}" + (f" and {own[len(names[unit]) + 1:]}" if own else "") + "."
    if action == "release":
        own = ""
    return f"{names[unit]} {DID[action]}: " + "; ".join(others + ([own] if own else [])) + "."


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


def _outcomes(records, names, splits):
    out = []
    for g in _group(records):
        unit, action = g[0]["unit"], g[0]["action"]
        ports = {u: _port([r["ports"][u] for r in g]) for u in names}
        out.append({"n": len(g), "steps": [r["n"] for r in g], "split": splits.id({u: p["offers"] for u, p in g[0]["ports"].items()}),
                    "ports": ports, "say": _say(names, unit, action, ports), "settled": all(r["settled"] for r in g)})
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


def _cases(records, names, splits):
    """By how long ago the best offer was let go, when that is known: the recordings up to the first one that ended
    differently, and the ones from there on. The limits are recorded times, never a made-up threshold."""
    timed = sorted((r for r in records if r["since"] is not None), key=lambda r: r["since"])
    if len(timed) != len(records):
        return [{"from": None, "to": None, "n": len(records), "outcomes": _outcomes(records, names, splits)}]
    cut = next((i for i, r in enumerate(timed) if not _alike(r, timed[0])), len(timed))
    return [{"from": part[0]["since"], "to": part[-1]["since"], "n": len(part), "outcomes": _outcomes(part, names, splits)}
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
        for level in ("idle", "mid", "max"):
            if level in held:
                mv = sorted({m for m, _ in held[level]})
                out[u].append({"level": level, "mv": mv, "w": max(m * a for m, a in held[level]) / 1e6, "epr": mv[-1] > 20000, "n": len(held[level])})
    return out


def _model(b, records, units, strict):
    names, splits, found = b["names"], _Splits(), {}
    start = splits.id({u: None for u in names})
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
                           "n": len(seen), "outcomes": _outcomes(seen, names, splits)}]
        else:
            m["by"] = {h: _cases(rs, names, splits) for h, rs in sorted(hists.items())}
        moves[f"{levels}|{act}|{before}"] = m
    totals = [sum(p["w"] or 0 for p in r["ports"].values()) for r in records if r["settled"]]
    cables = [{"unit": u, "name": names[u], "cable": units.get(u, {}).get("cable", "none"), "read": units.get(u, {}).get("cable_read")} for u in names]
    epr = any(p["epr"] for r in records for p in r["ports"].values())
    return {"epr": epr, "ports": cables, "stops": _stops(records, names), "start": start, "budget_w": max(totals, default=0), "moves": moves}


# ---- the summary ------------------------------------------------------------------------------------

def _range(values):
    lo, hi = min(values), max(values)
    return watts(lo) if watts(lo) == watts(hi) else f"{watts(lo)[:-2]} to {watts(hi)}"


def _looks(b, observations):
    """Settled looks of the walk with their ports in attach order: {"on", "levels", "w" by port, "rank" by attach order}."""
    out, steps = [], b["transitions"]
    for o in observations:
        if (o["part"] == "cover" and o["settled"] and not o["failed"] and balance._complete(o) and any(o["obs"].values())
                and not any(_dead([steps[i]["units"][u] for i in range(o["index"], o["end"] + 1)]) for u in b["names"])):
            on = [u for u in b["names"] if o["obs"][u]]
            order = [u for u in o["order"] if u in on]
            out.append({"on": tuple(on), "levels": o["state"], "n": o["n"], "w": tuple(o["obs"][u]["w"] for u in on), "order": tuple(order),
                        "rank": tuple(o["obs"][u]["w"] for u in order), "epr": [steps[o["end"]]["units"][u]["epr_after"] for u in on]})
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


HOW = (("never", "The first port never asked for its best offer"), ("released", "The first port had gone back from its best offer"),
       ("held", "The first port holds its best offer"))


def _join_rows(joins):
    rows = []
    for how, text in HOW:
        mine = [v for v in joins if balance._how(v) == how]
        count = Counter(v["w"] for v in mine)
        if mine:
            rows.append({"cond": text, "n": len(mine), "splits": [
                {"w": list(w), "total": round(sum(w), 1), "n": n, "names": ["First port", "Second port"]} for w, n in count.most_common()]})
    return rows


def _forget(joins):
    """The joins after the first port let its best go, by time, when time tells them apart: soon after it they end as if
    the port still held it, later mostly as if it had never asked."""
    usual = {}
    for how in ("held", "never"):
        count = Counter(v["w"] for v in joins if balance._how(v) == how).most_common(1)
        if count and count[0][1] >= 0.9 * sum(balance._how(v) == how for v in joins):
            usual[how] = count[0][0]
        elif count:
            return None
    seen = sorted((v for v in joins if balance._how(v) == "released"), key=lambda v: v["since"])
    if len({v["w"] for v in seen}) != 2:
        return None
    alike = len({v["w"][0] for v in seen}) == 1
    text = (lambda w: watts(w[1])) if alike else (lambda w: f"{watts(w[0])} and {watts(w[1])}")
    cut = next(i for i, v in enumerate(seen) if v["w"] != seen[0]["w"])
    soon, rest = seen[:cut], seen[cut:]
    new = sum(v["w"] != soon[0]["w"] for v in rest)
    if 2 * new <= len(rest) or usual.get("held", soon[0]["w"]) != soon[0]["w"] or usual.get("never", rest[0]["w"]) != rest[0]["w"]:
        return None
    a, z = soon[-1]["since"], rest[0]["since"]
    clean = new == len(rest)
    who = "the second port got" if alike else "the two ports got"
    title = f"Time counts: the split changed between {a:.1f} and {z:.1f} s" if clean else "Time counts, but there is no fixed limit"
    said = (f"Each dot is one time a second device plugged in after the first port had gone back from its best offer. "
            f"Up to {a:.1f} s after that, {who} {text(soon[0]['w'])} every time ({len(soon)} of {len(soon)}). "
            f"From {z:.1f} s on it was {text(rest[0]['w'])} in {new} of {len(rest)}.")
    rows = sorted({v["w"] for v in seen}, key=lambda w: (-sum(w), w))
    return {"title": title, "text": said, "rows": [f"{'Second port' if alike else 'Ports'} {text(w)}" for w in rows],
            "n": len(seen), "axis": "Time since the first port left its best offer",
            "dots": [{"s": round(v["since"], 1), "row": rows.index(v["w"]), "step": v["joined"]} for v in seen]}


def _open(t, e):
    """The step ended with the offers still changing: its times are not those of a finished change. A port left dark counts."""
    return not t["settled"] and not e["dark_open"]


def _lanes(b):
    """How a change reaches the ports already in use, pooled over ports: one lane per cause and kind of change."""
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
        dropped, of = sum(e["taken_away"] for e in eff), chances[action]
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
        if dropped:
            said += f" It got less than it held in {dropped} of {len(eff)}."
        out.append({"title": CAUSE[action], "kind": kind, "n": len(eff), "of": of, "steps": sorted({n for n, _ in seen}), "text": said,
                    "dead": dead * 2 > len(eff), "react_ms": react, "renegotiate_ms": again, "dark_ms": dark, "total_ms": _median(react) + _median(again)})
    return out


def _summary(b, observations, explained):
    names, looks = b["names"], _looks(b, observations)
    alone = {u: sorted({x["w"][0] for x in looks if x["on"] == (u,)}) for u in names}
    many = [x for x in looks if len(x["on"]) > 1]
    out = {"kind": "single", "headline": "No two ports were in use together", "lead": "", "title": "What each port is offered", "by": "port", "rows": [], "forget": None, "lanes": _lanes(b),
           "alone": [{"unit": u, "name": names[u], "w": w[-1]} for u, w in alone.items() if w]}
    if looks:
        totals = {k: _range([sum(x["w"]) for x in looks if len(x["on"]) == k]) for k in sorted({len(x["on"]) for x in looks})}
        parts = [f"{t} with {COUNT.get(k, k)} port{'s' if k > 1 else ''} in use" for k, t in totals.items()]
        out["lead"] = "The charger offers " + (balance._and(parts) if len(set(totals.values())) > 1 or len(totals) < 2 else
                                               f"{next(iter(totals.values()))} in total, however many ports are in use") + "."
        bits = {len(x["on"]) > 1: set() for x in looks}
        for x in looks:
            bits[len(x["on"]) > 1] |= {e for e in x["epr"] if e is not None}
        if bits.get(False) == {True} and bits.get(True) == {False}:
            out["lead"] += " EPR is offered only while one port is in use."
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
    forget = _forget(joins)
    by_count = _rows(many, lambda x: len(x["on"]), lambda x: x["rank"], lambda x: f"{COUNT.get(len(x['on']), len(x['on'])).capitalize()} ports in use", _ranks)
    by_ports = _rows(many, lambda x: x["on"], lambda x: x["w"], lambda x: _in_use(names, x["on"]), lambda x: [names[u] for u in x["on"]])
    by_ask = _rows(many, lambda x: x["levels"], lambda x: x["w"], lambda x: balance.state_text(names, x["levels"]), lambda x: [names[u] for u in x["on"]])
    if _sure(by_count) and all(len(set(r["splits"][0]["w"])) == 1 for r in by_count):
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
    elif explained or (forget and forget["n"] >= 4 and all(len(x["on"]) == 2 for x in many)):
        out.update(kind="history", by="rank", title="When a second device plugs in", rows=_join_rows(joins), forget=forget,
                   headline="What the first device did decides what the second one gets")
    else:
        out.update(kind="none", by="rank", rows=by_count, headline="The split varies, and no simple rule explains it")
    return out


def extend(b, units=None):
    """balance.json's content -> the same with "schema", "model" and "summary". units = rig.json's, for the cables."""
    names = b["names"]
    observations = balance._observations(b["transitions"], names)
    _, explained = balance._history(b["transitions"], observations, b["states"], names)
    summary = _summary(b, observations, explained)
    records = _records(b, observations)
    b.update(schema=SCHEMA, summary=summary, model=_model(b, records, units or {}, summary["kind"] in ("history", "none")))
    return b
