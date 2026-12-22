#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 Yaraslau Furman
"""Comparing a charger's offers, shared by k2_mixsoak and k2_rig."""

VBUS_LO, VBUS_HI = 4500, 5500   # the 5 V window


def caps_of(pdos_reply):
    """The comparable caps: one (type, min_mv, max_mv, max_ma) tuple per PDO, in order."""
    return [(p.get("type"), p.get("min_mv"), p.get("max_mv"), p.get("max_ma")) for p in (pdos_reply or {}).get("pdos", [])]


def caps_text(caps):
    out = []
    for i, (t, lo, hi, ma) in enumerate(caps, 1):
        out.append(f"{i}:{t} {hi / 1000:g}V {ma / 1000:g}A" if t == "fixed" else f"{i}:{t} {lo / 1000:g}-{hi / 1000:g}V {ma / 1000:g}A")
    return ", ".join(out) or "none"


def list_diff(a, b):
    """The entries of b missing from a (+) and of a missing from b (-)."""
    return [f"+ {x}" for x in b if x not in a] + [f"- {x}" for x in a if x not in b]


def caps_diff(a, b):
    """list_diff of two caps texts, positions dropped."""
    pa, pb = [x.split(":", 1)[-1] for x in a.split(", ")], [x.split(":", 1)[-1] for x in b.split(", ")]
    return list_diff(pa, pb)
