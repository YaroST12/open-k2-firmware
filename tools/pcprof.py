#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Profile of a K2_PCPROF=1 run: the "[PROF]" log lines (include/k2/core/pc_prof.hpp) symbolised against the build's ELF.

    python3 tools/pcprof.py runs/<run>/stream/log.jsonl --elf build-pcprof/open_k2.elf [--top 25]

Prints, per kind (store save calls, charger-journal pumps): the sample count, the share taken in other handlers, the share
in the zero-wait flash window (below 0x08040000) and beyond it, then the hottest innermost functions (inlined frames
included), outermost functions and source lines. Needs llvm-symbolizer.
"""
import argparse
import collections
import json
import re
import subprocess
import sys

FLASH_BASE = 0x08000000
ZERO_WAIT_END = 0x08040000
MARK, ISR = 0xE0000000, 0xF0000000
KINDS = {1: "store", 2: "journal", 3: "loop"}
LINE = re.compile(r"\[PROF\] (\d+)((?: [0-9A-Fa-f]+){8})\s*$")
DROP = re.compile(r"\[PROF\] dropped (\d+)")


def texts(path):
    """Log texts of a k2_stream log.jsonl, or the lines of a plain text log."""
    with open(path, encoding="utf-8", errors="replace") as f:
        for ln in f:
            ln = ln.rstrip("\n")
            if ln.startswith("{"):
                try:
                    yield json.loads(ln).get("text", "")
                except ValueError:
                    continue
            else:
                yield ln


def parse(lines):
    """Samples per kind as {kind: [address or ("isr", irq)]}, plus the dropped count and the lines missing from the stream."""
    out = collections.defaultdict(list)
    kind, dropped, missing, expect = "?", 0, 0, 0
    for t in lines:
        m = DROP.search(t)
        if m:
            dropped += int(m.group(1))
            continue
        m = LINE.search(t)
        if not m:
            continue
        at = int(m.group(1))
        if at not in (0, expect):
            missing += 1   # a line the stream lost (or the ring restarted mid-window)
        expect = (at + 8) & 0xFFFF   # the K2 counts the words it logged since boot, mod 65536
        for w in (int(x, 16) for x in m.group(2).split()):
            if w == 0:
                continue
            if w & 0xF0000000 == ISR:
                out[kind].append(("isr", w & 0xFFF))
            elif w & 0xF0000000 == MARK:
                kind = KINDS.get(w & 0xFF, "kind%d" % (w & 0xFF))
            else:
                out[kind].append(FLASH_BASE + w)
    return out, dropped, missing


def symbolise(elf, addrs):
    """{address: [(function, file:line), ...] innermost first} from llvm-symbolizer."""
    addrs = sorted(set(addrs))
    if not addrs:
        return {}
    res = subprocess.run(["llvm-symbolizer", "--obj=" + elf, "-C", "-f", "-i", "--output-style=JSON"],
                         input="\n".join("0x%x" % a for a in addrs), capture_output=True, text=True, check=True)
    table = {}
    for a, ln in zip(addrs, res.stdout.splitlines()):
        frames = json.loads(ln).get("Symbol", [])
        table[a] = [(f.get("FunctionName") or "??", "%s:%s" % ((f.get("FileName") or "??").split("/")[-1], f.get("Line", 0)))
                    for f in frames] or [("??", "??:0")]
    return table


def report(kind, samples, table, top, out=sys.stdout):
    n = len(samples)
    isr = [s for s in samples if isinstance(s, tuple)]
    pcs = [s for s in samples if not isinstance(s, tuple)]
    fast = sum(1 for a in pcs if a < ZERO_WAIT_END)
    pct = lambda k: 100.0 * k / n if n else 0.0
    print("== %s: %d samples; other handlers %d (%.0f %%); zero-wait %d (%.0f %%), past it %d (%.0f %%)"
          % (kind, n, len(isr), pct(len(isr)), fast, pct(fast), len(pcs) - fast, pct(len(pcs) - fast)), file=out)
    if isr:
        irqs = collections.Counter(s[1] for s in isr)
        print("   handlers: " + ", ".join("irq %d x%d" % (q, c) for q, c in irqs.most_common()), file=out)
    for title, key in (("innermost function", lambda fr: fr[0][0]), ("outermost function", lambda fr: fr[-1][0]),
                       ("line", lambda fr: "%s (%s)" % (fr[0][1], fr[0][0]))):
        c = collections.Counter(key(table[a]) for a in pcs)
        print("   -- by %s" % title, file=out)
        for name, k in c.most_common(top):
            print("   %5.1f %%  %4d  %s" % (pct(k), k, name), file=out)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("log", help="k2_stream log.jsonl or a text log with the [PROF] lines")
    ap.add_argument("--elf", required=True, help="the ELF of the K2_PCPROF=1 build that ran")
    ap.add_argument("--top", type=int, default=25)
    a = ap.parse_args(argv)
    by_kind, dropped, missing = parse(texts(a.log))
    table = symbolise(a.elf, [s for v in by_kind.values() for s in v if not isinstance(s, tuple)])
    print("dropped on the K2 (ring full): %d samples; lines missing from the stream: %d" % (dropped, missing))
    for kind in sorted(by_kind):
        report(kind, by_kind[kind], table, a.top)
    return 0


if __name__ == "__main__":
    sys.exit(main())
