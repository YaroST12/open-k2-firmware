# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""What the charger database takes (user 2026-12-08): PD chargers, Deep runs only; an imported list only in a file committed by hand.
One rule for tools/charger_export.py and tools/charger_index.py (make site), the same as tools/web/chargerfile.js publishErrors and
importedShape (golden-pinned). Standard library only: the site build runs it without the K2 tools."""
import json
import re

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


# Imported lists (user 2026-12-08, the Baseus FH22 100W): rebuilt by hand (tools/charger_import.py) from an old K2 backup and the run logs
# of a charger that cannot be tested again. chargerfile.js importedShape / importedErrors (golden-pinned): the provenance is taken in a
# committed file and shown on the page; a submission or Publish never carries one.
IMPORTED = {"from": 200, "fw": 40, "date": 10, "note": 400}
HAND_ONLY = "an imported list (older firmware logs) is committed by hand only: a submission or Publish takes the K2's own exports"
_DATE = re.compile(r"^\d{4}-(0[1-9]|1[0-2])-(0[1-9]|[12]\d|3[01])$")
_CTRL = re.compile(r"[\x00-\x1f\x7f]")


def imported_shape(v, at):
    """The errors of an entry's "imported" provenance object ([] = ok): exactly from / fw / date / note, one-line texts, a date."""
    if not isinstance(v, dict):
        return [f"{at}: not an object"]
    out = [f"{at}: unknown key {json.dumps(k[:40], ensure_ascii=False)}" for k in v if k not in IMPORTED]
    for k, n in IMPORTED.items():
        s = v.get(k)
        if not isinstance(s, str) or not s.strip() or len(s) > n or _CTRL.search(s):
            out.append(f"{at}.{k}: not a text of 1 to {n} characters")
        elif k == "date" and not _DATE.match(s):
            out.append(f"{at}.date: not a YYYY-MM-DD date")
    return out


def imported_errors(data):
    """Why a submission cannot carry these lists: each one with an "imported" provenance (a hand-committed file may)."""
    return [f"lists[{i}].imported: {HAND_ONLY}" for i, e in enumerate(data.get("lists") or ()) if isinstance(e, dict) and "imported" in e]
