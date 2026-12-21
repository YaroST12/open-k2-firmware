#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Craft a made-up device twin (a v5 record) from a readable spec, for `k2_remote.py twin import`.

A made-up twin lets the two-K2 rig prove what a charger would give a device nobody owns (an EPR 28 V laptop, an EPR AVS device):
charger -> K2-A inline -> K2-B proving the twin. Nothing here talks to a K2: the record comes out as hex (or an export-style JSON
file) and is checked by the same decoder the tools use (twin_proto.decode_record, which mirrors the firmware's twin::decode).

  python3 tools/twin_make.py --fixed 5:3 --fixed 9:3 --fixed 20:5 --pps 3.3-21:5 --avs 9-20:5 \
      --epr-fixed 28:5 --epr-avs 15-28:5 --rdo epr-fixed:28:5 --pref fixed --name "LAB EPR 140W"

Every level is VOLTS:AMPS (a range is MIN-MAX:AMPS). The sink list is ordered the way PD wants it (fixed by voltage, PPS, AVS) and
must start with a 5 V fixed level. --epr-avs takes the power it can draw at its top voltage as AMPS (28 V x 5 A = 140 W).
The words are the Sink_Capabilities objects the K2 learns from a real device (docs/features/DEVICE_TWIN.md, "Made-up twins").
"""
import argparse
import json
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import twin_proto as tp  # noqa: E402

FIXED_HIGHER_CAP = 1 << 28      # sink PDO 1: the device needs more than 5 V for full function (twin.hpp kPdoHigherCapability)
RDO_KINDS = ("fixed", "pps", "avs", "epr-fixed", "epr-avs")
PREFS = ("none", "pps", "fixed", "avs")


class SpecError(ValueError):
    """A level or option the format cannot hold."""


def _num(text, what):
    try:
        return float(text)
    except ValueError:
        raise SpecError(f"{what}: {text!r} is not a number") from None


def level(text, what):
    """"20:5" -> (20000 mV, 5000 mA)."""
    v, sep, a = text.partition(":")
    if not sep:
        raise SpecError(f"{what}: {text!r} is not VOLTS:AMPS")
    mv, ma = round(_num(v, what) * 1000), round(_num(a, what) * 1000)
    if mv <= 0 or ma <= 0:
        raise SpecError(f"{what}: {text!r} needs a positive voltage and current")
    return mv, ma


def span(text, what):
    """"3.3-21:5" -> (3300 mV, 21000 mV, 5000 mA)."""
    rng, sep, a = text.partition(":")
    lo, dash, hi = rng.partition("-")
    if not sep or not dash:
        raise SpecError(f"{what}: {text!r} is not MIN-MAX:AMPS")
    lo_mv, hi_mv, ma = round(_num(lo, what) * 1000), round(_num(hi, what) * 1000), round(_num(a, what) * 1000)
    if not 0 < lo_mv < hi_mv or ma <= 0:
        raise SpecError(f"{what}: {text!r} needs 0 < MIN < MAX and a positive current")
    return lo_mv, hi_mv, ma


def _fit(value, limit, what):
    if value > limit:
        raise SpecError(f"{what} does not fit the PDO word")
    return value


# ---- sink objects (what Get_Sink_Cap answers) ---------------------------------------------------------------------------------

def sink_fixed(mv, ma, what="fixed"):
    if not 5000 <= mv <= 20000 or mv % 50:
        raise SpecError(f"{what} {mv / 1000:g} V: a fixed level is 5-20 V in 50 mV steps (above that it is --epr-fixed)")
    return _fit(mv // 50, 1023, what) << 10 | _fit(ma // 10, 1023, what + " current")


def sink_pps(lo_mv, hi_mv, ma):
    if lo_mv % 100 or hi_mv % 100 or hi_mv > 25500:
        raise SpecError("pps: voltages are 100 mV steps up to 25.5 V")
    return 0xC0000000 | _fit(hi_mv // 100, 255, "pps max") << 17 | (lo_mv // 100) << 8 | _fit(ma // 50, 127, "pps current")


def sink_avs(lo_mv, hi_mv, ma):
    """SPR AVS (PD 3.2): 9 V up to 15 V (the current in 19:10) or 20 V (also in 9:0, 10 mA units)."""
    if lo_mv != 9000 or hi_mv not in (15000, 20000):
        raise SpecError("avs: the SPR AVS range is 9-15 or 9-20 V")
    cur = _fit(ma // 10, 1023, "avs current")
    return 0xE0000000 | cur << 10 | (cur if hi_mv == 20000 else 0)


def sink_epr_fixed(mv, ma):
    if not 20000 < mv <= 48000 or mv % 50:
        raise SpecError(f"epr-fixed {mv / 1000:g} V: an EPR level is above 20 V, up to 48 V")
    return mv // 50 << 10 | _fit(ma // 10, 1023, "epr-fixed current")


def sink_epr_avs(lo_mv, hi_mv, ma):
    """EPR AVS: max V 25:17 and min V 15:8 in 100 mV, the power at the top voltage in watts in 7:0."""
    if lo_mv < 15000 or hi_mv > 48000 or lo_mv % 100 or hi_mv % 100:
        raise SpecError("epr-avs: the range is 15-48 V in 100 mV steps")
    return 0xD0000000 | hi_mv // 100 << 17 | lo_mv // 100 << 8 | _fit(round(hi_mv * ma / 1e6), 255, "epr-avs power")


# ---- the Request (what the device asked for) and the source object it pointed at -------------------------------------------------

def request(text):
    """KIND:V:A[:POS] -> (rdo, source PDO word). The source word is a generic one of the same kind (3 A or 5 A class, the usual
    ranges), because the Request only names a position; the twin predicts from the RDO's voltage and current."""
    parts = text.split(":")
    if len(parts) not in (3, 4) or parts[0] not in RDO_KINDS:
        raise SpecError(f"rdo: {text!r} is not KIND:VOLTS:AMPS[:POS], KIND one of {', '.join(RDO_KINDS)}")
    kind = parts[0]
    mv, ma = level(":".join(parts[1:3]), "rdo")
    pos = int(parts[3]) if len(parts) == 4 else (1 if kind == "fixed" and mv == 5000 else 2)
    if not 1 <= pos <= 15:
        raise SpecError("rdo: the position is 1..15")
    amps = 3000 if ma <= 3000 else 5000
    head = pos << 28
    if kind in ("fixed", "epr-fixed"):
        if (kind == "fixed") != (mv <= 20000):
            raise SpecError("rdo: fixed is up to 20 V, epr-fixed above")
        op = _fit(ma // 10, 1023, "rdo current")
        return (head | (1 << 22 if kind == "epr-fixed" else 0) | op << 10 | op,
                (mv // 50 << 10 | amps // 10) if kind == "fixed" else (mv // 50 << 10 | 500))
    op = _fit(ma // 50, 127, "rdo current")
    if kind == "pps":
        if not 3300 <= mv <= 21000:
            raise SpecError("rdo: a PPS request is 3.3-21 V")
        return head | _fit(mv // 20, 4095, "rdo voltage") << 9 | op, 0xC0000000 | 210 << 17 | 33 << 8 | amps // 50
    if kind == "avs":
        if not 9000 <= mv <= 20000:
            raise SpecError("rdo: an SPR AVS request is 9-20 V")
        return head | mv // 25 << 9 | op, 0xE0000000 | amps // 10 << 10 | amps // 10
    if not 15000 <= mv <= 48000:
        raise SpecError("rdo: an EPR AVS request is 15-48 V")
    pdp = 140 if mv * ma <= 140e6 else 240
    return head | 1 << 22 | mv // 25 << 9 | op, 0xD0000000 | 480 << 17 | 150 << 8 | pdp


# ---- the record --------------------------------------------------------------------------------------------------------------

def build(fixed=(), pps=(), avs=(), epr_fixed=(), epr_avs=(), rdo=None, pref="none", name="", vid=0, pid=0, pd_rev=2, higher_cap=None):
    """The decode_record-shaped dict of the twin the options describe (SpecError for anything the K2 would refuse)."""
    if not tp.name_valid(name):
        raise SpecError(f"name {name!r}: 1..{tp.NAME_MAX} characters of A-Z a-z 0-9 space - _ . (no space at either end)")
    if pref not in PREFS:
        raise SpecError(f"pref: one of {', '.join(PREFS)}")
    fx = sorted((level(t, "fixed") for t in fixed))
    if not fx or fx[0][0] != 5000:
        raise SpecError("the sink list must start with a 5 V fixed level (add --fixed 5:3)")
    pdos = [sink_fixed(mv, ma) for mv, ma in fx]
    pdos += [sink_pps(*span(t, "pps")) for t in pps]
    pdos += [sink_avs(*span(t, "avs")) for t in avs]
    if len(pdos) > tp.MAX_SINK_PDOS:
        raise SpecError(f"{len(pdos)} sink levels: a Sink_Capabilities message holds {tp.MAX_SINK_PDOS}")
    if len(fx) != len({mv for mv, _ in fx}):
        raise SpecError("a fixed voltage twice")
    if higher_cap is None:
        higher_cap = len(pdos) > 1
    if higher_cap:
        pdos[0] |= FIXED_HIGHER_CAP
    eprs = [sink_epr_fixed(*level(t, "epr-fixed")) for t in sorted(epr_fixed, key=lambda t: level(t, "epr-fixed"))]
    eprs += [sink_epr_avs(*span(t, "epr-avs")) for t in epr_avs]
    if len(eprs) > tp.MAX_EPR_PDOS:
        raise SpecError(f"{len(eprs)} EPR levels: the record keeps {tp.MAX_EPR_PDOS}")
    rec = {"name": name, "vid": vid, "pid": pid, "id_hi": 0, "pd_rev": pd_rev, "pdos": pdos, "epr": eprs, "request": None,
           "declared": None, "observed": None, "revision": None, "sink_ext": None, "pref": pref, "learned": tp.METHOD_NAMES[0]}
    if rdo:
        word, src = request(rdo)
        rec["request"] = {"rdo": word, "pdo": src}
    return rec


def record_bytes(rec, seq=1):
    """The record as the K2 stores it, checked by the decoder the tools share."""
    raw = tp.encode_record(rec, seq)
    tp.decode_record(raw)
    return raw


def parser():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter,
                                 epilog=__doc__.split("\n\n", 1)[1])
    add = ap.add_argument
    add("--fixed", action="append", default=[], metavar="V:A", help="a fixed sink level, 5-20 V; the first must be 5 V")
    add("--pps", action="append", default=[], metavar="MIN-MAX:A", help="a PPS range, e.g. 3.3-21:5")
    add("--avs", action="append", default=[], metavar="MIN-MAX:A", help="an SPR AVS range, 9-15 or 9-20 V")
    add("--epr-fixed", action="append", default=[], metavar="V:A", help="an EPR fixed level above 20 V, e.g. 28:5")
    add("--epr-avs", action="append", default=[], metavar="MIN-MAX:A", help="an EPR AVS range, 15-48 V; A at the top voltage sets the watts")
    add("--rdo", metavar="KIND:V:A[:POS]", help="the Request it last made, KIND " + "/".join(RDO_KINDS))
    add("--pref", choices=PREFS, default="none", help="the kind it takes when it is offered several")
    add("--name", required=True, help="the twin's name")
    add("--vid", type=lambda s: int(s, 0), default=0, help="USB VID (0 = not read)")
    add("--pid", type=lambda s: int(s, 0), default=0, help="USB PID")
    add("--pd-rev", type=int, choices=(0, 1, 2), default=2, help="wire revision: 1 PD 2.0, 2 PD 3.x (default), 0 not read")
    add("--higher-cap", action=argparse.BooleanOptionalAction, default=None,
        help="flag the 5 V level 'needs more than 5 V' (default: when there is any other level)")
    add("--json", action="store_true", help="print the decoded twin as JSON instead of the record hex")
    add("-o", "--out", metavar="FILE", help="write an export-style JSON file (`twin import FILE` takes it)")
    return ap


def main(argv=None):
    a = parser().parse_args(argv)
    try:
        rec = build(a.fixed, a.pps, a.avs, a.epr_fixed, a.epr_avs, a.rdo, a.pref, a.name, a.vid, a.pid, a.pd_rev, a.higher_cap)
        raw = record_bytes(rec)
    except SpecError as e:
        print(f"twin_make: {e}", file=sys.stderr)
        return 2
    dec = tp.decode_record(raw)
    if a.out:
        with open(a.out, "w") as f:
            json.dump([dec], f, indent=1)
            f.write("\n")
    if a.json:
        print(json.dumps(dec, indent=1))
    elif not a.out:
        print(raw.hex())
    return 0


if __name__ == "__main__":
    sys.exit(main())
