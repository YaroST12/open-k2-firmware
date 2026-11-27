#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Ranked fill of the zero-wait flash window (link.ld, between K2_HOT_FILL_BEGIN and _END). Run by the Makefile link rule.

usage: hotfill.py --map MAP --nm NM --cg DIR [-o OUT]

The hot block (K2_HOT, K2_HOT_DATA, the link.ld pins) ends before 0x08040000; whatever followed it up to the window's
end used to be picked by link order. This tool writes a linker fragment that lists the cold functions the hot block
calls, best first, so the linker puts them right after __hot_end; the part of the list that does not fit runs on past
the window (no error: the fill is never gated). The list holds whole rank levels (call distances) until it covers the
room left after the hot block; the rest of the cold code keeps the link order (--sort-section=alignment packs it).

Rank, from the first link's map, "nm -S -n" and the GCC call graph (-fcallgraph-info, tools/stack_depth.py):
  0  lambdas of hot-block functions (gate step "hot" fails when one lies past the window), then cold code the
     interrupt handlers reach (tools/stack_depth.py source_tiers, direct calls: interrupt latency)
  1+ the call distance from the hot block (direct calls); within a distance: poll / tick / service / on_message entry
     points first, then callees of K2_HOT-marked functions (.text.hot.*, the hand-picked set rather than the bulk name
     pins), then the number of callers one step closer (more first), the size class (bit length: smaller first), the name
No key reads an address outside the hot block or an exact size, so the list depends only on the code, not on where the
first link put the cold functions, and small edits keep it unchanged (the Makefile then links once).
Never listed: systick::delay_us/_ms (busy loop timed at wait-state speed) and .text.startup/.unlikely/.exit.
"""
import argparse
import bisect
import pathlib
import re
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from gate import slow_hot_lambdas  # noqa: E402
from stack_depth import ci_files, load_text, source_tiers  # noqa: E402

DENY = re.compile(r"^_ZN2k27systick8delay_(us|ms)E")
ENTRY = re.compile(r"(4poll|4tick|7service|10on_message)E")     # per-tick / per-message entry points (mangled)
COLD_PREFIX = (".text.startup", ".text.unlikely", ".text.exit")
ARCHIVE = re.compile(r"(?:.*/)?(lib[^/()]+\.a)\(([^()]+)\)$")


def parse_map(text):
    """Input sections of the .text output section: [(name, address, size, file)], sizes > 0 only."""
    out, inside, pending = [], False, None
    for line in text.splitlines():
        if re.match(r"^\.text\s+0x", line):
            inside = True
            continue
        if inside and re.match(r"^\.\S", line):
            break
        if not inside:
            continue
        m = re.match(r"^ (\.\S+)\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+(\S.*)$", line)
        if m:
            pending = None
            if int(m.group(3), 16):
                out.append((m.group(1), int(m.group(2), 16), int(m.group(3), 16), m.group(4).strip()))
            continue
        m = re.match(r"^ (\.\S+)\s*$", line)
        if m:
            pending = m.group(1)
            continue
        m = re.match(r"^\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+(\S.*)$", line)
        if pending and m and int(m.group(2), 16):
            out.append((pending, int(m.group(1), 16), int(m.group(2), 16), m.group(3).strip()))
        pending = None
    return out


def parse_nm(text):
    """(functions [(address, size, name)], symbols {name: address}) from "nm -S -n"."""
    funcs, syms = [], {}
    for line in text.splitlines():
        f = line.split()
        if len(f) == 4 and f[2] in "tTwW":
            funcs.append((int(f[0], 16), int(f[1], 16), f[3]))
        elif len(f) == 3:
            syms[f[2]] = int(f[0], 16)
    return funcs, syms


def pattern(sec):
    """The linker input-section pattern of one section: by name, by archive member for a generic library section."""
    name, _, _, path = sec
    m = ARCHIVE.match(path)
    if m and not name.startswith(".text."):
        return f"*{m.group(1)}:{m.group(2)}({name})"
    return f"*({name})"


def rank(sections, funcs, syms, edges):
    """Ranked [(key, section)] of the cold .text sections the hot block reaches."""
    hot_start, hot_end = syms["__hot_start"], syms["__hot_end"]
    starts = [s[1] for s in sections]

    def section_of(addr):
        i = bisect.bisect_right(starts, addr) - 1
        return sections[i] if i >= 0 and sections[i][1] <= addr < sections[i][1] + sections[i][2] else None

    hot = {n for a, _, n in funcs if hot_start <= a < hot_end}
    marked = set()
    for a, _, n in funcs:
        sec = section_of(a) if hot_start <= a < hot_end else None
        if sec and sec[0].startswith(".text.hot."):
            marked.add(n)
    dist = dict.fromkeys(hot, 0)
    frontier = sorted(hot)
    while frontier:
        nxt = []
        for f in frontier:
            for t in sorted(edges.get(f, ())):
                if t not in dist:
                    dist[t] = dist[f] + 1
                    nxt.append(t)
        frontier = nxt
    roots = sorted(h for _, hs in source_tiers()[0] for h in hs)    # the handlers with a priority write
    isr, todo = set(roots), list(roots)
    while todo:
        for t in edges.get(todo.pop(), ()):
            if t not in isr:
                isr.add(t)
                todo.append(t)
    callers, from_marked = {}, set()
    for f, ts in edges.items():
        for t in ts:
            if f in dist and t in dist and dist[f] == dist[t] - 1:
                callers[t] = callers.get(t, 0) + 1
            if f in marked:
                from_marked.add(t)
    nm3 = "\n".join(f"{a:08x} t {n}" for a, _, n in funcs)     # the gate reads "nm" without sizes
    lambdas = {n for _, n in slow_hot_lambdas(nm3, hot_start, hot_end, lo=hot_end)}
    best = {}
    for a, size, n in funcs:
        if a < hot_end or DENY.match(n):
            continue
        sec = section_of(a)
        if sec is None or not sec[0].startswith(".text") or sec[0].startswith(COLD_PREFIX):
            continue
        if n.split(".")[0] in lambdas:
            key = (0, -2, 0, 0, n)
        elif n in isr:
            key = (0, -1, 0, size.bit_length(), n)
        elif n in dist:
            prio = 2 if ENTRY.search(n) else 1 if n in from_marked else 0
            key = (dist[n], -prio, -callers.get(n, 0), size.bit_length(), n)
        else:
            continue
        best[sec] = min(best.get(sec, key), key)
    denied = {section_of(a) for a, _, n in funcs if DENY.match(n)}
    return sorted((k, s) for s, k in best.items() if s not in denied)


def select(ranked, room):
    """Whole rank levels until they cover the room: a cut by exact size would move with every edit."""
    out, level, total = [], None, 0
    for k, s in ranked:
        if k[0] != level:
            if total >= room:
                break
            level = k[0]
        out.append((k, s))
        total += s[2]
    return out, total


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--map", required=True)
    ap.add_argument("--nm", required=True)
    ap.add_argument("--cg", required=True, help="directory of the LTO .ci call-graph files")
    ap.add_argument("-o", "--out", default="-")
    a = ap.parse_args()
    nm_text = pathlib.Path(a.nm).read_text()
    funcs, syms = parse_nm(nm_text)
    if "__hot_start" not in syms or "__hot_end" not in syms:
        sys.exit("hotfill: __hot_start / __hot_end missing from the ELF")
    sections = sorted(set(parse_map(pathlib.Path(a.map).read_text(errors="replace"))), key=lambda s: (s[1], s[0]))
    files = ci_files([a.cg], pathlib.Path(a.cg).parent)
    _, _, edges = load_text(p.read_text(errors="replace") for p in files)
    room = 0x08040000 - syms["__hot_end"]
    ranked, total = select(rank(sections, funcs, syms, edges), room)
    lines = ["/* Generated by tools/hotfill.py (Makefile link rule): cold code the hot block calls, best first. */"]
    seen = set()
    for _, sec in ranked:
        p = pattern(sec)
        if p not in seen:
            seen.add(p)
            lines.append(p)
    text = "\n".join(lines) + "\n"
    if a.out == "-":
        sys.stdout.write(text)
    else:
        pathlib.Path(a.out).write_text(text)
    print(f"  FILL  {len(seen)} sections, {total} B ranked for {room} B of zero-wait room",
          file=sys.stderr)


if __name__ == "__main__":
    main()
