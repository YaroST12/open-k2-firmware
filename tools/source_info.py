# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""What a USB PD 3 charger answered to the K2's questions: decodes pd::SourceReadout (include/k2/pd/pd_ext.hpp), read with
PD_REREAD op 9 by `k2_remote.py source-info`."""

ASKED = ["not asked", "no answer", "not supported", "rejected"]   # pd::Asked
# pd::AskQ / pd::kAskSlots: name, offset, room
SLOTS = [("source_info", 0, 8), ("status", 8, 7), ("battery_cap", 15, 9), ("battery_status", 24, 4), ("country_codes", 28, 26),
         ("country_info", 54, 16)]
HEAD = 2 * len(SLOTS) + 2
SIZE = HEAD + 70
ALERTS = [(0x02, "battery status"), (0x04, "over current"), (0x08, "over temperature"), (0x10, "operating condition"),
          (0x20, "input change"), (0x40, "over voltage"), (0x80, "extended")]
LIMITS = [(0x02, "cable current"), (0x04, "other ports"), (0x08, "external power"), (0x10, "event flags"), (0x20, "temperature")]
EVENTS = [(0x02, "over current"), (0x04, "over temperature"), (0x08, "over voltage"), (0x10, "current limit mode")]
TEMPS = [None, "normal", "warning", "over temperature"]
STATES = [None, "S0", "modern standby", "S3", "S4", "S5", "G3", None]
CHARGE = ["charging", "discharging", "idle", None]


def _u16(d, at):
    return d[at] | d[at + 1] << 8


def _names(v, table):
    return [name for bit, name in table if v & bit]


def _wh(v):
    """0.1 Wh steps; 0xFFFF = unknown."""
    return None if v == 0xFFFF else v / 10


def source_info(d):
    """SIDO1, SIDO2. Without SIDO2 the DPS flag and the guaranteed power are unknown (None), not "no"."""
    if len(d) < 4:
        return {}
    out = {"max_w": d[2], "present_w": d[1], "reported_w": d[0], "port": "guaranteed" if d[3] & 0x80 else "managed",
           "dps": None, "max_pdp_w": None, "guaranteed_w": None}
    if len(d) >= 8:
        w = int.from_bytes(d[4:8], "little")
        out.update(dps=bool(w >> 30 & 1), max_pdp_w=(w >> 9 & 0x1FF) / 2, guaranteed_w=(w & 0x1FF) / 2)
    return out


def status(d):
    if len(d) < 5:
        return {}
    supply = {0: "internal", 1: "external DC", 3: "external AC"}.get(d[1] >> 1 & 3)
    return {"temp_c": d[0] or None, "supply": supply, "on_battery": bool(d[1] & 8), "internal_non_battery": bool(d[1] & 16),
            "batteries_in_use": d[2] if d[1] & 8 else 0, "events": _names(d[3], EVENTS), "temperature": TEMPS[d[4] >> 1 & 3],
            "limited_by": _names(d[5], LIMITS) if len(d) > 5 else None,
            "power_state": STATES[d[6] & 7] if len(d) > 6 else None}


def battery_cap(d):
    if len(d) < 9:
        return {}
    return {"vid": _u16(d, 0), "pid": _u16(d, 2), "design_wh": _wh(_u16(d, 4)), "last_full_wh": _wh(_u16(d, 6)),
            "invalid_ref": bool(d[8] & 1)}


def battery_status(d):
    if len(d) < 4:
        return {}
    present = bool(d[1] & 2)
    return {"invalid_ref": bool(d[1] & 1), "present": present, "state": CHARGE[d[1] >> 2 & 3] if present else None,
            "charge_wh": _wh(_u16(d, 2))}


def _code(d):
    return "".join(chr(c) if 0x20 <= c < 0x7F else "?" for c in d)


def country_codes(d):
    n = min(d[0], 12, (len(d) - 2) // 2) if len(d) >= 2 else 0
    return {"codes": [_code(d[2 + 2 * i:4 + 2 * i]) for i in range(n)]}


def country_info(d):
    """The first 12 bytes of up to 22: `cut` = the kept room is full, so there may be more."""
    return {"code": _code(d[:2]), "data": bytes(d[4:]).hex(), "cut": len(d) == SLOTS[5][2]} if len(d) >= 4 else {}


DECODERS = [source_info, status, battery_cap, battery_status, country_codes, country_info]


def decode(p):
    """{alerts, last_alert, questions: {name: {result, raw, <fields>}}}; result = answered or one of ASKED."""
    if len(p) < SIZE:
        raise ValueError(f"source-info: {len(p)} bytes, expected {SIZE}")
    n = len(SLOTS)
    out = {"alerts": p[2 * n + 1], "last_alert": _names(p[2 * n], ALERTS), "questions": {}}
    for i, (name, at, room) in enumerate(SLOTS):
        d = p[HEAD + at:HEAD + at + min(p[n + i], room)]
        asked = ASKED[p[i]] if p[i] < len(ASKED) else f"?{p[i]}"
        out["questions"][name] = {"result": "answered", "raw": bytes(d).hex(), **DECODERS[i](d)} if d else {"result": asked}
    return out


def render(r):
    lines = [f"alerts: {r['alerts']}" + (f", the last: {', '.join(r['last_alert'])}" if r["last_alert"] else "")]
    for name, q in r["questions"].items():
        fields = " ".join(f"{k}={'unknown' if v is None else ','.join(v) or '-' if isinstance(v, list) else v}"
                          for k, v in q.items() if k not in ("result", "raw"))
        lines.append(f"{name.replace('_', ' ')}: {q['result']}" + (f" {fields}" if fields else ""))
    return "\n".join(lines)
