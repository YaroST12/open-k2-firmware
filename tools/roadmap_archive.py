#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Move entries that are done and verified on hardware from docs/ROADMAP.md and docs/ROADMAP_CHECKS.md into
docs/ROADMAP_DONE.md, one line each.

    python3 tools/roadmap_archive.py [--cutoff YYYY-MM-DD] [--dry-run]

Default cutoff: tomorrow, so everything verified up to today. An entry qualifies when its last "verified ... <date>" is before the
cutoff, it has no "**Check:**" or "**Left:**" part, and nothing after that date is still open ("not verified", "not fixed",
"except", "pending", "open:", "to verify", "TODO"). The line keeps the title, the first commit hash and the verified date; git keeps
the full text."""
import datetime, os, re, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SOURCES = [os.path.join(ROOT, "docs", n) for n in ("ROADMAP.md", "ROADMAP_CHECKS.md")]
DONE = os.path.join(ROOT, "docs", "ROADMAP_DONE.md")
SKIP = ("## Ideas", "## Removed")   # sections that are never archived
LEFT = re.compile(r"\*\*(?:check|left):?\*\*", re.I)
VER = re.compile(r"(?<!not )(?<!not yet )\bverified\b[^0-9\n]{0,60}?(\d{4}-\d{2}-\d{2})", re.I)
DATE = re.compile(r"\d{4}-\d{2}-\d{2}")
OPEN = re.compile(r"not verified|not fixed|not yet verified|\bexcept\b|pending|\bopen:|to verify|TODO|not done|unverified", re.I)
HASH = re.compile(r"(?<![0-9A-Za-z])((?=[0-9a-f]*[a-f])[0-9a-f]{7,12})(?![0-9A-Za-z])")   # a commit hash has a letter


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
    text = " ".join(text.split())   # a title may wrap
    m = re.search(r"\*\*(.+?)\*\*", text)
    t = (m.group(1) if m else text[2:]).replace("~~", "").strip()
    return t if len(t) <= 135 else t[:132].rsplit(" ", 1)[0] + " ..."


def vdate(line):
    """The latest date of a line's last bracket, else of the line; "" sorts first."""
    m = re.search(r"\([^()]*(?:\([^()]*\)[^()]*)*\)\s*$", line)
    return max(DATE.findall(m.group(0) if m else "") or DATE.findall(line) or [""])


def archive(path, cutoff, dry):
    """The finished entries of one file as lines; the file is rewritten without them unless dry."""
    lines = open(path, encoding="utf-8").read().split("\n")
    heads = [i for i, l in enumerate(lines) if l.startswith("## ")]
    moved, drop = [], set()
    for i in heads:
        if lines[i].startswith(SKIP):
            continue
        end = next((h for h in heads if h > i), len(lines))
        for a, b in blocks(lines, i + 1, end):
            text = "\n".join(lines[a:b + 1])
            ms = list(VER.finditer(text))
            if not ms or LEFT.search(text) or OPEN.search(text[ms[-1].end():]):
                continue
            when = max(m.group(1) for m in ms)
            if when >= cutoff:
                continue
            h = HASH.search(text)
            moved.append(f"- {title(text)} ({h.group(1) if h else 'no hash'}; verified {when})")
            while b > a and lines[b] == "":
                b -= 1
            drop.update(range(a, b + 1))
    if moved and not dry:
        keep = re.sub(r"\n{3,}", "\n\n", "\n".join(l for i, l in enumerate(lines) if i not in drop))
        open(path, "w", encoding="utf-8").write(keep)
    return moved


def main():
    cutoff = (datetime.date.today() + datetime.timedelta(days=1)).isoformat()
    if "--cutoff" in sys.argv:
        cutoff = sys.argv[sys.argv.index("--cutoff") + 1]
    dry = "--dry-run" in sys.argv
    moved = [l for p in SOURCES for l in archive(p, cutoff, dry)]
    if dry or not moved:
        print("\n".join(sorted(moved, key=vdate) + [f"{len(moved)} entries to archive"]))
        return 0
    old = open(DONE, encoding="utf-8").read().split("\n")
    head = [l for l in old if not l.startswith("- ")]
    rows = sorted(dict.fromkeys([l for l in old if l.startswith("- ")] + moved), key=vdate)
    open(DONE, "w", encoding="utf-8").write("\n".join(head).rstrip("\n") + "\n\n" + "\n".join(rows) + "\n")
    print(f"archived {len(moved)} entries")
    return 0


if __name__ == "__main__":
    sys.exit(main())
