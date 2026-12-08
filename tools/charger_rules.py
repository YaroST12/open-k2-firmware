# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""What the charger database takes (user 2026-12-08): PD chargers, Deep runs only. One rule for tools/charger_export.py and
tools/charger_index.py (make site), the same as tools/web/chargerfile.js publishErrors (golden-pinned). No imports: the site
build runs it without the K2 tools."""

DEEP_ONLY = "the charger database takes Deep runs only (run a Deep test); a card keeps its latest run only, an earlier Deep run is gone"


def level_error(card):
    """chargerfile.js levelError: None for a Deep run, else why the list cannot be published (user 2026-12-08: Deep runs only).
    No level key is a Medium run (or a card saved before levels); the dashboard spells them "Deep", k2_remote "deep"."""
    lvl = str(card.get("level") or "medium").lower()
    return None if lvl == "deep" else f"card {card.get('no')} is {'an' if lvl[:1] in 'aeiou' else 'a'} {lvl} run: {DEEP_ONLY}"


PD_ONLY = "the charger database takes PD chargers only for now"


def pd_error(card):
    """chargerfile.js pdError: a card with no Source_Capabilities (pdos 0: QC-only, legacy, Apple 2.4 A...) is refused (user 2026-12-08)."""
    n = card.get("pdos")
    return None if isinstance(n, int) and not isinstance(n, bool) and n > 0 else f"card {card.get('no')} has no USB PD: {PD_ONLY}"


def publish_errors(data):
    """Why lists of a charger file cannot go into the database ([] = they can): no USB PD first, then a run that is not Deep."""
    out = []
    for i, e in enumerate(data.get("lists") or ()):
        c = e.get("card") or {}
        m = pd_error(c)
        if m:
            out.append(f"lists[{i}].card.pdos: {m}")
        elif level_error(c):
            out.append(f"lists[{i}].card.level: {level_error(c)}")
    return out
