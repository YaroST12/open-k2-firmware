#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Move ROADMAP rows that are done and verified on hardware before a cutoff into docs/ROADMAP_DONE.md, one line each.

    python3 tools/roadmap_archive.py [--cutoff YYYY-MM-DD] [--dry-run]

Default cutoff: a week before today. A row qualifies when its last "verified ... <date>" (any row; in the "Verified on
hardware" section the first date will do) is before the cutoff and nothing after it is still open ("not verified",
"not fixed", "except", "pending", "open:", "to verify", "TODO"). The archive line keeps the row's title, its first commit hash and the verified date;
git keeps the full text. Re-run after merging main: rows other workers added stay where they are until they qualify."""
import datetime, os, re, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
RM = os.path.join(ROOT, "docs", "ROADMAP.md")
DONE = os.path.join(ROOT, "docs", "ROADMAP_DONE.md")
SECTIONS = ("## Verified on hardware", "## Current bugs", "## Specified work", "## Not verified on hardware")
VER = re.compile(r"(?<!not )(?<!not yet )\bverified\b[^0-9\n]{0,60}?(\d{4}-\d{2}-\d{2})", re.I)
DATE = re.compile(r"\d{4}-\d{2}-\d{2}")
OPEN = re.compile(r"not verified|not fixed|not yet verified|\bexcept\b|pending|\bopen:|to verify|TODO|not done|unverified", re.I)
HASH = re.compile(r"(?<![0-9A-Za-z])((?=[0-9a-f]*[a-f])[0-9a-f]{7,12})(?![0-9A-Za-z])")   # a commit hash has a letter
HEADER = ["# Roadmap: done and verified", "",
          "Rows moved out of [ROADMAP.md](ROADMAP.md) once done and verified on hardware for a week",
          "(tools/roadmap_archive.py). One line each: what, the first commit, the verified date. The full row is in git",
          "history: git log -S 'title words' -- docs/ROADMAP.md.", ""]


def blocks(lines, start, end):
    """Top-level bullet blocks (a "- " line and its indented or blank continuation) between two line indexes."""
    out, cur = [], None
    for i in range(start, end):
        l = lines[i]
        if l.startswith("- "):
            if cur:
                out.append(cur)
            cur = [i, i]
        elif cur and (l.startswith(" ") or l == ""):
            cur[1] = i
        elif cur:
            out.append(cur)
            cur = None
    if cur:
        out.append(cur)
    return out


def title(text):
    m = re.search(r"\*\*(.+?)\*\*", text)
    t = (m.group(1) if m else text[2:]).replace("~~", "").strip()
    return t if len(t) <= 90 else t[:87].rsplit(" ", 1)[0] + " ..."


def vdate(line):
    m = re.search(r"verified (\S+)\)$", line)
    return m.group(1) if m else ""


def main():
    cutoff = (datetime.date.today() - datetime.timedelta(days=7)).isoformat()
    if "--cutoff" in sys.argv:
        cutoff = sys.argv[sys.argv.index("--cutoff") + 1]
    lines = open(RM, encoding="utf-8").read().split("\n")
    heads = [i for i, l in enumerate(lines) if l.startswith("## ")]
    moved, drop = [], set()
    for i in heads:
        if not lines[i].startswith(SECTIONS):
            continue
        end = next((h for h in heads if h > i), len(lines))
        for a, b in blocks(lines, i + 1, end):
            text = "\n".join(lines[a:b + 1])
            ms = list(VER.finditer(text))
            if ms:
                when, rest = max(m.group(1) for m in ms), text[ms[-1].end():]
            elif lines[i].startswith("## Verified on hardware") and DATE.search(text):
                when, rest = DATE.search(text).group(0), text   # the section says verified; its first date
            else:
                continue
            if OPEN.search(rest):   # something still open after the last verification
                continue
            if when >= cutoff:
                continue
            h = HASH.search(text)
            moved.append(f"- {title(text)} ({h.group(1) if h else 'no hash'}; verified {when})")
            while b > a and lines[b] == "":
                b -= 1
            drop.update(range(a, b + 1))
    if "--dry-run" in sys.argv:
        print("\n".join(sorted(moved, key=vdate)))
        print(f"{len(moved)} rows, {len(drop)} lines")
        return 0
    if not moved:
        print("nothing to archive")
        return 0
    keep = re.sub(r"\n{3,}", "\n\n", "\n".join(l for i, l in enumerate(lines) if i not in drop))
    open(RM, "w", encoding="utf-8").write(keep)
    old = open(DONE, encoding="utf-8").read().split("\n") if os.path.exists(DONE) else HEADER
    body = [l for l in old if l.startswith("- ")]
    head = [l for l in old if not l.startswith("- ")]
    rows = sorted(set(body + moved), key=vdate)
    open(DONE, "w", encoding="utf-8").write("\n".join(head).rstrip("\n") + "\n\n" + "\n".join(rows) + "\n")
    print(f"archived {len(moved)} rows ({len(drop)} lines)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
