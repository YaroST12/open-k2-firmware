#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Zero-wait window placement from the tracked hot list (tools/zw_hot.txt). Run by the Makefile link rule.

usage: zw_place.py --list tools/zw_hot.txt --map MAP --nm NM --cg DIR --pins OUT --fill OUT

The AT32F403A runs flash below 0x08040000 with zero wait states. tools/zw_hot.txt (written by "tools/zw_plan.py list"
from one K2_PCPROF=2 run) names the code to put there: pins (P, deadline code kept whatever its heat) and the sampled
code (H), hottest per byte first. From the first link's map, "nm -S -n" and the GCC call graph this tool writes two
linker fragments:
  --pins  the hot block (link.ld, asserted inside the window): the P entries, the tier-0 interrupt handlers' call-graph
          closure (the sampler shares their priority, so it never sees them) and the lambdas of all of these
  --fill  the H entries in list order, right after the hot block; not asserted, so code growth pushes the coldest of
          them past 0x08040000 first
Entries match a function by name with any .isra/.constprop/.lto_priv/.part suffix dropped; a name that matches nothing is
skipped (the gate's "hot" step reports what the list still covers). The output depends only on the code, not on where
the first link put it, so a second link is needed only when it changes.

--match REF_NM (the K2_SELFTEST=1 image; "nm -S -n" of the shipping image built from the same tree): the fill is instead the
functions that start in the reference's window past its hot block, in the reference's order, then padding up to 0x08040000,
then the rest of the list. A measured function then runs zero-wait in the selftest image exactly when it does in the shipping
image, whatever the extra callers change in the code before it (LTO sizes) and whatever the image leaves out to fit.
"""
import argparse
import bisect
import pathlib
import re
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from stack_depth import ci_files, load_text, source_tiers  # noqa: E402

DENY = re.compile(r"^_ZN2k27systick8delay_(us|ms)E")     # busy loops timed at wait-state speed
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


def base(name):
    """A function name without the compiler's clone and LTO suffixes (.isra.0, .constprop.1, .lto_priv.0, .part.0)."""
    return name.split(".")[0]


def pattern(sec):
    """The linker input-section pattern of one section: by archive member for a generic library section; a ':' (K2_HOT
    names end in <file>:<line>) becomes the one-character wildcard, since ':' separates archive and member. None for a
    generic section of a non-archive object (an LTO partition's name changes every link)."""
    name, _, _, path = sec
    m = ARCHIVE.match(path)
    if not name.startswith(".text.") and not name.startswith(".rodata."):
        return f"*{m.group(1)}:{m.group(2)}({name})" if m else None
    head, _, rest = f"*({name})".partition("(")
    return head + "(" + rest.replace(":", "?")


def read_list(text):
    """[(kind 'P' or 'H', heat, bytes, name)] from tools/zw_hot.txt; '#' starts a comment."""
    out = []
    for line in text.splitlines():
        f = line.split("#", 1)[0].split()
        if len(f) == 4 and f[0] in ("P", "H"):
            out.append((f[0], float(f[1]), int(f[2]), f[3]))
    return out


def section_index(sections):
    starts = [s[1] for s in sections]

    def of(addr):
        i = bisect.bisect_right(starts, addr) - 1
        return i if i >= 0 and sections[i][1] <= addr < sections[i][1] + sections[i][2] else None
    return of


def tier0_names(edges):
    """The tier-0 interrupt handlers (the highest priority tools/stack_depth.py finds in the sources) and every function
    they call directly."""
    tiers = source_tiers()[0]
    roots = [h for p, hs in tiers if p == min(q for q, _ in tiers) for h in hs] if tiers else []
    seen, todo = set(roots), list(roots)
    while todo:
        for t in edges.get(todo.pop(), ()):
            if t not in seen:
                seen.add(t)
                todo.append(t)
    return seen


def lambdas_of(funcs, names):
    """Lambdas and local-class methods (_ZZ<encoding>E{U,N}...) of the functions in names, nested ones included: a pin
    does not carry over to them (tools/gate.py slow_hot_lambdas uses the same rule)."""
    enc = {base(n) for n in names}
    cand = sorted({base(n) for _, _, n in funcs if n.startswith("_ZZ")})
    out, grown = set(), True
    while grown:
        grown = False
        for n in cand:
            if n not in out and any(n[i] == "E" and n[i + 1:i + 2] in ("U", "N") and "_Z" + n[3:i] in enc
                                    for i in range(4, len(n) - 1)):
                out.add(n)
                enc.add(n)
                grown = True
    return out


def resolve(entries, sections, funcs, extra_pins=()):
    """(pin section indices, ranked section indices in list order, unmatched entries)."""
    of = section_index(sections)
    by_name = {}
    for a, _, n in funcs:
        i = of(a)
        if i is not None:
            by_name.setdefault(base(n), []).append(i)

    def ok(i, n):
        name = sections[i][0]
        return name.startswith(".text") and not name.startswith(COLD_PREFIX) and not DENY.match(n)

    pin_names = {n for k, _, _, n in entries if k == "P"} | set(extra_pins)
    pin_names |= lambdas_of(funcs, pin_names)
    pins, missing = [], []
    for n in sorted(pin_names):
        pins += [i for i in by_name.get(base(n), ()) if ok(i, n)]
    pins = list(dict.fromkeys(pins))
    taken, ranked = set(pins), []
    for e in entries:
        hits = [i for i in by_name.get(base(e[3]), ()) if ok(i, e[3])]
        if not hits:
            missing.append(e)
        if e[0] == "H":
            for i in hits:
                if i not in taken:
                    taken.add(i)
                    ranked.append(i)
    return pins, ranked, missing


def fragment(head, sections, idx):
    lines, seen = [f"/* Generated by tools/zw_place.py from tools/zw_hot.txt: {head} */"], set()
    for i in idx:
        if isinstance(i, str):      # a linker statement (match mode)
            lines.append(i)
            continue
        p = pattern(sections[i])
        if p and p not in seen:
            seen.add(p)
            lines.append(p)
    return "\n".join(lines) + "\n"


ZW_END = 0x08040000


def match_fill(ref_text, sections, funcs, pins, ranked, text_start):
    """(fill items, matched function count, reference functions with no section here): the reference image's window fill
    (functions starting at or past its __hot_fill_start and below ZW_END, in address order; the one that crosses ZW_END
    last, at its reference address), __zw_match_end where the code before it ends (link.ld asserts it inside the window),
    padding to ZW_END, then the ranked sections not placed yet."""
    ref_funcs, ref_syms = parse_nm(ref_text)
    if "__hot_fill_start" not in ref_syms:
        raise SystemExit("zw_place.py --match: the reference nm has no __hot_fill_start (not a placed image)")
    lo = ref_syms["__hot_fill_start"]
    of = section_index(sections)
    by_name = {}
    for a, _, n in funcs:
        i = of(a)
        if i is not None and sections[i][0].startswith(".text"):
            by_name.setdefault(base(n), []).append(i)
    taken = set(pins)
    inside, across, across_at, missing = [], [], ZW_END, 0
    for a, s, n in sorted(f for f in ref_funcs if lo <= f[0] < ZW_END):
        hits = [i for i in by_name.get(base(n), ()) if i not in taken]
        if not hits and not any(i in taken for i in by_name.get(base(n), ())):
            missing += 1
        taken.update(hits)
        if a + s > ZW_END:
            across_at = min(across_at, a)
            across.extend(hits)
        else:
            inside.extend(hits)
    # Offsets from the start of .text (a '.' assignment inside an output section is one): ABSOLUTE(.) here left ld's
    # first sizing pass with a huge pad, and its long-branch veneers stayed in the image (calls through 8-byte stubs);
    # ADDR(.text) is refused there.
    def upto(addr):
        return f". = MAX(., 0x{addr - text_start:x});   /* 0x{addr:08x} */"
    items = inside + ["__zw_match_end = .;   /* link.ld asserts it inside the window */"]
    items += ([upto(across_at)] + across if across else []) + [upto(ZW_END)]
    items += [i for i in ranked if i not in taken]
    return items, len(inside) + len(across), missing


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--list", required=True)
    ap.add_argument("--map", required=True)
    ap.add_argument("--nm", required=True)
    ap.add_argument("--cg", required=True, help="directory of the LTO .ci call-graph files")
    ap.add_argument("--pins", required=True)
    ap.add_argument("--fill", required=True)
    ap.add_argument("--match", help='"nm -S -n" of the shipping image (K2_SELFTEST=1 images: its window, not the list)')
    a = ap.parse_args(argv)
    entries = read_list(pathlib.Path(a.list).read_text())
    funcs, _ = parse_nm(pathlib.Path(a.nm).read_text())
    map_text = pathlib.Path(a.map).read_text(errors="replace")
    sections = sorted(set(parse_map(map_text)), key=lambda s: (s[1], s[0]))
    _, _, edges = load_text(p.read_text(errors="replace") for p in ci_files([a.cg], pathlib.Path(a.cg).parent))
    pins, ranked, missing = resolve(entries, sections, funcs, tier0_names(edges))
    pathlib.Path(a.pins).write_text(fragment("pins, tier-0 closure and their lambdas", sections, pins))
    if a.match:
        text_start = int(re.search(r"^\.text\s+0x([0-9a-f]+)", map_text, re.M).group(1), 16)
        fill, n, lost = match_fill(pathlib.Path(a.match).read_text(), sections, funcs, pins, ranked, text_start)
        pathlib.Path(a.fill).write_text(fragment("the shipping image's window fill (--match), then the list", sections, fill))
        print(f"  ZW    match: {n} sections of the shipping window, {lost} of its functions not out of line here",
              file=sys.stderr)
    else:
        pathlib.Path(a.fill).write_text(fragment("sampled code, hottest per byte first", sections, ranked))
    print(f"  ZW    pins {len(pins)} sections {sum(sections[i][2] for i in pins)} B, ranked {len(ranked)} sections "
          f"{sum(sections[i][2] for i in ranked)} B, {len(missing)} of {len(entries)} list names unmatched", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
