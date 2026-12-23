# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""The K2's power guard over CMD_GUARD 0x5F (include/k2/guard/guard_wire.hpp): "k2_remote.py fuse | charge-limit | supply".
The status blocks' layout is in include/k2/core/remote_proto.hpp."""
import struct
import time

CMD_GUARD = 0x5F
OP = {"status": 0, "fuse-arm": 1, "fuse-off": 2, "fuse-reset": 3, "limit-arm": 4, "limit-off": 5, "supply-set": 6, "supply-off": 7, "trace": 8}
WHICH = {"fuse": 0, "limit": 1, "supply": 2}
RESULTS = ["ok", "busy (a test or a cut runs)", "bad value", "needs --confirm", "a fuse is tripped: fuse reset first", "no power monitor",
           "a device is inline", "not on"]
OWNERS = ["none", "k2-pd", "k2-fast-charge", "inline-pd", "inline-other"]
CUTS = ["idle", "release", "detach", "fc-release", "clamp", "pause", "off", "at-5v", "alarm", "gave-up", "failed"]
TRIPS = ["none", "over-voltage", "under-voltage", "over-current-fast", "over-current", "over-power"]
FUSE_STATES = ["off", "armed", "tripped"]
STOPS = ["none", "energy", "charge", "time", "tail", "user", "reboot", "fuse"]
SUPPLY_STATES = ["off", "attach", "list", "set", "on"]
MODES = ["none", "cv", "cc"]
ENDS = ["none", "user", "no-source", "no-level", "refused", "list-changed", "source-reset", "contract-lost", "test-running", "host-gone",
        "fuse", "no-monitor", "reboot", "charge-limit", "another-sink"]
PDO_TYPES = ["unknown", "fixed", "battery", "variable", "pps", "avs"]
CUT_TEXT = {"off": "output off", "stopped": "the link was reset, the current stopped",
            "at-5v": "the source stays at 5 V: the K2 cannot cut it further", "alarm": "alarm only: nothing was sent",
            "gave-up": "the link was reset 3 times and the current kept flowing", "failed": "the voltage did not come down: unplug the source"}
SAMPLE_MS = 20
NTC_NOTE = "over-temperature: not offered, the connector NTC is not calibrated"


class GuardRefused(SystemExit):
    pass


def _n(table, i):
    return table[i] if i < len(table) else f"unknown-{i}"


def _head(p):
    which, res, flags, own, cut, resets, cut_ms, mv, ma = struct.unpack_from("<6B3H", p)
    return {"result": _n(RESULTS, res), "meter": bool(flags & 1), "busy": bool(flags & 2), "detached": bool(flags & 4),
            "latched": bool(flags & 8), "contract": bool(flags & 16), "owner": _n(OWNERS, own), "cut": _n(CUTS, cut), "resets": resets,
            "cut_ms": cut_ms, "mv": mv, "ma": ma}


def decode_fuse(p):
    if len(p) < 40:
        raise ValueError("fuse block too short")
    state, why, retries, bits, flags, fast, rmax, rs, ov, uv, oc, op, delay, blank, tmv, tma, over, gap = struct.unpack_from("<8B10H", p, 12)
    return {**_head(p), "state": _n(FUSE_STATES, state), "why": _n(TRIPS, why), "retries_done": retries, "retry_waiting": bool(bits & 1),
            "ended_by_reboot": bool(bits & 2), "supply_fuse_tripped": bool(bits & 4),
            "cfg": {"ov_mv": ov, "uv_mv": uv, "oc_ma": oc, "op_mw": op * 100, "delay_ms": delay, "blank_ms": blank, "fast_pct": fast,
                    "inverse": bool(flags & 1), "inline_reset": bool(flags & 2), "retries": rmax, "retry_s": rs},
            "trip_mv": tmv, "trip_ma": tma, "over_ms": over, "gap_ms": gap,
            # what the K2 can promise: the rule's delay on top of the sampling, longer when the loop was held (the worst gap seen)
            "reaction_ms": max(SAMPLE_MS, gap), "over_temperature": NTC_NOTE}


def decode_limit(p):
    if len(p) < 52:
        raise ValueError("limiter block too short")
    on, why, peak, _, mwh, mah, secs, tail, start, tail_s, flags, _, uwh, uah, run, tail_ms = struct.unpack_from("<4B3I3H2B4I", p, 12)
    return {**_head(p), "on": bool(on), "why": _n(STOPS, why), "peak_seen": bool(peak),
            "cfg": {"mwh": mwh, "mah": mah, "secs": secs, "tail_ma": tail, "start_ma": start, "tail_s": tail_s, "inline_reset": bool(flags & 2)},
            "uwh": uwh, "uah": uah, "secs": run, "tail_ms": tail_ms}


def decode_supply(p):
    if len(p) < 56:
        raise ValueError("supply block too short")
    v = struct.unpack_from("<8B4Hh13H", p, 12)
    k = ("state", "mode", "end", "pos", "type", "trip", "epr", "_", "set_mv", "set_ma", "goal_mv", "req_mv", "trim_mv", "walk_mv", "requests",
         "settle_ms", "step_mv", "min_mv", "max_mv", "level_ma", "ovp_mv", "ocp_ma", "trip_mv", "trip_ma", "over_ms", "gap_ms")
    d = dict(zip(k, v))
    del d["_"]
    d["state"], d["mode"], d["end"] = _n(SUPPLY_STATES, d["state"]), _n(MODES, d["mode"]), _n(ENDS, d["end"])
    d["type"], d["trip"], d["epr"] = _n(PDO_TYPES, d["type"]), _n(TRIPS, d["trip"]), bool(d["epr"])
    return {**_head(p), **d}


DECODE = {"fuse": decode_fuse, "limit": decode_limit, "supply": decode_supply}


def status(link, which):
    return DECODE[which](link.call(CMD_GUARD, bytes([0, WHICH[which]])).payload)


def _op(link, which, name, args=b""):
    r = DECODE[which](link.call(CMD_GUARD, bytes([OP[name]]) + args).payload)
    if r["result"] != "ok":
        raise GuardRefused(f"{name.replace('-', ' ')}: {r['result']}")
    return r


def trace(link):
    pts, n, trip = [], 1, 0
    while len(pts) < n:
        p = link.call(CMD_GUARD, bytes([OP["trace"], len(pts)])).payload
        n, trip, k = p[0], p[1], p[2]
        if not k:
            break
        pts += [dict(zip(("mv", "ma", "dt_ms"), struct.unpack_from("<3H", p, 3 + 6 * i))) for i in range(k)]
    return {"trip_point": trip, "points": pts}


def _mv(v):
    return round(v * 1000)


def cmd_fuse(link, a):
    if a.fuse_cmd == "status":
        return {"fuse": status(link, "fuse")}
    if a.fuse_cmd == "trace":
        return {"fuse_trace": trace(link)}
    if a.fuse_cmd != "arm":
        return {"fuse": _op(link, "fuse", "fuse-" + a.fuse_cmd)}
    flags = (1 if a.inverse else 0) | (2 if a.inline == "reset" else 0)
    try:
        cfg = struct.pack("<4B6H", flags, a.fast, a.retries, a.retry_s, _mv(a.ov), _mv(a.uv), _mv(a.oc), round(a.op * 10), a.delay, a.blank)
    except struct.error as e:
        raise GuardRefused(f"fuse arm: value out of range ({e})")
    return {"fuse": _op(link, "fuse", "fuse-arm", bytes([a.confirm]) + cfg)}


def cmd_limit(link, a):
    if a.limit_cmd == "status":
        return {"limit": status(link, "limit")}
    if a.limit_cmd == "off":
        return {"limit": _op(link, "limit", "limit-off")}
    try:
        cfg = struct.pack("<3I3H2B", _mv(a.wh), a.mah, a.time, _mv(a.tail), _mv(a.start), a.tail_s, 2 if a.inline == "reset" else 0, 0)
    except struct.error as e:
        raise GuardRefused(f"charge-limit arm: value out of range ({e})")
    return {"limit": _op(link, "limit", "limit-arm", bytes([a.confirm]) + cfg)}


def cmd_supply(link, a, sleep=time.sleep, clock=time.monotonic):
    if a.supply_cmd == "status":
        return {"supply": status(link, "supply")}
    if a.supply_cmd == "off":
        return {"supply": _op(link, "supply", "supply-off")}
    if a.supply_cmd == "watch":    # every read keeps the lease
        t0, rows = clock(), []
        while True:
            s = status(link, "supply")
            rows.append({"t_s": round(clock() - t0, 2), **{k: s[k] for k in ("state", "mode", "end", "mv", "ma", "req_mv", "trim_mv", "requests", "cut")}})
            if clock() - t0 >= a.seconds or (s["state"] == "off" and s["cut"] not in CUTS[1:6]):
                return {"supply": s, "supply_watch": rows}
            sleep(a.interval)
    try:
        args = bytes([a.confirm]) + struct.pack("<2H", _mv(a.volts), _mv(a.amps))
    except struct.error as e:
        raise GuardRefused(f"supply on: value out of range ({e})")
    return {"supply": _op(link, "supply", "supply-set", args)}


def _live(s):
    return f"{s['mv'] / 1000:.3f} V  {s['ma'] / 1000:.3f} A"


def _cut_line(s):
    c = "stopped" if s["cut"] == "off" and s.get("resets") else s["cut"]
    return [] if c == "idle" else ["cut: " + CUT_TEXT.get(c, c + " ...") + (f" ({s['cut_ms']} ms)" if s["cut_ms"] else "")]


def render_fuse(s):
    c = s["cfg"]
    lines = [f"fuse {s['state']}" + (f": {s['why']} at {s['trip_mv']} mV {s['trip_ma']} mA, {s['over_ms']} ms over the limit" if s["state"] == "tripped" else "")
             + f"   {_live(s)}"]
    if s["ended_by_reboot"]:
        lines.append("a reboot of the K2 ended the fuse: arm it again")
    if s["state"] != "off":
        rules = [f"over {c['ov_mv']} mV"] * bool(c["ov_mv"]) + [f"under {c['uv_mv']} mV"] * bool(c["uv_mv"])
        if c["oc_ma"]:
            rules.append(f"over {c['oc_ma']} mA for {c['delay_ms']} ms" + (" at 2x (inverse time)" if c["inverse"] else "") + f", at once over {c['fast_pct']} %")
        if c["op_mw"]:
            rules.append(f"over {c['op_mw'] / 1000:g} W for {c['delay_ms']} ms")
        lines += ["trips " + "; ".join(rules), f"sampling every {SAMPLE_MS} ms, worst gap {s['gap_ms']} ms: no trip is faster than that",
                  f"latches off{', retries ' + str(s['retries_done']) + ' of ' + str(c['retries']) if c['retries'] else ''}; inline: "
                  + ("resets the link (it may charge again)" if c["inline_reset"] else "alarm only")]
    if s["supply_fuse_tripped"]:
        lines.append("the bench supply's own fuse tripped: fuse reset clears it")
    return "\n".join(lines + _cut_line(s) + [s["over_temperature"]])


def render_limit(s):
    c = s["cfg"]
    lines = [f"charge limit {'on' if s['on'] else 'off'}" + (f" ({s['why']})" if not s["on"] and s["why"] != "none" else "") + f"   {_live(s)}",
             f"{s['uwh'] / 1e6:.4f} Wh  {s['uah'] / 1000:.2f} mAh  {s['secs']} s"]
    rules = [f"{c['mwh'] / 1000:g} Wh"] * bool(c["mwh"]) + [f"{c['mah']} mAh"] * bool(c["mah"]) + [f"{c['secs']} s"] * bool(c["secs"])
    if c["tail_ma"]:
        rules.append(f"under {c['tail_ma']} mA for {c['tail_s']} s ("
                     + (f"{s['tail_ms'] // 1000} s so far" if s["peak_seen"] else f"waits for {c['start_ma']} mA first") + ")")
    if rules:
        lines.append("stops at " + " or ".join(rules) + "; inline: " + ("resets the link (it may charge again)" if c["inline_reset"] else "alarm only"))
    return "\n".join(lines + _cut_line(s))


def render_supply(s):
    lines = [f"supply {s['state']}" + (f" {s['mode'].upper()}" if s["mode"] != "none" else "") + (f" ({s['end']})" if s["state"] == "off" and s["end"] != "none" else "")
             + f"   {_live(s)}"]
    if s["state"] != "off" or s["set_mv"]:
        lines.append(f"set {s['set_mv']} mV {s['set_ma']} mA" + (f", nearest fixed level {s['goal_mv']} mV" if s["pos"] and not s["step_mv"] else ""))
    if s["pos"]:
        lines.append(f"object {s['pos']} {s['type']}" + (f" {s['min_mv']}-{s['max_mv']} mV, steps of {s['step_mv']} mV" if s["step_mv"] else "")
                     + f", {s['level_ma']} mA; asked {s['req_mv']} mV (trim {s['trim_mv']:+d}, walked down {s['walk_mv']}), {s['requests']} requests"
                     + (f", settled in {s['settle_ms']} ms" if s["settle_ms"] else ""))
        lines.append(f"fuse: over {s['ovp_mv']} mV, over {s['ocp_ma']} mA" + (f"; tripped: {s['trip']} at {s['trip_mv']} mV {s['trip_ma']} mA" if s["trip"] != "none" else ""))
    return "\n".join(lines + _cut_line(s))


def render(r):
    if "fuse_trace" in r:
        t = r["fuse_trace"]
        return "\n".join(f"{'>' if i + 1 == t['trip_point'] else ' '} +{p['dt_ms']} ms  {p['mv']} mV  {p['ma']} mA" for i, p in enumerate(t["points"])) or "no trip since arming"
    if "supply_watch" in r:
        return "\n".join(f"{w['t_s']:8.2f} s  {w['state']} {w['mode']}  {w['mv']} mV  {w['ma']} mA  asked {w['req_mv']} (trim {w['trim_mv']:+d})" for w in r["supply_watch"]) \
            + "\n" + render_supply(r["supply"])
    if "fuse" in r:
        return render_fuse(r["fuse"])
    if "limit" in r:
        return render_limit(r["limit"])
    return render_supply(r["supply"])


def add_parsers(sub, add_lease_args):
    inline = dict(choices=("alarm", "reset"), default="alarm",
                  help="a device behind the K2: alarm only (default), or reset the link up to 3 times (it may charge again; needs --confirm)")
    sf = sub.add_parser("fuse", help="programmable fuse: status, arm, off, reset, trace; latches the output off (raw values with --json)")
    s = sf.add_subparsers(dest="fuse_cmd", required=True)
    s.add_parser("status", help="state, rules, the last trip and the real sampling gap")
    p = s.add_parser("arm", help="arm it; a rule left out is off")
    p.add_argument("--ov", type=float, default=0, metavar="V", help="over-voltage, 3..55 V, trips on the first sample")
    p.add_argument("--uv", type=float, default=0, metavar="V", help="under-voltage, live once VBUS stood above it, two samples")
    p.add_argument("--oc", type=float, default=0, metavar="A", help="over-current, 0.05..12 A")
    p.add_argument("--op", type=float, default=0, metavar="W", help="over-power, 0.5..240 W")
    p.add_argument("--delay", type=int, default=100, metavar="MS", help="over-current and over-power delay, 1..10000 ms (the K2 samples every 20 ms)")
    p.add_argument("--inverse", action="store_true", help="inverse-time over-current: the delay is the one at 2x the limit")
    p.add_argument("--fast", type=int, default=150, metavar="PCT", help="over-current without the delay above this share of the limit, 150..200")
    p.add_argument("--blank", type=int, default=500, metavar="MS", help="inrush window after an attach or a level change, 0..5000 ms")
    p.add_argument("--retries", type=int, default=0, help="attach again at the held level this many times, 0..5 (never after an over-voltage; needs --confirm)")
    p.add_argument("--retry-s", type=int, default=10, help="the pause before a retry")
    p.add_argument("--inline", **inline)
    p.add_argument("--confirm", action="store_true")
    s.add_parser("off", help="disarm, and clear a trip")
    s.add_parser("reset", help="clear a trip and arm again")
    s.add_parser("trace", help="the samples around the last trip")
    sl = sub.add_parser("charge-limit", help="stop a charge at an energy, a charge, a time or a tail current; the first one wins")
    s = sl.add_subparsers(dest="limit_cmd", required=True)
    s.add_parser("status", help="progress, totals and what stopped it")
    p = s.add_parser("arm", help="count from now")
    p.add_argument("--wh", type=float, default=0)
    p.add_argument("--mah", type=int, default=0)
    p.add_argument("--time", type=int, default=0, metavar="S")
    p.add_argument("--tail", type=float, default=0, metavar="A", help="stop under this current ...")
    p.add_argument("--tail-s", type=int, default=60, metavar="S", help="... held this long (default 60 s) ...")
    p.add_argument("--start", type=float, default=1.0, metavar="A", help="... once the current stood above this for 2 s (default 1 A)")
    p.add_argument("--inline", **inline)
    p.add_argument("--confirm", action="store_true")
    s.add_parser("off", help="stop counting; the output stays as it is")
    sp = sub.add_parser("supply", help="bench supply over PPS or AVS: status, on, off, watch")
    s = sp.add_subparsers(dest="supply_cmd", required=True)
    s.add_parser("status", help="mode, live values, the object, the trim")
    p = s.add_parser("on", help="output on, or a new setpoint while on (above 5 V and upward: --confirm)")
    p.add_argument("volts", type=float)
    p.add_argument("amps", type=float)
    p.add_argument("--confirm", action="store_true")
    add_lease_args(p)
    s.add_parser("off", help="5 V, then detach")
    p = s.add_parser("watch", help="poll the status and keep the lease; ends when the output is off")
    p.add_argument("--seconds", type=float, default=10)
    p.add_argument("--interval", type=float, default=0.5)
