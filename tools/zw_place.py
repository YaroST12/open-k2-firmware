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
image, whatever the extra callers change in the code before it (LTO sizes) and whatever the image leaves out to fit. The
slack before the crossing function takes the out-of-line copies of listed (H) code the shipping image inlines (the selftest
forces them by taking their address), then the selftest's own timed bodies. To make room for all of these the last functions of
the window that the list does not name and no check reaches go past it (__st_evict_start..__st_evict_end), in this image only.
"""
import argparse
import bisect
import json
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
    """The linker input-section pattern of one section: by archive member for a generic library section; a ':' (K2_HOT_DATA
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


MERGED = re.compile(r"\.str\d+\.\d+$")   # a merged string input section (SHF_MERGE): .rodata.<fn>.str1.1


def section_index(sections):
    """addr -> the index in `sections` of the input section holding it, or None. The map lists every merged string section
    at the merged blob's address with its own input size, so that address can also be a real section's start: a merged
    entry listed where a non-merge entry starts claims no address, and in any tie a non-merge entry wins (gate step 12,
    2026-12-15: kMsos1 was read as fmt_line's strings)."""
    real = {s[1] for s in sections if not MERGED.search(s[0])}
    keep = [i for i, s in enumerate(sections) if not (MERGED.search(s[0]) and s[1] in real)]
    keep.sort(key=lambda i: (sections[i][1], MERGED.search(sections[i][0]) is None))   # non-merge last among equal starts
    starts = [sections[i][1] for i in keep]

    def of(addr):
        j = bisect.bisect_right(starts, addr) - 1
        if j < 0:
            return None
        i = keep[j]
        return i if sections[i][1] <= addr < sections[i][1] + sections[i][2] else None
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
BODY = ".text.selftest_body."   # the selftest's timed check bodies (src/core/math_selftest.cpp K2_ST_BODY)
# The deadline checks' wait-state code and tables, at one fixed spot past the window (match mode): their cycles then move only
# when that code does, not with every unrelated link (docs/dev/MATH_SELFTEST.md, "Pinned cold closure").
PIN_ALIGN = 0x1000
BODY_ALIGN = 32   # each selftest body in the window slack starts on a 32 B boundary: a fetch-line shift of a 1 % check is 2 %
EVICT_MARGIN = 128   # the room's own margins (64 B on a fresh link) and the alignment of the sections left in the fill
PIN_EACH = 32   # each pinned section starts on its own boundary: one that grows moves the others by whole flash lines only
CHECK_FN = re.compile(r"_ZN2k28selftest12_GLOBAL__N_1\d+check_(\w+)ERNS1_3OutE")


def code_refs(disasm, at, inside=None):
    """{function: set of names}: from "objdump -d", the targets of bl / blx / b.w / b and the literal-pool words that start a
    symbol (an opaque() call or a table leaves only the word; Thumb code addresses carry bit 0). `at` maps addresses (each
    function's with and without bit 0) to names; `inside` (optional) names the symbol an address lies inside, for a pointer into a
    table (kRows + 8). Never the symbol after an address: a guess at the neighbour (a table's biased base, a loop's end
    pointer) named whatever the last link put there, so two links of one tree pinned different blocks (1073 vs 1075, pd_sink
    57311 vs 57885 cycles on the K2)."""
    refs, cur = {}, None
    head = re.compile(r"^([0-9a-f]{8}) <(.+)>:$")
    for line in disasm.splitlines():
        m = head.match(line)
        if m:
            cur = refs.setdefault(m.group(2), set())
            continue
        if cur is None:
            continue
        for t in re.findall(r"\b(?:bl|blx|b\.w|b)\s+(?:0x)?([0-9a-f]+) <", line):
            if int(t, 16) in at:
                cur.add(at[int(t, 16)])
        for w in re.findall(r"\.word\s+0x([0-9a-f]{8})", line):
            n = at.get(int(w, 16)) or at.get(int(w, 16) & ~1)
            if n:
                cur.add(n)
            elif inside and (h := inside(int(w, 16))):
                cur.add(h)
    return refs


def inside_of(funcs):
    """inside() for code_refs: the sized symbol whose extent holds an address (None when no symbol does)."""
    syms = sorted((a, s, n) for a, s, n in funcs if s)
    starts = [a for a, _, _ in syms]

    def inside(v):
        i = bisect.bisect_right(starts, v) - 1
        return syms[i][2] if i >= 0 and v < syms[i][0] + syms[i][1] else None
    return inside


def pin_closure(refs, sections, funcs, checks):
    """Section indices of what the named selftest checks (None: every check) reach (code and data), through code sections only,
    sorted by section name; the caller drops what the window holds."""
    of = section_index(sections)
    sec = {}
    for a, _, n in funcs:
        i = of(a) if of(a) is not None else of(a & ~1)
        if i is not None:
            sec.setdefault(n, i)
    roots = [n for n in refs if (m := CHECK_FN.fullmatch(n)) and (checks is None or m.group(1) in checks)]
    seen, todo = set(roots), list(roots)
    while todo:
        n = todo.pop()
        if n not in sec or not sections[sec[n]][0].startswith(".text"):
            continue
        for t in refs.get(n, ()):
            if t not in seen:
                seen.add(t)
                todo.append(t)
    idx = {sec[n] for n in seen if n in sec and pattern(sections[sec[n]])}
    return sorted(idx, key=lambda i: sections[i][0])


def measured_closure(edges):
    """{name without clone suffix: number of selftest checks that reach it}: the call-graph closure of each k2::selftest
    check_* (tools/gate.py selftest_measured uses the same roots), the selftest's own code left out."""
    count = {}
    for root in (n for n in edges if "selftest" in n and "check_" in n):
        seen, todo = {root}, [root]
        while todo:
            for t in edges.get(todo.pop(), ()):
                if t not in seen:
                    seen.add(t)
                    todo.append(t)
        for n in {s.split(".")[0] for s in seen if "selftest" not in s}:
            count[n] = count.get(n, 0) + 1
    return count


def match_fill(ref_text, sections, funcs, pins, ranked, text_start, edges=None, syms=None, pinned=(), deadline=(), reached=()):
    """(fill items, matched function count, reference functions with no section here, copies placed, copies left): the
    reference image's window fill (functions starting at or past its __hot_fill_start and below ZW_END, in address order;
    the one that crosses ZW_END last, at its reference address), padding to ZW_END, then the ranked sections not placed
    yet. Between the fill and the crossing function, in the room the padding would take, go the listed (H) functions the
    selftest checks reach that the reference has no out-of-line copy of (it inlines them into its own hot code): the ones
    most checks reach first, then the smaller. __zw_match_end (link.ld asserts it inside the window) ends that part.
    `pinned` (pin_closure) not in the window then follows at the next PIN_ALIGN boundary past it, between __st_pin_start and
    __st_pin_end; the last item of the returned tuple is (sections pinned, their bytes).
    The bodies always get their room: the last sections of the fill that are neither ranked nor `reached` (pin_closure of every
    check) nor in the checks' call graph go past the window, as many as the bodies are long. That amount does not look at the slack
    of this link, so the choice is the same on every relink."""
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
    reach = measured_closure(edges or {})
    todo = [i for i, s in enumerate(sections) if s[0].startswith(BODY) and i not in taken]
    need = sum(((sections[i][2] + 3) & ~3) + BODY_ALIGN - 4 for i in todo) + (EVICT_MARGIN if todo else 0)
    keep = set(ranked) | set(reached) | set(pinned) | {i for n, idx in by_name.items() if n in reach for i in idx}
    evicted = []
    for i in reversed(inside):
        if need <= 0:
            break
        if i not in keep and i not in evicted and pattern(sections[i]):
            evicted.append(i)
            need -= sections[i][2]
    evicted = [i for i in inside if i in evicted]
    inside = [i for i in inside if i not in evicted]
    # Copies of inlined hot code: room = the crossing function's address minus where the fill ends. The first link of an
    # incremental build already has this fill (__zw_match_inside_end); a fresh one counts each section rounded up to 4.
    syms = syms or {}
    limit = across_at
    if "__zw_match_inside_end" in syms:
        room = limit - syms["__zw_match_inside_end"] - 16
    elif "__hot_fill_start" in syms:
        # A link without this placement (a fresh build links once with empty fragments): add the pins its hot block does
        # not hold yet (their addresses in this map), and keep a wider margin for alignment.
        hot = range(syms.get("__hot_start", 0), syms.get("__hot_end", 0))
        unplaced = sum((sections[i][2] + 3) & ~3 for i in pins if sections[i][1] not in hot)
        room = limit - syms["__hot_fill_start"] - unplaced - sum((sections[i][2] + 3) & ~3 for i in inside) - 64
    else:
        room = 0
    ref_names = {base(n) for _, _, n in ref_funcs}
    listed = set(ranked)   # H entries: the profile's code; nothing else is a copy candidate
    cands = sorted({i for n, idx in by_name.items() if n in reach and n not in ref_names
                    for i in idx if i not in taken and i in listed},
                   key=lambda i: (-max(reach.get(base(n), 0) for a, _, n in funcs if of(a) == i), sections[i][2], i))
    copies, left = [], []
    for i in cands:
        size = (sections[i][2] + 3) & ~3
        if size <= room:
            copies.append(i)
            room -= size
        else:
            left.append(i)
    taken.update(copies)
    # Then the selftest's own timed bodies (.text.selftest_body.<rank>_<name>, src/core/math_selftest.cpp), in rank order:
    # wait states in the harness hide the measured code, so these raise what a check can see. A body that does not fit is
    # skipped for a smaller one after it. The helper (rank 00) first, then the DEADLINE checks' bodies, then the rest, so a hot
    # body never takes room a deadline body could still use, whatever rank the source gives it.
    def body_key(i):
        name = sections[i][0][len(BODY):]
        return (0 if name.startswith("00_") else 1 if name.partition("_")[2] in deadline else 2, name)
    bodies, cold = [], []
    for i in sorted((i for i, s in enumerate(sections) if s[0].startswith(BODY) and i not in taken), key=body_key):
        size = (sections[i][2] + 3) & ~3
        size += BODY_ALIGN - 4   # worst case of the alignment pad (the address is not known here)
        if size <= room:
            bodies.append(i)
            room -= size
        else:
            cold.append(i)
    taken.update(bodies)

    # Offsets from the start of .text (a '.' assignment inside an output section is one): ABSOLUTE(.) here left ld's
    # first sizing pass with a huge pad, and its long-branch veneers stayed in the image (calls through 8-byte stubs);
    # ADDR(.text) is refused there.
    def upto(addr):
        return f". = MAX(., 0x{addr - text_start:x});   /* 0x{addr:08x} */"
    items = inside + ["__zw_match_inside_end = .;"] + copies
    for i in bodies:
        items += [f". = ALIGN({BODY_ALIGN});", i]
    items += ["__zw_match_end = .;   /* link.ld asserts it inside the window */"]
    items += ([upto(across_at)] + across if across else []) + [upto(ZW_END)]
    pin = [i for i in pinned if i not in taken]
    taken.update(pin)
    items += [f". = ALIGN(0x{PIN_ALIGN:x});   /* an absolute boundary */", "__st_pin_start = .;"] + \
        [x for i in pin for x in (f". = ALIGN({PIN_EACH});", i)] + \
        ["__st_pin_end = .;"] if pin else []
    items += ["__st_evict_start = .;"] + evicted + ["__st_evict_end = .;"] if evicted else []
    items += [i for i in ranked if i not in taken]
    return (items, len(inside) + len(across), missing, (len(copies), len(left)), (len(bodies), len(cold)),
            (len(pin), sum(sections[i][2] for i in pin)))


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--list", required=True)
    ap.add_argument("--map", required=True)
    ap.add_argument("--nm", required=True)
    ap.add_argument("--cg", required=True, help="directory of the LTO .ci call-graph files")
    ap.add_argument("--pins", required=True)
    ap.add_argument("--fill", required=True)
    ap.add_argument("--match", help='"nm -S -n" of the shipping image (K2_SELFTEST=1 images: its window, not the list)')
    ap.add_argument("--dis", help='"objdump -d" of the link (--match): the deadline checks\' closure to pin past the window')
    ap.add_argument("--classes", help="tools/perf_baseline.json (--match): its deadline checks are the ones pinned")
    a = ap.parse_args(argv)
    entries = read_list(pathlib.Path(a.list).read_text())
    funcs, syms = parse_nm(pathlib.Path(a.nm).read_text())
    map_text = pathlib.Path(a.map).read_text(errors="replace")
    sections = sorted(set(parse_map(map_text)), key=lambda s: (s[1], s[0]))
    _, _, edges = load_text(p.read_text(errors="replace") for p in ci_files([a.cg], pathlib.Path(a.cg).parent))
    pins, ranked, missing = resolve(entries, sections, funcs, tier0_names(edges))
    pathlib.Path(a.pins).write_text(fragment("pins, tier-0 closure and their lambdas", sections, pins))
    if a.match:
        text_start = int(re.search(r"^\.text\s+0x([0-9a-f]+)", map_text, re.M).group(1), 16)
        pinned, checks, reached = [], set(), []
        if a.classes:
            checks = {c for c, k in json.loads(pathlib.Path(a.classes).read_text()).get("classes", {}).items() if k == "deadline"}
        if a.dis and a.classes:
            at = {}
            for addr, _, name in funcs:
                at.setdefault(addr, name)
                at.setdefault(addr & ~1, name)
            dis = pathlib.Path(a.dis).read_text()
            pinned = pin_closure(code_refs(dis, at, inside_of(funcs)), sections, funcs, checks)
            reached = pin_closure(code_refs(dis, at), sections, funcs, None)   # code is reached at its start only
        fill, n, lost, (placed, left), (bodies, cold), (npin, pin_b) = match_fill(
            pathlib.Path(a.match).read_text(), sections, funcs, pins, ranked, text_start, edges, syms, pinned, checks, reached)
        pathlib.Path(a.fill).write_text(fragment("the shipping image's window fill (--match), then the list", sections, fill))
        print(f"  ZW    match: {n} sections of the shipping window, {lost} of its functions not out of line here; "
              f"{placed} copies of inlined hot code in its slack, {left} past it; {bodies} selftest bodies in it, "
              f"{cold} past it; {npin} sections ({pin_b} B) of the deadline checks' cold closure pinned past it", file=sys.stderr)
    else:
        pathlib.Path(a.fill).write_text(fragment("sampled code, hottest per byte first", sections, ranked))
    print(f"  ZW    pins {len(pins)} sections {sum(sections[i][2] for i in pins)} B, ranked {len(ranked)} sections "
          f"{sum(sections[i][2] for i in ranked)} B, {len(missing)} of {len(entries)} list names unmatched", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
