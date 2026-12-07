#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Pull one charger card from a connected K2 into docs/charger-tests/<slug>/card.json, the data of the site's /chargers/ page.

    python3 tools/charger_export.py <card no> [--slug baseus-140w] [--pdspec auto|yes|no]

The file holds each part as k2_remote --json reads it, nothing rewritten: "card" (cards show, with its list sidecar), "steps"
(cards steps), "deep" (cards deep), "lists" (the list sidecars of every card of the same charger, the Lists note) and "pdspec"
(pd-spec result: the K2 keeps only its last run). auto takes the PD Spec run when its fingerprint is the card's; yes takes it
anyway. The card carries no wall-clock time, so "exported" is the date of this export. Run it right after the tests.
"""
import argparse
import datetime
import json
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import k2_lock  # noqa: E402
import k2_remote as kr  # noqa: E402
import pdspec_blob  # noqa: E402
import report_card  # noqa: E402

FORMAT = 1
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT_DIR = os.path.join(ROOT, "docs", "charger-tests")
SLUG_RE = re.compile(r"^[a-z0-9]+(-[a-z0-9]+)*$")


def slug_of(card):
    """The K2's card title without its " N<no>" tail, lower case, dashes: "ANKER 100W N3" -> "anker-100w"."""
    t = re.sub(r"\s+N\d+$", "", report_card.title(card))
    return re.sub(r"[^a-z0-9]+", "-", t.lower()).strip("-") or f"card-{card.get('no', 0)}"


def same_charger(card, spec):
    """A PD Spec run is this card's charger when its fingerprint (report_card::fingerprint, the cards' key) is the card's."""
    fp = spec.get("fp")
    return bool(fp) and f"{fp:08X}" == str(card.get("fp", "")).upper()


def sibling_lists(link, card):
    """The list sidecars (op 6) of every card that shares this card's charger id, this card's included."""
    sid = (card.get("list") or {}).get("sid")
    if sid is None:
        return []
    out = []
    for no in kr._card_numbers(link):
        t = card["list"] if no == card.get("no") else kr._card_tag(link, no)
        if t and t.get("sid") == sid:
            out.append(dict(t, no=no))
    return out


def read_pdspec(link):
    blob = kr.pdspec_read_blob(link)
    return pdspec_blob.decode_blob(blob) if blob else None


def export(link, no, pdspec="auto", today=None):
    """The file's dict, and a note for the user about the PD Spec part (None when there is nothing to say)."""
    card = kr._card_with_tag(link, no)
    out = {"format": FORMAT, "exported": (today or datetime.date.today()).isoformat(), "card": card,
           "steps": kr._card_steps(link, no), "deep": kr._card_deep(link, no), "lists": sibling_lists(link, card), "pdspec": None}
    note = None
    if pdspec != "no":
        spec = read_pdspec(link)
        if spec is None:
            note = "no PD Spec run on the K2"
        elif pdspec == "yes" or same_charger(card, spec):
            out["pdspec"] = spec
            if not same_charger(card, spec):
                note = "PD Spec run kept although its fingerprint is not the card's (--pdspec yes)"
        else:
            note = "the K2's last PD Spec run is another charger's (fingerprint differs): left out; --pdspec yes keeps it"
    return out, note


def write(data, slug, out_dir=OUT_DIR):
    d = os.path.join(out_dir, slug)
    os.makedirs(d, exist_ok=True)
    path = os.path.join(d, "card.json")
    with open(path, "w") as f:
        json.dump(data, f, indent=1)
        f.write("\n")
    return path


def slug_arg(s):
    if not SLUG_RE.match(s):
        raise argparse.ArgumentTypeError("a slug is lower-case letters, digits and single dashes: baseus-140w")
    return s


def build_parser():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("no", type=int, help="the card number (k2_remote.py cards list)")
    p.add_argument("--slug", type=slug_arg, help="the charger's folder name (default: from the card's title)")
    p.add_argument("--pdspec", choices=("auto", "yes", "no"), default="auto")
    p.add_argument("--out-dir", default=OUT_DIR)
    p.add_argument("--path", help="the K2's HID path (default: the first K2 found)")
    return p


def main(argv=None):
    a = build_parser().parse_args(argv)
    try:
        with k2_lock.hold():
            link = kr.RemoteLink(kr.open_transport(a.path), 1.0)
            data, note = export(link, a.no, a.pdspec)
    except k2_lock.DeviceLockTimeout as e:
        print(f"K2 busy: {e}", file=sys.stderr)
        return 2
    except (kr.CardsFailed, kr.RemoteError) as e:
        print(f"cannot read card {a.no}: {e}", file=sys.stderr)
        return 1
    path = write(data, a.slug or slug_of(data["card"]), a.out_dir)
    if note:
        print(note, file=sys.stderr)
    print(f"wrote {os.path.relpath(path, ROOT)}" + (", with the PD Spec run" if data["pdspec"] else ""))
    return 0


if __name__ == "__main__":
    sys.exit(main())
