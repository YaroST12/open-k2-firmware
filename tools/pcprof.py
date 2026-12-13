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
import bisect
import collections
import json
import re
import subprocess
import sys

FLASH_BASE = 0x08000000
ZERO_WAIT_END = 0x08040000
RAM_BASE = 0x20000000   # RAM functions (the flash wait loop): neither window nor wait-state flash
MARK, ISR = 0xE0000000, 0xF0000000
KINDS = {1: "store", 2: "journal", 3: "loop"}
LINE = re.compile(r"\[PROF\] (\d+)((?: [0-9A-Fa-f]+){8})\s*$")
DROP = re.compile(r"\[PROF\] dropped (\d+)")
INSN = re.compile(r"^\s*([0-9a-f]{7,8}):\s+(\S+)")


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


def disassemble(elf):
    """{address: mnemonic} of every instruction in the ELF (llvm-objdump), and the sorted address list."""
    res = subprocess.run(["llvm-objdump", "-d", "--no-show-raw-insn", elf], capture_output=True, text=True, check=True)
    insn = {}
    for ln in res.stdout.splitlines():
        m = INSN.match(ln)
        if m:
            insn[int(m.group(1), 16)] = m.group(2)
    return insn, sorted(insn)


def is_load(mnemonic):
    """A load from memory (not a pop, which reads the stack in RAM)."""
    return mnemonic.startswith(("ldr", "ldm", "vldr", "vldm", "ldrex", "tbb", "tbh"))


def previous(addrs, pc):
    """The instruction before pc: the one the core finished when SysTick took the sample (a stalled load completes first)."""
    i = bisect.bisect_left(addrs, pc)
    return addrs[i - 1] if i > 0 else None


def report(kind, samples, table, top, out=sys.stdout, insn=None):
    n = len(samples)
    isr = [s for s in samples if isinstance(s, tuple)]
    pcs = [s for s in samples if not isinstance(s, tuple)]
    fast = sum(1 for a in pcs if a < ZERO_WAIT_END)
    ram = sum(1 for a in pcs if a >= RAM_BASE)
    pct = lambda k: 100.0 * k / n if n else 0.0
    print("== %s: %d samples; other handlers %d (%.0f %%); zero-wait %d (%.0f %%), past it %d (%.0f %%), RAM %d (%.0f %%)"
          % (kind, n, len(isr), pct(len(isr)), fast, pct(fast), len(pcs) - fast - ram, pct(len(pcs) - fast - ram), ram, pct(ram)),
          file=out)
    if isr:
        irqs = collections.Counter(s[1] for s in isr)
        print("   handlers: " + ", ".join("irq %d x%d" % (q, c) for q, c in irqs.most_common()), file=out)
    for title, key in (("innermost function", lambda fr: fr[0][0]), ("outermost function", lambda fr: fr[-1][0]),
                       ("line", lambda fr: "%s (%s)" % (fr[0][1], fr[0][0]))):
        c = collections.Counter(key(table[a]) for a in pcs)
        print("   -- by %s" % title, file=out)
        for name, k in c.most_common(top):
            print("   %5.1f %%  %4d  %s" % (pct(k), k, name), file=out)
    if insn is None:
        return
    # Data or code: the instruction before each sampled PC is the one that was executing when SysTick fired. A load's wait
    # often shows on the next instruction that uses its register (a str in a copy loop), so "after a load" is a lower bound
    # for that. Code past the window pays wait states on every fetch; a load pays them only when its
    # address is in flash (the volume copy, flash tables), which the PC cannot tell: "after a load" is an upper bound.
    mn, addrs = insn
    by_line = collections.defaultdict(lambda: [0, 0, 0, collections.Counter()])   # samples, past window, after a load, mnemonics
    loads = {"zero-wait": [0, 0], "past": [0, 0], "RAM": [0, 0]}
    for a in pcs:
        p = previous(addrs, a)
        m = mn.get(p, "?") if p is not None else "?"
        region = "zero-wait" if a < ZERO_WAIT_END else "RAM" if a >= RAM_BASE else "past"
        loads[region][0] += 1
        loads[region][1] += is_load(m)
        row = by_line["%s (%s)" % (table[a][0][1], table[a][0][0][:60])]
        row[0] += 1
        row[1] += ZERO_WAIT_END <= a < RAM_BASE
        row[2] += is_load(m)
        row[3][m] += 1
    for region, (k, l) in loads.items():
        print("   %s code: %d samples, %d (%.0f %%) right after a load" % (region, k, l, 100.0 * l / k if k else 0), file=out)
    print("   -- by line, with the instruction before the sample (past = code past the window, load = after a load)", file=out)
    for name, (k, past, ld, ms) in sorted(by_line.items(), key=lambda x: -x[1][0])[:top]:
        print("   %5.1f %%  %4d  past %3d  load %3d  %-24s %s" % (pct(k), k, past, ld, ",".join(m for m, _ in ms.most_common(2)), name),
              file=out)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("log", help="k2_stream log.jsonl or a text log with the [PROF] lines")
    ap.add_argument("--elf", required=True, help="the ELF of the K2_PCPROF=1 build that ran")
    ap.add_argument("--top", type=int, default=25)
    ap.add_argument("--insn", action="store_true", help="per line: the instruction before each sample (data load or code fetch)")
    a = ap.parse_args(argv)
    by_kind, dropped, missing = parse(texts(a.log))
    table = symbolise(a.elf, [s for v in by_kind.values() for s in v if not isinstance(s, tuple)])
    print("dropped on the K2 (ring full): %d samples; lines missing from the stream: %d" % (dropped, missing))
    insn = disassemble(a.elf) if a.insn else None
    for kind in sorted(by_kind):
        report(kind, by_kind[kind], table, a.top, insn=insn)
    return 0


if __name__ == "__main__":
    sys.exit(main())
