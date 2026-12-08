#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Stage the charger data for the site's /chargers/ page (make site): every <data>/<slug>/charger.json (tools/web/chargerfile.js)
copied to <out>/<slug>/charger.json (with its label photo), and <out>/index.json listing the slugs. A list the database does not take
(no USB PD, not a Deep run: tools/charger_rules.py) fails the build. The page draws everything from the files; nothing is
summarised here, so the data has one source.

    python3 tools/charger_index.py --data docs/charger-tests --out _site/chargers
"""
import argparse
import json
import os
import re
import shutil
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from charger_rules import imported_shape, publish_errors  # noqa: E402  (PD chargers, Deep runs only; user 2026-12-08)

SLUG_RE = re.compile(r"^[a-z0-9]+(-[a-z0-9]+)*$")
PHOTO_RE = re.compile(r"^label\.(png|jpg|webp)$")


def stage(data, out):
    """The staged slugs, sorted; a folder without a charger.json is skipped, a bad slug or unreadable JSON fails the build."""
    slugs = []
    for name in sorted(os.listdir(data)) if os.path.isdir(data) else []:
        src = os.path.join(data, name, "charger.json")
        if not os.path.isfile(src):
            continue
        if not SLUG_RE.match(name):
            raise SystemExit(f"{data}/{name}: a charger folder is lower-case letters, digits and dashes")
        try:
            with open(src) as f:
                d = json.load(f)
        except ValueError as e:
            raise SystemExit(f"{src}: {e}") from None
        lists = d.get("lists") if isinstance(d, dict) else None
        if not lists or not all(isinstance(e, dict) and isinstance(e.get("card"), dict) for e in lists):
            raise SystemExit(f"{src}: no list with a card (write it with tools/charger_export.mjs)")
        bad = publish_errors(d)   # a hand-committed list the database does not take fails the build, named
        for i, e in enumerate(lists):   # an imported list (tools/charger_import.py): its provenance must be whole, the page shows it
            if "imported" in e:
                bad += imported_shape(e["imported"], f"lists[{i}].imported")
        if bad:
            raise SystemExit(f"{src}: " + "; ".join(bad))
        os.makedirs(os.path.join(out, name), exist_ok=True)
        shutil.copyfile(src, os.path.join(out, name, "charger.json"))
        photo = (d.get("meta") or {}).get("photo")   # the label photo beside the file (meta.photo, label.<ext>)
        if photo is not None:
            if not isinstance(photo, str) or not PHOTO_RE.match(photo) or not os.path.isfile(os.path.join(data, name, photo)):
                raise SystemExit(f"{src}: meta.photo {photo!r} is not a label.png / .jpg / .webp beside it")
            shutil.copyfile(os.path.join(data, name, photo), os.path.join(out, name, photo))
        slugs.append(name)
    os.makedirs(out, exist_ok=True)
    with open(os.path.join(out, "index.json"), "w") as f:
        json.dump({"chargers": slugs}, f)
        f.write("\n")
    return slugs


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("--data", required=True)
    p.add_argument("--out", required=True)
    a = p.parse_args(argv)
    n = len(stage(a.data, a.out))
    print(f"chargers: {n} staged")
    return 0


if __name__ == "__main__":
    sys.exit(main())
