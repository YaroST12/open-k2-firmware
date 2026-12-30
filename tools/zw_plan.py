#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Zero-wait window planner: rank the code a K2_PCPROF=2 run executed; write the tracked hot list or plan a smaller window.

    python3 tools/zw_plan.py list --log RUN/stream/log.jsonl --map build-prof/open_k2.map --elf build-prof/open_k2.elf \
        --b1 3.07 --keep-pins tools/zw_hot.txt [--force REGEX] --out tools/zw_hot.txt

    python3 tools/zw_plan.py rank --log RUN/stream/log.jsonl --map build-prof/open_k2.map --elf build-prof/open_k2.elf \
        [--phases RUN/phases.json] [--budget 113612] [--b1 2.5] [--b2 3.3] [--json OUT]
    python3 tools/zw_plan.py ld   ... --link link.ld --out build-zw128/link_zw.ld
    python3 tools/zw_plan.py check --log ... --map build-prof/open_k2.map --elf build-prof/open_k2.elf --bmap build-zw128/open_k2.map

Heat is the [PROF] samples (tools/pcprof.py) that fall in each input section of the .text output section (the linker's unit
of placement), divided by the measured slowdown of where that section ran (--b1 for bank 1 past the window, --b2 for bank 2),
so every section is scored as if it ran from the window. "rank" lists the sections by heat per byte and what a window of
--budget bytes after __hot_start would hold, then predicts, per phase, the share of time added by the code it leaves out
(its samples x (factor - 1)). "ld" writes that plan as a linker script: link.ld with the hot block replaced by the kept
sections (asserted to end by --end; --force adds deadline code by name) and the zero-wait fill replaced by never-sampled code from past 0x08040000 that pads the rest of today's window (padding with today's window
code would keep that code fast),
so on today's chip everything sampled but not kept runs past 0x08040000, as it would under a --end window. "check" reads the
link of that script and lists any sampled section that still sits in the padded zone. --phases is a JSON list of
{"name", "t0", "t1"} host wall times (the stream's "wall"); without it the run is one phase.
"""
import argparse
import bisect
import collections
import json
import pathlib
import re
import subprocess
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import pcprof  # noqa: E402
from stack_depth import ci_files, load_text  # noqa: E402
from zw_place import base, parse_map, parse_nm, pattern, read_list, tier0_names  # noqa: E402

WINDOW_END, BANK2 = 0x08040000, 0x08080000
DENY = re.compile(r"^\.text\.(startup|unlikely|exit)|_ZN2k27systick8delay_(us|ms)E")   # boot-only, or timed at wait-state speed
# Kept whatever the samples say: tables an interrupt handler reads (link.ld keeps them off bank 2) and the K2_HOT_DATA tables
# (PC samples cannot see data reads). The code the tier-0 handlers reach is added from the call graph (tier0_sections): the
# sampler shares their tier, so it never sees them run.
MUST = re.compile(r"^\.rodata\.(hot\.|_usbd_driver|_ZN2k24pins8load_pwmE)")
# Hot-block data that is not K2_HOT_DATA: the fonts and glyph tables (--data small leaves these out, --data none all of it).
FONTS = re.compile(r"font_(12|16|24|48|64)E|_GLOBAL__N_1L6(bitmap|glyphs)E|kIconBitsE")


def phase_lines(log, phases):
    """{phase: [log text]} from a k2_stream log.jsonl, split by the host wall time of each line."""
    out = collections.defaultdict(list)
    with open(log, encoding="utf-8", errors="replace") as f:
        for ln in f:
            try:
                rec = json.loads(ln)
            except ValueError:
                continue
            t, wall = rec.get("text", ""), rec.get("wall", 0.0)
            if "[PROF]" not in t:
                continue
            name = "run"
            for p in phases or ():
                if p["t0"] <= wall < p["t1"] + 0.5:   # a sample is logged up to ~0.5 s after it is taken
                    name = p["name"]
                    break
            else:
                if phases:
                    name = "between"
            out[name].append(t)
    return out


def samples(log, phases):
    """{phase: [address]}: thread and handler PCs (the K2_PCPROF=2 sampler logs both as addresses)."""
    out = {}
    for name, lines in phase_lines(log, phases).items():
        by_kind, _, _ = pcprof.parse(lines)
        out[name] = [a for v in by_kind.values() for a in v if not isinstance(a, tuple)]
    return out


def wfi_addresses(elf):
    """Return addresses of every wfi: a sample there is the loop asleep (idle), not code to place."""
    res = subprocess.run(["llvm-objdump", "-d", "--triple=thumbv7em-none-eabi", elf], capture_output=True, text=True, check=True)
    return {int(m.group(1), 16) + 2 for m in re.finditer(r"^\s*([0-9a-f]+):\s+[0-9a-f ]+\s+wfi\b", res.stdout, re.M)}


def zone_factor(addr, b1, b2):
    return 1.0 if addr < WINDOW_END else b1 if addr < BANK2 else b2


def heat(sections, addrs, b1, b2, idle):
    """(normalised heat per section index, samples per section index, idle count, outside count)."""
    starts = [s[1] for s in sections]
    h, n = collections.Counter(), collections.Counter()
    idle_n = outside = 0
    for a in addrs:
        if a in idle:
            idle_n += 1
            continue
        i = bisect.bisect_right(starts, a) - 1
        if i < 0 or not sections[i][1] <= a < sections[i][1] + sections[i][2]:
            outside += 1
            continue
        h[i] += 1.0 / zone_factor(a, b1, b2)
        n[i] += 1
    return h, n, idle_n, outside


def section_index(sections):
    starts = [s[1] for s in sections]

    def of(addr):
        i = bisect.bisect_right(starts, addr) - 1
        return i if i >= 0 and sections[i][1] <= addr < sections[i][1] + sections[i][2] else None
    return of


def tier0_sections(sections, nm_text, cg_dir):
    """Indices of the sections holding the tier-0 handlers and everything they call (direct calls, GCC call graph)."""
    funcs, _ = parse_nm(nm_text)
    _, _, edges = load_text(p.read_text(errors="replace") for p in ci_files([cg_dir], pathlib.Path(cg_dir).parent))
    seen = tier0_names(edges)
    of = section_index(sections)
    return {i for a, _, n in funcs if n in seen for i in [of(a)] if i is not None}


def must_sections(sections, hot_start, hot_end, data, tier0):
    """MUST, the tier-0 code and the hot block's other data per --data (all / small = without the fonts / none)."""
    out = set(tier0)
    for i, s in enumerate(sections):
        if MUST.search(s[0]):
            out.add(i)
        elif data != "none" and hot_start <= s[1] < hot_end and not s[0].startswith(".text"):
            if data == "all" or not FONTS.search(s[0]):
                out.add(i)
    return out


def plan(sections, h, budget, must=()):
    """Kept section indices: the must set first, then by heat per byte until the budget is spent (a section that does not fit
    is skipped, a smaller one may still go in)."""
    kept, used = [], 0
    for i, s in enumerate(sections):
        if MUST.search(s[0]) or i in must:
            kept.append(i)
            used += s[2]
    order = sorted((i for i in h if i not in kept and sections[i][0].startswith(".text") and not DENY.search(sections[i][0])),
                   key=lambda i: (-h[i] / sections[i][2], sections[i][0]))
    for i in order:
        if used + sections[i][2] <= budget:
            kept.append(i)
            used += sections[i][2]
    return kept, used


def ld_pattern(sec):
    """The input-section pattern (zw_place.pattern: a ':' becomes the one-character wildcard)."""
    return pattern(sec) or f"*({sec[0]})"


def predict(phase_addrs, sections, kept, b1, b2, idle, factor):
    """Per phase: samples, idle share, and the share of wall time the code left out would add (its window-speed samples x
    (factor - 1))."""
    keep = set(kept)
    out = {}
    for name, addrs in phase_addrs.items():
        h, _, idle_n, outside = heat(sections, addrs, b1, b2, idle)
        n = len(addrs)
        lost = sum(v for i, v in h.items() if i not in keep and sections[i][1] < WINDOW_END)
        moved_in = sum(v for i, v in h.items() if i in keep and sections[i][1] >= WINDOW_END)
        out[name] = {"samples": n, "idle_pct": round(100.0 * idle_n / n, 1) if n else 0.0, "outside": outside,
                     "demoted_heat": round(lost, 1), "promoted_heat": round(moved_in, 1),
                     "added_pct": round(100.0 * (lost * (factor - 1.0)) / n, 2) if n else 0.0}
    return out


def nm_symbols(elf):
    res = subprocess.run(["nm", "-n", "-C", elf], capture_output=True, text=True, check=True)
    syms = []
    for ln in res.stdout.splitlines():
        f = ln.split(None, 2)
        if len(f) == 3 and f[1] in "tTwW":
            syms.append((int(f[0], 16), f[2]))
    return syms


def name_of(syms, addr):
    i = bisect.bisect_right([s[0] for s in syms], addr | 1) - 1
    return syms[i][1] if i >= 0 else "?"


def emit_ld(link_text, sections, kept, h, end, pad_to):
    """link.ld with the hot block = the kept sections and the fill = never-sampled code up to pad_to."""
    kept_set = set(kept)
    keep_lines = sorted({ld_pattern(sections[i]) for i in kept})
    kept_names = {sections[i][0] for i in kept}
    room, filler, seen = pad_to - end + 4096, [], set()
    for i, s in enumerate(sections):
        if room <= 0:
            break
        # Only code that already runs past today's window: padding with today's window code would keep it fast in the test.
        if s[1] < WINDOW_END or i in kept_set or i in h or s[0] in kept_names or not s[0].startswith(".text") or DENY.search(s[0]):
            continue
        p = ld_pattern(s)
        if p in seen or any(sections[j][0] == s[0] for j in h):   # a name shared with a sampled section would pull it in
            continue
        seen.add(p)
        filler.append(p)
        room -= s[2]
    block = ["    /* K2_HOT_BLOCK_BEGIN (tools/zw_plan.py: the kept sections of a %d B window) */" % (end - 0x08000000)]
    block += ["    " + p for p in keep_lines]
    block += ['    __zw_kept_end = .;', "    /* K2_HOT_BLOCK_END */"]
    fill = ["    /* K2_HOT_FILL_BEGIN (tools/zw_plan.py: never-sampled code, padding the rest of today's window) */"]
    fill += ["    " + p for p in filler]
    fill += ['    __zw_pad_end = .;']
    # The sampled code left out, hottest first, right past the window: where a smaller window's ranked fill would put it.
    demoted = sorted((i for i in h if i not in kept_set and sections[i][0].startswith(".text") and sections[i][0] not in kept_names),
                     key=lambda i: (-h[i] / sections[i][2], sections[i][0]))
    fill += ["    " + p for p in dict.fromkeys(ld_pattern(sections[i]) for i in demoted)]
    fill += ["    /* K2_HOT_FILL_END */"]
    text = re.sub(r"[ \t]*/\* K2_HOT_BLOCK_BEGIN.*?K2_HOT_BLOCK_END \*/\n", lambda m: "\n".join(block) + "\n", link_text, flags=re.S)
    text = re.sub(r"[ \t]*/\* K2_HOT_FILL_BEGIN.*?K2_HOT_FILL_END \*/\n", lambda m: "\n".join(fill) + "\n", text, flags=re.S)
    text += ('ASSERT(__zw_kept_end <= 0x%08X, "zw_plan: the kept set overflows the planned window")\n'
             'ASSERT(__zw_pad_end >= 0x%08X, "zw_plan: the padding ends inside the window: sampled code would run zero-wait")\n'
             % (end, pad_to))
    return text


# The sampler itself, absent from every other build, and the outliner's pieces (tools/asm_outline.py): a piece is named after its
# text, and one that is hot disappears when its callers are listed.
PROFILER = re.compile(r"^(?:_ZN2k26pcprof|k2_outlined_)")


def write_list(sections, h, funcs, pins, out, head, extra_pins=()):
    """tools/zw_hot.txt: the pin sections (P), then every sampled code section by heat per byte (H), one function name
    each (the one at the section's start, suffixes dropped). extra_pins: pin names the profile build lacks, kept as P."""
    at = {}
    for a, size, nm in funcs:
        at.setdefault(a & ~1, base(nm))     # Thumb functions carry bit 0
    lines = ["# Zero-wait hot list, read by tools/zw_place.py at link time (docs/dev/HANDOFF.md, zero-wait placement).",
             "# " + head, "# kind (P pin, H sampled) heat (window-speed samples) bytes function"]
    done = set()
    order = sorted(pins, key=lambda i: sections[i][1]) + sorted(
        (i for i in h if i not in pins and sections[i][0].startswith(".text") and not DENY.search(sections[i][0])),
        key=lambda i: (-h[i] / sections[i][2], sections[i][0]))
    for i in order:
        s = sections[i]
        nm = at.get(s[1])
        if nm is None or (nm, i in pins) in done or PROFILER.match(nm):
            continue
        done.add((nm, i in pins))
        lines.append("%s %.1f %d %s" % ("P" if i in pins else "H", h.get(i, 0.0), s[2], nm))
    lines += ["P 0.0 0 %s" % n for n in sorted(extra_pins)]
    pathlib.Path(out).write_text("\n".join(lines) + "\n")
    return len(lines) - 3


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("cmd", choices=("rank", "ld", "check", "list"))
    ap.add_argument("--log", required=True)
    ap.add_argument("--map", required=True, help="the map of the K2_PCPROF=2 build that ran")
    ap.add_argument("--elf", required=True)
    ap.add_argument("--phases")
    ap.add_argument("--end", type=lambda s: int(s, 0), default=0x08020000, help="the planned window's end (128 KB: 0x08020000)")
    ap.add_argument("--b1", type=float, default=1.0, help="measured slowdown of bank 1 past the window (selftest ws_b1/ws_fast)")
    ap.add_argument("--b2", type=float, default=1.0, help="measured slowdown of bank 2 (ws_slow/ws_fast)")
    ap.add_argument("--factor", type=float, default=0, help="slowdown applied to demoted code in the prediction (default --b1)")
    ap.add_argument("--top", type=int, default=40)
    ap.add_argument("--json")
    ap.add_argument("--link", default="link.ld")
    ap.add_argument("--out")
    ap.add_argument("--bmap", help="check: the map of the zw_plan link")
    ap.add_argument("--cg", help="the build's LTO call-graph directory (default: <map dir>/cg)")
    ap.add_argument("--force", help="regex of section names always kept (deadline code the sampler cannot rank)")
    ap.add_argument("--keep-pins", help="list: an earlier tools/zw_hot.txt whose P entries stay pins")
    ap.add_argument("--data", choices=("all", "small", "none"), default="all", help="the hot block's data to keep (small: no fonts)")
    a = ap.parse_args(argv)
    phases = json.loads(pathlib.Path(a.phases).read_text()) if a.phases else None
    sections = sorted(set(parse_map(pathlib.Path(a.map).read_text(errors="replace"))), key=lambda s: (s[1], s[0]))
    syms = nm_symbols(a.elf)
    hot_start = next(addr for addr, n in syms if n == "__hot_start") if any(n == "__hot_start" for _, n in syms) else 0x08004434
    idle = wfi_addresses(a.elf)
    by_phase = samples(a.log, phases)
    every = [x for v in by_phase.values() for x in v]
    h, n, idle_n, outside = heat(sections, every, a.b1, a.b2, idle)
    hot_end = next((addr for addr, nm in syms if nm == "__hot_end"), WINDOW_END)
    nm_text = subprocess.run(["nm", "-S", "-n", a.elf], capture_output=True, text=True, check=True).stdout
    tier0 = tier0_sections(sections, nm_text, a.cg or str(pathlib.Path(a.map).parent / "cg"))
    must = must_sections(sections, hot_start, hot_end, a.data, tier0)
    if a.force:
        forced = re.compile(a.force)
        must |= {i for i, s in enumerate(sections) if forced.search(s[0])}
    kept, used = plan(sections, h, a.end - hot_start, must)
    factor = a.factor or a.b1

    if a.cmd == "list":
        funcs, _ = parse_nm(nm_text)
        pins = set()
        if a.force:
            forced = re.compile(a.force)
            pins |= {i for i, s in enumerate(sections) if forced.search(s[0])}
        extra = set()
        if a.keep_pins:
            keep = {base(n) for k, _, _, n in read_list(pathlib.Path(a.keep_pins).read_text()) if k == "P"}
            of = section_index(sections)
            pins |= {i for addr, _, nm in funcs if base(nm) in keep for i in [of(addr)] if i is not None}
            extra = keep - {base(nm) for addr, _, nm in funcs if of(addr) is not None}
            for n in sorted(extra):
                print("warning: pin %s is not in the profile build: kept as a pin" % n, file=sys.stderr)
        head = "from %s (%d samples, --b1 %.2f)" % (pathlib.Path(a.log).parent.parent.name or a.log, len(every), a.b1)
        n_lines = write_list(sections, h, funcs, pins, a.out, head, extra)
        print("wrote %s: %d entries (%d pin sections)" % (a.out, n_lines, len(pins)))
        return 0

    if a.cmd == "check":
        bsecs = parse_map(pathlib.Path(a.bmap).read_text(errors="replace"))
        hot_names = {sections[i][0] for i in h}
        bad = [(s[0], hex(s[1]), s[2]) for s in bsecs if s[0] in hot_names and a.end <= s[1] < WINDOW_END]
        kept_names = {sections[i][0] for i in kept}
        out_kept = [(s[0], hex(s[1])) for s in bsecs if s[0] in kept_names and s[1] >= a.end and s[2]]
        out_kept += [(n, "absent from the link") for n in sorted(kept_names - {s[0] for s in bsecs})]
        print("sampled sections inside the padded zone [0x%08X, 0x%08X): %d" % (a.end, WINDOW_END, len(bad)))
        for b in bad[:20]:
            print("   ", *b)
        print("kept sections linked past the planned end: %d" % len(out_kept))
        for b in out_kept[:20]:
            print("   ", *b)
        return 1 if bad or out_kept else 0

    if a.cmd == "ld":
        text = emit_ld(pathlib.Path(a.link).read_text(), sections, kept, h, a.end, WINDOW_END)
        pathlib.Path(a.out).write_text(text)
        print("wrote %s: %d kept sections, %d B of %d B" % (a.out, len(kept), used, a.end - hot_start))
        return 0

    total = len(every)
    print("samples %d: idle (wfi) %d (%.1f %%), outside .text %d; window budget %d B from 0x%08X, kept %d B in %d sections"
          % (total, idle_n, 100.0 * idle_n / max(total, 1), outside, a.end - hot_start, hot_start, used, len(kept)))
    data_now = [s for s in sections if hot_start <= s[1] < hot_end and not s[0].startswith(".text")]
    print("hot block data today: %d B (fonts and glyphs %d B); tier-0 code kept by the call graph: %d B in %d sections"
          % (sum(s[2] for s in data_now), sum(s[2] for s in data_now if FONTS.search(s[0])), sum(sections[i][2] for i in tier0), len(tier0)))
    busy = sum(h.values()) or 1.0
    in_window_now = sum(s[2] for s in sections if hot_start <= s[1] < WINDOW_END)
    print("today's window holds %d B of sections; the hottest %d B hold this share of the busy (non-idle) heat:" % (in_window_now, used))
    print("   kept %.1f %%" % (100.0 * sum(h[i] for i in kept) / busy))
    print("-- sections by heat per byte (heat = samples at window speed)")
    order = sorted(h, key=lambda i: -h[i] / sections[i][2])
    keep = set(kept)
    cum = 0
    rows = []
    for rank_i, i in enumerate(order):
        s = sections[i]
        cum += s[2]
        row = {"section": s[0], "addr": s[1], "size": s[2], "samples": n[i], "heat": round(h[i], 2), "kept": i in keep,
               "cum": cum, "symbol": name_of(syms, s[1])}
        rows.append(row)
        if rank_i < a.top:
            print("   %6.1f %5d %6d B %7d %s %s" % (row["heat"], n[i], s[2], cum, "K" if i in keep else "-", row["symbol"][:90]))
    pred = predict(by_phase, sections, kept, a.b1, a.b2, idle, factor)
    print("-- predicted per phase (demoted code x %.2f)" % factor)
    for name, p in sorted(pred.items()):
        print("   %-12s samples %6d idle %5.1f %%  demoted heat %7.1f  added %+.2f %% of wall time" % (name, p["samples"], p["idle_pct"],
                                                                                                   p["demoted_heat"], p["added_pct"]))
    if a.json:
        pathlib.Path(a.json).write_text(json.dumps({"rows": rows, "predict": pred, "kept_bytes": used, "idle": idle_n,
                                                    "samples": total}, indent=1))
    return 0


if __name__ == "__main__":
    sys.exit(main())
