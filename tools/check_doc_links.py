#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Dead doc-link check (make gate step "doc links").

1. Every "docs/<path>" written in a tracked text file names a tracked file or directory.
   A path that goes on with "-", "<", "{", "*" or "$" is a pattern and is skipped.
2. Every relative Markdown link in a tracked .md file resolves to a tracked file or directory.
3. A doc path followed by a quoted heading ("docs/<doc>.md \"World replay\"", or a **bold** item title) or a section number
   ("docs/<doc>.md 9.2", "docs/<doc>.md section 9") names a heading that X.md has.
4. Reference docs are named by theme: a tracked docs/ path with a date in it (2026-12-13, 20261213) fails, except under
   docs/handoff/ (dated handoffs and working notes) and the data folders (captures, charger tests and cards).
5. runs/ is local, untracked data: a tracked doc (docs/**, README.md, CLAUDE.md, AGENTS.md) names no specific run
   ("runs/<name>..."; a bare runs/ or a pattern such as runs/<topic> or runs/k2-backup-<time> passes) and no /home/ or /tmp/
   path except /tmp/k2-device.lock. State the facts (date, setup, numbers, log lines) instead. Same exemptions as 4.
   A tool's own output dir passes: runs/<x> is fine when tracked code (tools/, tests/ outside fixtures and scenarios,
   Makefile, docs/ui/render_mockups.py) has the same literal.
Exit 1 with one line per dead reference."""
import os, re, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TEXT = (".md", ".py", ".cpp", ".hpp", ".h", ".c", ".js", ".mjs", ".html", ".css", ".yml", ".yaml", ".json", ".sh", ".txt",
        ".ld", "Makefile")
# Paths that tests and tools create at run time (charger submissions), never tracked.
RUNTIME = ("docs/charger-tests/", "docs/charger-cards/")

files = subprocess.run(["git", "ls-files"], cwd=ROOT, capture_output=True, text=True, check=True).stdout.split("\n")
files = [f for f in files if f and f.endswith(TEXT) and not f.startswith("third_party/")]
tracked = set(subprocess.run(["git", "ls-files"], cwd=ROOT, capture_output=True, text=True).stdout.split("\n"))
dirs = {os.path.dirname(f) for f in tracked}
for d in list(dirs):
    while d:
        d = os.path.dirname(d)
        dirs.add(d)


def exists(p):
    p = p.rstrip("/")
    return p in tracked or p in dirs


heads = {}


def headings(doc):
    if doc not in heads:
        try:
            text = open(os.path.join(ROOT, doc), encoding="utf-8").read()
            heads[doc] = [l.lstrip("#").strip() for l in text.split("\n") if l.startswith("#")]
            heads[doc] += re.findall(r"\*\*(.+?)\*\*", text)   # a bold item title (ROADMAP rows) counts as a heading
        except OSError:
            heads[doc] = []
    return heads[doc]


PATH = re.compile(r"(?<![A-Za-z0-9_./-])(docs/[A-Za-z0-9_./-]*[A-Za-z0-9_/])")
ANCHOR = re.compile(r"(docs/[A-Za-z0-9_./-]+\.md)(?:,|:)? (?:\"([^\"]{3,60})\"|(?:section |sections |§)?(\d+(?:\.\d+)*)(?![\d.]*\s*(?:ms|s|V|A|mV|mA|KB|B|%)\b))")
LINK = re.compile(r"\]\(([^)\s#]+)(?:#[^)\s]*)?\)")
bad = []
for f in files:
    try:
        text = open(os.path.join(ROOT, f), encoding="utf-8").read()
    except (UnicodeDecodeError, OSError):
        continue
    for n, line in enumerate(text.split("\n"), 1):
        for m in PATH.finditer(line):
            p = m.group(1)
            nxt = line[m.end():m.end() + 1]
            if (nxt and nxt in "-<{*$") or p.startswith(RUNTIME) or exists(p):   # a pattern, not a path
                continue
            bad.append(f"{f}:{n}: no such path: {p}")
        for m in ANCHOR.finditer(line):
            doc, quoted, num = m.groups()
            if not exists(doc):
                continue
            hs = headings(doc)
            if quoted:
                q = quoted.lower().rstrip(" .…")
                if not any(q in h.lower() for h in hs):
                    bad.append(f"{f}:{n}: {doc} has no heading \"{quoted}\"")
            elif num and not any(re.match(re.escape(num) + r"(?:[ .a-z]|$)", h) for h in hs):
                bad.append(f"{f}:{n}: {doc} has no section {num}")
        if f.endswith(".md"):
            for m in LINK.finditer(line):
                t = m.group(1)
                if re.match(r"^[a-z][a-z0-9+.-]*:", t) or t.startswith("/") or t.startswith("<"):
                    continue
                p = os.path.normpath(os.path.join(os.path.dirname(f), t))
                if not exists(p):
                    bad.append(f"{f}:{n}: dead link: {t}")
# 4. Dated names: dates go inside a reference doc (status line, "measured on"), never in its path.
DATED = re.compile(r"(?<!\d)(?:19|20)\d\d-?[01]\d-?[0-3]\d(?!\d)")
DATED_OK = ("docs/handoff/", "docs/captures/") + RUNTIME
for t in sorted(tracked):
    if t.startswith("docs/") and not t.startswith(DATED_OK) and DATED.search(t):
        bad.append(f"{t}: dated name outside docs/handoff/: name a reference doc by its theme, put the date inside")
# 5. Local paths: runs/ is gitignored, so a run path in a tracked doc points nowhere for anyone else.
LOCAL = re.compile(r"(?<![A-Za-z0-9_])runs/[A-Za-z0-9_][A-Za-z0-9_.-]*(?![A-Za-z0-9_.-]*<)|(?<![A-Za-z0-9_.])/(?:home|tmp)/[^\s`'\")]*")
LOCAL_OK = ("/tmp/k2-device.lock",)
RUN = re.compile(r"(?<![A-Za-z0-9_])runs/[A-Za-z0-9_][A-Za-z0-9_.-]*(?![A-Za-z0-9_.-]*<)")
TOOL_DIRS = set()   # the runs/<x> dirs tracked code writes or reads: a doc may name where a tool puts its output
for f in files:
    if (f.startswith(("tools/", "tests/")) and not f.startswith(("tests/fixtures/", "tests/scenarios/"))) \
            or f in ("Makefile", "docs/ui/render_mockups.py"):
        try:
            TOOL_DIRS.update(RUN.findall(open(os.path.join(ROOT, f), encoding="utf-8").read()))
        except (UnicodeDecodeError, OSError):
            pass
# A placeholder in capitals (runs/NAME, runs/ct-NAME) is written runs/<name> in docs, even when a tool's usage text has it.
TOOL_DIRS = {d for d in TOOL_DIRS if not re.search(r"(?<![a-z])[A-Z]+(?![a-z])", d[5:])}
for f in files:
    if not (f.startswith("docs/") or f in ("README.md", "CLAUDE.md", "AGENTS.md")) or f.startswith(DATED_OK):
        continue
    try:
        text = open(os.path.join(ROOT, f), encoding="utf-8").read()
    except (UnicodeDecodeError, OSError):
        continue
    for n, line in enumerate(text.split("\n"), 1):
        for m in LOCAL.finditer(line):
            if not m.group(0).startswith(LOCAL_OK) and m.group(0) not in TOOL_DIRS:
                bad.append(f"{f}:{n}: local path {m.group(0)}: runs/, /home and /tmp are not in the tree, state the facts")
if bad:
    print("\n".join(bad), file=sys.stderr)
    sys.exit(1)
print(f"doc links: {len(files)} files checked")
