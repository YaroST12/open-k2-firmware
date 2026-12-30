#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""The two gates. Both fail fast with a clear message.

  make gate-quick   once per batch of finished branches, before main, a flash or a push: everything that protects the device
                    and the wire
  make gate         about once per version bump: the same steps, plus the ones of FULL_ONLY (sanitizers, the selftest and
                    K2_WEBUSB=0 images), and the wide sweeps and full render matrices, which only the quick gate narrows
                    (K2_TEST_QUICK=1 in the tests' environment; docs/dev/TESTING.md, "The two gates")

  1 build   docker build as the host uid, -Werror on our sources only
  2 invariants  section addresses and the four unmangled symbols the bootloader needs
  3 stack   link layout + worst call depth (tools/stack_depth.py: main loop incl. the deepest page path, nested
            ISRs across the priority tiers read from the source, the [FAULT] handler on top of them) must fit the
            PSP / MSP stacks with margin; fails on a priority write it cannot map or a handler with no tier
  4 map     no malloc / operator new / __cxa_ / 64-bit divmod linked
  5 hot     the hot block (the pins of tools/zw_hot.txt, the tier-0 closure and the hot tables, link.ld
            __hot_start..__hot_end) ends inside the zero-wait flash window (below 0x08040000); prints its size and
            headroom; fails on a lambda of a hot-block function that landed past the window; SKIPPED with
            K2_HOT_BLOCK=0. Also prints, as info only, the fill and what the hot list still covers: names matched,
            listed bytes kept in the window and the share of the profile's samples they hold (drift since the profile)
  6 boot    the image boots in a CPU emulator (tools/boot_emu.py): reset vector to the main loop and usb::init(), then a
            random key walk; fails on a CPU exception, an access outside the memory map or a reset. The host tests never run
            the ARM image, so a mistake only it has (an elided initialiser, an #ifdef __arm__ path) shows here
  7 ids     remote command ids unique across remote_proto.hpp, k2_remote.py, k2proto.js
  8 strings no plain text literal in src/ or include/k2/ outside K2_P(...), a `// k2-plain: <reason>` mark or
            tools/check_strings_allow.txt (tools/check_strings.py)
  9 links   no dead path or heading in a doc link (tools/check_doc_links.py)
 10 quirks  every row of the pattern and conflict tables in docs/features/CHARGER_QUIRKS.md has a Guard cell; each cited
            host test is defined in its file and reached from that test binary's main(); every test_* function of a C/C++
            test is reached from its main() in the default host pass, or tools/check_quirk_guards_allow.txt names the flag
            pass that runs it (tools/check_quirk_guards.py)
 11 tests   make test-host (the C++ suites, then Python), and make node-tests (the web tests), alone after every other step
 12 sanitizers  (not on gate-quick) tools/static_check.sh sanitize: every host test under ASan + UBSan in the builder image with
            clang (extras: float casts, local bounds, sign change), on hard-gate with g++ too; any report from our code or any
            failed test fails; incremental in build/san-clang and build/san-gcc. The clang pass is built with K2_OPPO_PROBE=1,
            the g++ pass with K2_SPECROWS=1 (FLAG_PASSES)
 13 size    "image free N B" (0x080CB000 minus the image end): a WARNING under 4096 B, a failure under 512 B; deltas against
            the branch's last passing gate (runs/size-track/last-gate-<branch>.txt in the main checkout: a WARNING when text
            grew more than 1024 B) and HEAD~1's size_track snapshot; tools/size_baseline.txt reported as the release
            reference. A passing gate rewrites last-gate-<branch>.txt; the full one also snapshots its build (size_track.py snap)
    perf    the on-device `selftest` (3 runs, per-check minimum cycles) against tools/perf_baseline.json, on the build
            that is ON the K2 now (the gate runs before a flash and never flashes): fails on a FAIL line, a zw 1 -> 0,
            or a check slower than baseline + tolerance; SKIPPED (never failed, repeated after "GATE PASSED") when no
            K2 answers, the K2 runs another build than the one just built, the baseline is unseeded, or the image has no
            selftest (the shipping image; flash build-selftest/open_k2.k2 from the selftest step for it).
            `make perf-check` (`gate.py --perf-only`) runs just this step after a flash; `make perf-baseline`
            (`gate.py --perf-baseline`) re-takes the baseline (5 runs); see tools/perf_gate.py, docs/dev/MATH_SELFTEST.md
 14 selftest the K2_SELFTEST=1 image (the perf gate's, docs/dev/MATH_SELFTEST.md) in build-selftest/, its zero-wait fill
            copied from build/ (tools/zw_place.py --match): -Werror build, layout invariants, stack, map, hot block; fails
            when a function out of line in both images sits on another side of 0x08040000 than in build/ (the
            measured ones are counted apart), or under 512 B free
            (a WARNING under 4096 B). Not on gate-quick or --ci. `make gate K2_SELFTEST=1` is the same gate
 15 nowebusb the K2_WEBUSB=0 variant in build-nowebusb/: -Werror build and layout invariants; on make gate and
            hard-gate (not gate-quick), incremental after the first run

  Each only when its own flag is given (`make K2_NET=1 gate`, `make K2_SPECROWS=1 gate`, or the env); the flag then
  reaches only its variant step, the steps above still check the default image:
 15 net     the K2_NET=1 variant (off by default) in build-net/: -Werror build, layout invariants, stack budget, map
 16 specrows the K2_PDSPEC=1 K2_SPECROWS=1 variant (off by default: the per-transition list does not fit the shipping
            image) in build-specrows/: the same checks
 17 lab     the K2_LAB=1 variant (the CDC command shell and the protocol lab, off by default) in build-lab/: the same checks;
            also on every --hard run, so the lab path cannot rot
 18 twinimport the K2_TWIN_IMPORT=1 variant (made-up twin import for the lab rig, off by default: about 570 B) in
            build-twinimport/: the same checks; also on every --hard run

  --static  (opt-in, appended as the last step) tools/static_check.sh all: clang-tidy, ARM g++ -fanalyzer and
            cppcheck, counts printed (report only, never a failure)

  --ci      (the GitHub runner, .github/actions/build-firmware) only the image steps: build, invariants, stack, map,
            hot, boot, size (image free and the release reference; no last-gate or snapshot files). No host tests: the
            coordinator runs the quick gate before every push

The printed `== gate i/N` lines count the steps that run (N = 16 on make gate, 13 on make gate-quick), not the numbers above.

The steps run in lanes at the same time (LANES): build and the checks of build/; the text checks; the tests; the sanitizers;
and, once the build is done, the variant builds one after another. The web tests, perf and --static run alone at the end. Each step's output
is one block, printed when the step ends, so the numbers come out of order. The first failure stops every other lane. Every
lane builds with K2_J jobs, so the default K2_J=4 already fills a 16-thread machine.

`python3 tools/gate.py --update-baseline` rewrites the baseline from the current build."""
import io
import json
import os
import re
import signal
import subprocess
import sys
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import perf_gate  # noqa: E402
import zw_place  # noqa: E402
from stack_depth import EXC_FRAME, MAIN_ROOT, Graph, analyze, check_tiers, ci_files, load_text, source_tiers  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
IMAGE = "open-k2-builder:latest"
ELF = "build/open_k2.elf"
BASELINE = ROOT / "tools/size_baseline.txt"
RAM_TOP = 0x20018000          # 96 KB mapped (never touch SRAM above it)
MIN_STACK_BYTES = 8192        # coarse floor: .bss end to RAM top (guard + PSP + MSP); the depth check below is the real one
STACK_MARGIN = 1024           # PSP bytes left over after the worst main-loop path plus one exception frame
MSP_MARGIN = 64               # MSP bytes left over after the nested ISRs plus a fault taken inside them

REQUIRED_SECTIONS = {".isr_vector": 0x08003800, ".meta_version": 0x08004000, ".meta_model": 0x08004010,
                     ".meta_commit": 0x08004400, ".text": 0x08004404}
REQUIRED_SYMBOLS = ("Reset_Handler", "USB_LP_CAN1_RX0_IRQHandler", "g_pfnVectors", "k2_model_signature")
BOOT_RAM_END = 0x20000660     # the bootloader runs on every reset and zeroes its RAM below this (its stack top): no .noinit there
FORBIDDEN_MAP = (("malloc", re.compile(r"(?<![A-Za-z0-9_])malloc\b|_malloc_r\b|a-mallocr")), ("operator new", re.compile(r"_Zn[aw][jm]|operator new")),
                 ("__cxa_", re.compile(r"__cxa_")),
                 ("_udivmoddi4", re.compile(r"\b_?_udivmoddi4\b")),
                 ("__aeabi_ldivmod", re.compile(r"\b__aeabi_ldivmod\b|_aeabi_ldivmod\.o")),
                 ("__aeabi_uldivmod", re.compile(r"\b__aeabi_uldivmod\b|_aeabi_uldivmod\.o")))


class GateError(Exception):
    pass


# ---- pure checks (unit-tested in tests/test_gate.py) -------------------------------------------

def check_invariants(objdump_h, nm):
    errs, vma = [], {}
    for line in objdump_h.splitlines():
        f = line.split()
        if len(f) >= 4 and f[0].isdigit() and f[1].startswith("."):
            vma[f[1]] = int(f[3], 16)
    for name, addr in REQUIRED_SECTIONS.items():
        if name not in vma:
            errs.append(f"section {name} missing (must be at 0x{addr:08X})")
        elif vma[name] != addr:
            errs.append(f"section {name} at 0x{vma[name]:08X}, must be 0x{addr:08X}")
    symbols = {line.split()[-1] for line in nm.splitlines() if line.split()}
    for s in REQUIRED_SYMBOLS:
        if s not in symbols:
            errs.append(f"symbol {s} missing or mangled")
    noinit = parse_symbols(nm).get("_snoinit")
    if noinit is None:
        errs.append("symbol _snoinit missing (link.ld .noinit)")
    elif noinit < BOOT_RAM_END:
        errs.append(f".noinit starts at 0x{noinit:08X}, inside the RAM the bootloader zeroes at every reset "
                    f"(below 0x{BOOT_RAM_END:08X}): nothing in it survives a reset")
    return errs


def parse_symbols(nm):
    """{name: address} from `nm` output (symbols without an address are skipped)."""
    out = {}
    for line in nm.splitlines():
        f = line.split()
        if len(f) == 3:
            try:
                out[f[2]] = int(f[0], 16)
            except ValueError:
                pass
    return out


STACK_SYMBOLS = ("_ebss", "_sguard", "_eguard", "_psp_top", "_estack")


def static_end(sym):
    """End of the static RAM: .noinit sits above .bss when the layout has it."""
    return max(sym["_ebss"], sym.get("_enoinit", 0))


def check_stack(sym, main_depth, isr_depth, fault_depth):
    """The stack budget, from the link layout (`nm` symbols) and the worst call depths of
    tools/stack_depth.py (main_depth: main loop incl. the deepest page path, without the exception frame;
    isr_depth: the nested ISRs incl. their frames; fault_depth: the [FAULT] handler, without its frame).

    Layout: .bss | .noinit (_enoinit, when present) | MPU guard (_sguard.._eguard, no-access) | PSP stack (_eguard.._psp_top, thread mode) |
    MSP stack (_psp_top.._estack, exceptions and the fault handler). Errors:
      - the layout symbols are missing, the guard is not a valid MPU region, the pieces are out of order
      - fewer than MIN_STACK_BYTES between the end of .bss and the top of RAM (coarse floor)
      - PSP stack < main_depth + exception frame + STACK_MARGIN
      - MSP stack < isr_depth + exception frame + fault_depth + MSP_MARGIN: a fault taken inside the nested
        handlers stacks its frame and runs the [FAULT] handler on top of them (the handler does not reset MSP)"""
    missing = [s for s in STACK_SYMBOLS if s not in sym]
    if missing:
        return [f"stack layout symbols missing from the link: {', '.join(missing)}"]
    errs = []
    guard = sym["_eguard"] - sym["_sguard"]
    if guard < 32 or guard & (guard - 1) or sym["_sguard"] % guard:
        errs.append(f"stack guard 0x{sym['_sguard']:08X}..0x{sym['_eguard']:08X} is not a power-of-two sized, "
                    f"size-aligned MPU region (>= 32 B)")
    end = static_end(sym)
    if not sym["_ebss"] <= end <= sym["_sguard"] < sym["_eguard"] <= sym["_psp_top"] <= sym["_estack"]:
        errs.append("stack layout out of order, need _ebss <= _enoinit <= _sguard < _eguard <= _psp_top <= _estack")
        return errs
    if sym["_estack"] != RAM_TOP:
        errs.append(f"_estack 0x{sym['_estack']:08X} is not the top of the mapped RAM 0x{RAM_TOP:08X}")
    total = RAM_TOP - end
    if total < MIN_STACK_BYTES:
        errs.append(f"only {total} bytes between .bss/.noinit and the top of RAM, need {MIN_STACK_BYTES}: "
                    f"shrink .bss (nm --size-sort build/open_k2.elf)")
    psp, msp = sym["_psp_top"] - sym["_eguard"], sym["_estack"] - sym["_psp_top"]
    need = main_depth + EXC_FRAME + STACK_MARGIN
    if psp < need:
        errs.append(f"PSP stack {psp} B < worst main-loop depth {main_depth} + exception frame {EXC_FRAME} + "
                    f"margin {STACK_MARGIN} = {need} B (short by {need - psp}): shrink the frames on the path "
                    f"printed by `python3 tools/stack_depth.py`, or .bss")
    need = isr_depth + EXC_FRAME + fault_depth + MSP_MARGIN
    if msp < need:
        errs.append(f"MSP stack {msp} B < nested ISR {isr_depth} + fault frame {EXC_FRAME} + [FAULT] handler "
                    f"{fault_depth} + margin {MSP_MARGIN} = {need} B (short by {need - msp}): grow _msp_size in link.ld "
                    f"or shrink the handler path")
    return errs


def check_map(text):
    head = text.split("Discarded input sections", 1)
    live = head[0] + (head[1].split("Linker script and memory map", 1)[1] if len(head) > 1
                      and "Linker script and memory map" in head[1] else "")
    return [f"map links {label}: {m.group(0)!r}" for label, rx in FORBIDDEN_MAP
            for m in [rx.search(live)] if m]


def parse_size(text):
    for line in text.splitlines():
        f = line.split()
        if len(f) >= 3 and all(x.isdigit() for x in f[:3]):
            return {"text": int(f[0]), "data": int(f[1]), "bss": int(f[2])}
    raise GateError("cannot parse arm-none-eabi-size output")


FAST_FLASH_END = 0x08040000   # the AT32F403A flash is zero-wait only below this (first 256 KB)


def check_hot(nm_text):
    """The hot block (link.ld `__hot_start`..`__hot_end`: the P-listed code and K2_HOT_DATA tables, include/k2/core/hot.h)
    must end inside the zero-wait flash window. Returns (info lines, errors) from `nm` output."""
    sym = {}
    for line in nm_text.splitlines():
        f = line.split()
        if len(f) == 3 and f[2] in ("__hot_start", "__hot_end", "__hot_fill_start", "__hot_fill_end", "_etext"):
            sym[f[2]] = int(f[0], 16)
    if "__hot_start" not in sym or "__hot_end" not in sym:
        return [], ["__hot_start / __hot_end missing from the ELF (link.ld hot block)"]
    size, room = sym["__hot_end"] - sym["__hot_start"], FAST_FLASH_END - sym["__hot_end"]
    info = [f"  hot block {size} B (0x{sym['__hot_start']:08x}..0x{sym['__hot_end']:08x}), "
            f"{room} B left in the zero-wait window (ends 0x{FAST_FLASH_END:08x})"]
    errs = [f"hot block ends at 0x{sym['__hot_end']:08x}, past the zero-wait flash window "
            f"(0x{FAST_FLASH_END:08x}): trim the P lines, mark cold paths K2_COLD"] if room < 0 else []
    info += fill_info(sym)
    slow = slow_hot_lambdas(nm_text, sym["__hot_start"], sym["__hot_end"])
    if slow:
        errs.append(f"{len(slow)} lambdas of hot-block functions lie past 0x{FAST_FLASH_END:08x} (tools/zw_place.py "
                    "pins the lambdas of every pin; check its name match):\n    "
                    + "\n    ".join(f"0x{a:08x} {n}" for a, n in slow))
    return info, errs


def fill_info(sym):
    """Info lines on the zero-wait fill (link.ld __hot_fill_start..__hot_fill_end, the hot list's sampled code): how much
    of the window after the hot block holds ranked code. Never an error: a short fill only warns."""
    start, end = sym.get("__hot_fill_start"), sym.get("__hot_fill_end")
    if start is None or end is None:
        return ["  WARNING (info only): no zero-wait fill in this image (link.ld __hot_fill_start / __hot_fill_end)"]
    window = FAST_FLASH_END - sym["__hot_start"]
    fill = max(0, min(end, FAST_FLASH_END) - start)
    free = max(0, FAST_FLASH_END - sym.get("_etext", FAST_FLASH_END))
    other = max(0, FAST_FLASH_END - max(end, start) - free)
    placed = sym["__hot_end"] - sym["__hot_start"] + fill
    lines = [f"  zero-wait fill {fill} B ({max(0, end - FAST_FLASH_END)} B more past the window); hot block + fill "
             f"{100 * placed / window:.1f} % of the {window} B window, unranked {other} B, free {free} B"]
    if other or free:
        lines.append(f"  WARNING (info only): {other + free} B of the zero-wait window hold no hot or ranked code")
    return lines


COLD_PART = re.compile(r"\.cold(\.\d+)?$")   # GCC's out-of-line cold part of a function (foo.cold): never placed, never judged


def list_functions(nm_sized):
    """{name without clone suffixes: [(address without the Thumb bit, size)]} of the code symbols in "nm -S" output, the
    cold parts of split functions left out."""
    funcs = {}
    for line in nm_sized.splitlines():
        f = line.split()
        if len(f) == 4 and f[2] in "tTwW" and not COLD_PART.search(f[3]):
            funcs.setdefault(f[3].split(".")[0], []).append((int(f[0], 16) & ~1, int(f[1], 16)))
    return funcs


def list_errors(nm_sized, list_text, limit=12):
    """(errors, info lines): the profile placement rules (tools/zw_hot.txt, docs/dev/HANDOFF.md item 9), fatal:
      - a P entry (pin, deadline code) must lie inside the hot block (__hot_start..__hot_end);
      - an H entry (sampled code, heat > 0) must lie below the window end, 0x08040000: the window is full when one does not,
        and the message names the coldest ones past it.
      - a P entry must match a function: a rename (a namespace or a signature change) drops the pin without a word.
    An H name that matches no function is the list's staleness (list_coverage reports it). Unlisted code past the window is
    not an error; its biggest members are listed as info (the profile has no samples there)."""
    funcs = list_functions(nm_sized)
    sym = {}
    for line in nm_sized.splitlines():
        f = line.split()
        if len(f) == 3 and f[2] in ("__hot_start", "__hot_end"):
            sym[f[2]] = int(f[0], 16)
    entries = [f.split() for f in list_text.splitlines() if f.split("#", 1)[0].split()[:1] in (["P"], ["H"])]
    pins_out, past, pins_gone = [], [], []
    listed = set()
    for kind, heat, size, name in (e[:4] for e in entries):
        listed.add(name.split(".")[0])
        if zw_place.DENY.match(name):   # never placed by design (systick::delay_*: a busy loop timed against flash speed)
            continue
        hits = funcs.get(name.split(".")[0], [])
        if kind == "P" and not hits:
            pins_gone.append(name)
        for a, s in hits:
            if kind == "P" and not (sym.get("__hot_start", 0) <= a and a + s <= sym.get("__hot_end", 0)):
                pins_out.append((float(heat), a, s, name))
            elif kind == "H" and a + s > FAST_FLASH_END:
                past.append((float(heat), a, s, name))
    errs = []
    if pins_gone:
        errs.append(f"{len(pins_gone)} P-listed (pinned) names match no function: renamed, inlined or removed; fix the line in "
                    "tools/zw_hot.txt:\n    " + "\n    ".join(pins_gone[:limit]))
    if pins_out:
        errs.append(f"{len(pins_out)} P-listed (pinned) functions lie outside the hot block 0x{sym.get('__hot_start', 0):08x}.."
                    f"0x{sym.get('__hot_end', 0):08x}:\n    " + "\n    ".join(
                        f"0x{a:08x} {s} B heat {h:g} {n}" for h, a, s, n in sorted(pins_out, reverse=True)[:limit]))
    if past:
        short = sum(s for _, _, s, _ in past)
        errs.append(f"{len(past)} H-listed functions with profile heat lie past the zero-wait window end "
                    f"0x{FAST_FLASH_END:08x}, {short} B: the window is full (trim the hot block, mark cold paths K2_COLD, or "
                    "drop the coldest H lines):\n    " + "\n    ".join(
                        f"0x{a:08x} {s} B heat {h:g} {n}" for h, a, s, n in sorted(past)[:limit]))
    unlisted = sorted(((s, n) for n, v in funcs.items() if n.startswith("_ZN2k2") and n not in listed
                       for a, s in v if a >= FAST_FLASH_END), reverse=True)
    info = []
    if unlisted:
        info.append(f"  {len(unlisted)} k2 functions ({sum(s for s, _ in unlisted)} B) are not in the profile and run past the "
                    f"window; largest: " + ", ".join(f"{n.split('.')[0][:48]} {s} B" for s, n in unlisted[:4]))
    return errs, info


def list_coverage(nm_sized, list_text):
    """Info lines: what tools/zw_hot.txt still covers in this image. `nm_sized` is "nm -S" output. An entry matches every
    function of its name with clone/LTO suffixes dropped; it counts as kept when one of them lies below the window end."""
    funcs = list_functions(nm_sized)
    entries = [f.split() for f in list_text.splitlines() if f.split("#", 1)[0].split()[:1] in (["P"], ["H"])]
    total = sum(float(e[1]) for e in entries) or 1.0
    kept_heat = kept_b = past_b = 0.0
    missing = pins_out = 0
    missing_heat = 0.0
    for kind, heat, _, name in (e[:4] for e in entries):
        hits = funcs.get(name.split(".")[0], [])
        if not hits:
            missing += 1
            missing_heat += float(heat)
            continue
        inside = [s for a, s in hits if a < FAST_FLASH_END]
        kept_b += sum(inside)
        past_b += sum(s for a, s in hits if a >= FAST_FLASH_END)
        if inside:
            kept_heat += float(heat)
        elif kind == "P":
            pins_out += 1
    lines = [f"  hot list {len(entries)} names, {len(entries) - missing} matched; {int(kept_b)} B kept in the window, "
             f"{int(past_b)} B past it; {100 * kept_heat / total:.1f} % of the profile's samples in the window"]
    if missing:
        lines.append(f"  WARNING (info only): {missing} hot-list names match nothing ({100 * missing_heat / total:.1f} % of "
                     "the samples): renamed or removed since the profile (refresh: docs/dev/HANDOFF.md)")
    if pins_out:
        lines.append(f"  WARNING (info only): {pins_out} pins lie past the window")
    return lines


def selftest_measured(edges):
    """Names (clone suffixes dropped) of the production functions the selftest's checks reach: the call-graph closure of
    k2::selftest check_* (`edges` from stack_depth.load_text), the selftest's own code left out."""
    seen = {n for n in edges if "selftest" in n and "check_" in n}
    todo = list(seen)
    while todo:
        for t in edges.get(todo.pop(), ()):
            if t not in seen:
                seen.add(t)
                todo.append(t)
    return {n.split(".")[0] for n in seen if "selftest" not in n}


def selftest_evicted(st_nm, map_text, disasm, edges):
    """(names, errors): the functions tools/zw_place.py --match moved past the window to make room for the check bodies
    (__st_evict_start..__st_evict_end). Errors: one that a check reaches (call graph or disassembly) would be timed there."""
    funcs, syms = zw_place.parse_nm(st_nm)
    lo, hi = syms.get("__st_evict_start"), syms.get("__st_evict_end")
    if lo is None or hi is None:
        return set(), []
    sections = sorted(set(zw_place.parse_map(map_text)), key=lambda s: (s[1], s[0]))
    at = {}
    for a, _, n in funcs:
        at.setdefault(a, n)
        at.setdefault(a & ~1, n)
    refs = zw_place.code_refs(disasm, at)   # code is reached at its start only
    reached = [sections[i][1:3] for i in zw_place.pin_closure(refs, sections, funcs, None)]
    measured = selftest_measured(edges)
    moved = {n.split(".")[0]: a & ~1 for a, _, n in funcs if lo <= a & ~1 < hi}
    errs = [f"{n}: moved past the window for the check bodies, but a check reaches it" for n, a in sorted(moved.items())
            if n in measured or any(s <= a < s + size for s, size in reached)]
    return set(moved), errs


def check_selftest_placement(ship_nm, st_nm, measured, moved=frozenset()):
    """(info lines, errors): the K2_SELFTEST=1 image measures the shipping image's placement, so each measured function
    that is out of line in both images lies on the same side of the zero-wait window end (its start and its end) in
    both. "nm -S" output of each; `measured` from selftest_measured, or None for every function (the gate's choice: a check
    that calls through a pointer, as qr_encode does, leaves no call edge). A function out of line only in the selftest
    image (the shipping image inlines it) is counted as info: it has no shipping place to keep. `moved` (selftest_evicted)
    is left out: no check runs that code."""
    def sides(text):
        out = {}
        for line in text.splitlines():
            f = line.split()
            if len(f) == 4 and f[2] in "tTwW" and (f[3].split(".")[0] in measured if measured is not None
                                                   else "selftest" not in f[3]):
                a, s = int(f[0], 16) & ~1, int(f[1], 16)
                inside, ends = a < FAST_FLASH_END, a + s <= FAST_FLASH_END
                out.setdefault(f[3].split(".")[0], []).append((inside, ends, a if inside and not ends else 0))
        return {n: sorted(set(v)) for n, v in out.items()}   # copies of one name (strpack, CSWTCH) may differ in count
    ship, st = sides(ship_nm), sides(st_nm)
    both = sorted((set(ship) & set(st)) - set(moved))
    def side(x):
        return {(True, True): "zero-wait", (False, False): "wait-state"}.get(x[:2], f"across the window end at 0x{x[2]:08x}")
    errs = [f"{n}: {', '.join(side(x) for x in ship[n])} in the shipping image, {', '.join(side(x) for x in st[n])} "
            "in the selftest image" for n in both if ship[n] != st[n]]
    only = len(set(st) - set(ship))
    what = "measured functions" if measured is not None else "functions"
    info = [f"  selftest placement: {len(both)} {what} out of line in both images, {len(errs)} on another "
            f"side of 0x{FAST_FLASH_END:08x}; {only} out of line only in the selftest image (inlined in shipping)"]
    return info, errs


def elf_funcs(readelf_s):
    """({address: name}, {name: size}) of the FUNC symbols in "readelf -sW" output (the Thumb bit cleared). Data objects in
    .text (constant tables, literal strings) are left out: a check may read them, they are no entry point."""
    at, size = {}, {}
    for line in readelf_s.splitlines():
        f = line.split()
        if len(f) >= 8 and f[3] == "FUNC" and f[6] != "UND":
            a = int(f[1], 16) & ~1
            at.setdefault(a, f[7])
            size[f[7]] = int(f[2], 0)
    return at, size


def selftest_entries(disasm, at):
    """{check name: [production functions]}: what each selftest check (check_* in k2::selftest) calls or names, from
    "objdump -d" of the selftest image: the targets of bl / b.w / b and the literal-pool words that start a function
    (a call through opaque() or a touch() leaves only the word), following the selftest's own helpers. `at` from
    elf_funcs."""
    refs, cur = {}, None
    head = re.compile(r"^([0-9a-f]{8}) <(.+)>:$")
    for line in disasm.splitlines():
        m = head.match(line)
        if m:
            cur = refs.setdefault(m.group(2), set())
            continue
        if cur is None:
            continue
        for t in re.findall(r"\b(?:bl|blx|b\.w|b)\s+([0-9a-f]+) <", line):
            if int(t, 16) in at:
                cur.add(at[int(t, 16)])
        for w in re.findall(r"\.word\s+0x([0-9a-f]{8})", line):
            if int(w, 16) & ~1 in at:
                cur.add(at[int(w, 16) & ~1])
    out = {}
    for root in refs:
        m = re.fullmatch(r"_ZN2k28selftest12_GLOBAL__N_1\d+check_(\w+)ERNS1_3OutE", root)
        if not m:
            continue
        seen, todo, prod = {root}, [root], set()
        while todo:
            for t in refs.get(todo.pop(), ()):
                if t not in seen:
                    seen.add(t)
                    if "selftest" in t:
                        todo.append(t)
                    else:
                        prod.add(t)
        out[m.group(1)] = sorted(prod)
    return out


def check_selftest_pins(disasm, st_nm, map_text, checks):
    """(info lines, errors): the deadline checks' cold closure (zw_place.pin_closure, recomputed from this image) lies in the
    pinned block, which starts on a zw_place.PIN_ALIGN boundary (docs/dev/MATH_SELFTEST.md, "Pinned cold closure").
    "objdump -d", "nm -S" and the map of the selftest image; `checks` the deadline check names."""
    funcs, syms = zw_place.parse_nm(st_nm)
    sections = sorted(set(zw_place.parse_map(map_text)), key=lambda s: (s[1], s[0]))
    at = {}
    for a, _, n in funcs:
        at.setdefault(a, n)
        at.setdefault(a & ~1, n)
    refs = zw_place.code_refs(disasm, at, zw_place.inside_of(funcs))
    cold = [i for i in zw_place.pin_closure(refs, sections, funcs, checks) if sections[i][1] >= FAST_FLASH_END]
    lo, hi = syms.get("__st_pin_start"), syms.get("__st_pin_end")
    if lo is None or hi is None:
        return [], ["no pinned block (__st_pin_start/__st_pin_end): tools/zw_place.py --dis/--classes did not run"] if cold else []
    errs = [] if lo % zw_place.PIN_ALIGN == 0 else [f"the pinned block starts at 0x{lo:08x}, not on a 0x{zw_place.PIN_ALIGN:x} "
                                                       "boundary"]
    out = [sections[i][0] for i in cold if not lo <= sections[i][1] < hi]
    errs += [f"{n}: past the window but outside the pinned block 0x{lo:08x}..0x{hi:08x}" for n in out]
    return [f"  selftest pinned cold closure ({', '.join(sorted(checks))}): {len(cold)} sections, {hi - lo} B at "
            f"0x{lo:08x}, {len(out)} outside it"], errs


def selftest_entry_faults(entries, st_size, ship_size):
    """{check name: [(function, why)]}: the entry points of selftest_entries that the shipping image does not have out of line
    under the same name (a clone, an inlined helper: the selftest image grew a copy of it for the check) or has at another
    size (the selftest image compiled it differently). Such a check would time code that does not ship. Sizes from
    elf_funcs."""
    faults = {}
    for check, names in sorted(entries.items()):
        for n in names:
            if n not in ship_size:
                faults.setdefault(check, []).append((n, "not out of line in the shipping image"))
            elif ship_size[n] != st_size.get(n):
                faults.setdefault(check, []).append((n, f"{ship_size[n]} B in the shipping image, {st_size.get(n)} B here"))
    return faults


def selftest_bodies(st_nm):
    """(in the window, past it): the selftest's check bodies (check_* in k2::selftest) by where they run, "nm -S" output.
    tools/zw_place.py --match puts what fits of them in the window slack, the least real work first."""
    hot, cold = [], []
    for line in st_nm.splitlines():
        f = line.split()
        m = re.fullmatch(r"_ZN2k28selftest12_GLOBAL__N_1\d+check_(\w+)ERNS1_3OutE", f[-1]) if len(f) == 4 else None
        if m and not m.group(1).startswith(("ws_", "rd_")):   # the canaries are placed by their own probe sections
            (hot if int(f[0], 16) + int(f[1], 16) <= FAST_FLASH_END else cold).append(m.group(1))
    return sorted(hot), sorted(cold)


ST_HELPERS = re.compile(r"_ZN2k28selftest12_GLOBAL__N_1\d(fnv_step|touch_at|timed)E.*")


def body_window_errors(ship_nm, st_nm, classes, check_of):
    """(info lines, errors): the selftest bodies of the deadline and hot checks, and the helpers in the timed part (fnv_step,
    touch_at, timed), must lie in the zero-wait window (tools/zw_place.py --match makes the room). A body past it reads its own
    wait states: tu_fifo 21442 or 51203 cycles for the same shipping code, by what else fitted (2026-12-23). Else: how many
    bytes the slack is short and what crowds them: the code and data only the selftest image holds in its hot block (canaries)
    and the other bodies placed in the slack. "nm -S" output of each image."""
    sized = {}
    for line in st_nm.splitlines():
        f = line.split()
        if len(f) == 4 and f[2] in "tTwW":
            sized[f[3]] = (int(f[0], 16) & ~1, int(f[1], 16))
    need = {}
    for name, (a, s) in sized.items():
        m = re.fullmatch(r"_ZN2k28selftest12_GLOBAL__N_1\d+check_(\w+)ERNS1_3OutE", name)
        if m and classes.get(check_of.get(m.group(1), m.group(1))) in ("deadline", "hot"):
            need[m.group(1)] = (a, s)
        elif h := ST_HELPERS.fullmatch(name):
            need[h.group(1)] = (a, s)
    out = {n: v for n, v in need.items() if v[0] + v[1] > FAST_FLASH_END}
    info = [f"  selftest bodies in the window: {', '.join(sorted(set(need) - set(out))) or 'none'}"]
    if not out:
        return info, []
    sym = {}
    for line in st_nm.splitlines():
        f = line.split()
        if len(f) == 3:
            sym[f[2]] = int(f[0], 16)
    ship = {l.split()[-1].split(".")[0] for l in ship_nm.splitlines() if len(l.split()) == 4}
    lo, hi = sym.get("__hot_start", 0), sym.get("__hot_end", 0)
    only = sorted(((s, n) for n, (a, s) in sized.items() if lo <= a < hi and n.split(".")[0] not in ship), reverse=True)
    crowd = sorted(((s, n.rsplit("check_", 1)[-1][:-len("ERNS1_3OutE")]) for n, (a, s) in sized.items()
                    if "check_" in n and n.endswith("ERNS1_3OutE") and a + s <= FAST_FLASH_END
                    and n.rsplit("check_", 1)[-1][:-len("ERNS1_3OutE")] not in need), reverse=True)
    short = sum(s for _, s in out.values())
    free = max(0, sym.get("__zw_match_end", 0) and min((a for a, _ in sized.values() if a >= sym["__zw_match_end"]),
                                                      default=sym["__zw_match_end"]) - sym["__zw_match_end"])
    errs = [f"selftest bodies past the zero-wait window: {', '.join(f'{n} {s} B' for n, (a, s) in sorted(out.items()))} "
            f"({short} B; {free} B of slack free). Crowding the slack: " +
            (", ".join(f"{n} {s} B" for s, n in only[:6]) or "no selftest-only hot-block code") +
            "; bodies in it: " + (", ".join(f"{n} {s} B" for s, n in crowd[:6]) or "none")]
    return info, errs


def body_alignment_errors(st_nm, classes, check_of, align=32):
    """Errors: a deadline or hot check body that lies in the zero-wait window must start on an `align` boundary
    (tools/zw_place.py BODY_ALIGN): its fetch-line phase moved the 1 % deadline checks by 2 % when unrelated code shifted it."""
    errs = []
    for line in st_nm.splitlines():
        f = line.split()
        if len(f) != 4 or f[2] not in "tTwW":
            continue
        m = re.fullmatch(r"_ZN2k28selftest12_GLOBAL__N_1\d+check_(\w+)ERNS1_3OutE", f[3])
        a = int(f[0], 16) & ~1
        if m and classes.get(check_of.get(m.group(1), m.group(1))) in ("deadline", "hot") and a + int(f[1], 16) <= FAST_FLASH_END and a % align:
            errs.append(f"selftest body {m.group(1)} in the zero-wait window starts at 0x{a:08x}, not on a {align} B boundary")
    return errs


def selftest_slow_checks(edges, selftest_src, ship_nm, st_nm):
    """{check name: [functions]}: per selftest check (kCases in src/core/math_selftest.cpp), the functions it reaches that
    the shipping image has no out-of-line copy of (it inlines them) and whose selftest copy runs past the zero-wait window,
    so the check reads slower than that code runs in shipping. tools/zw_place.py --match puts the listed (H) ones in the
    window slack first; these are what did not fit or are not listed. "nm -S" output of each image."""
    def placed(text):
        out = {}
        for line in text.splitlines():
            f = line.split()
            if len(f) == 4 and f[2] in "tTwW":
                out.setdefault(f[3].split(".")[0], []).append((int(f[0], 16) & ~1) + int(f[1], 16) <= FAST_FLASH_END)
        return out
    ship, st = placed(ship_nm), placed(st_nm)
    names = dict((fn, name) for name, fn in re.findall(r'\{"(\w+)", (check_\w+),', selftest_src))
    slow = {}
    for root in edges:
        fn = re.search(r"(check_\w+?)E", root)
        if "selftest" not in root or not fn or fn.group(1) not in names:
            continue
        seen, todo = {root}, [root]
        while todo:
            for t in edges.get(todo.pop(), ()):
                if t not in seen:
                    seen.add(t)
                    todo.append(t)
        hits = sorted({b for b in (s.split(".")[0] for s in seen if "selftest" not in s)
                       if b not in ship and b in st and not all(st[b])})
        if hits:
            slow[names[fn.group(1)]] = hits
    return slow


def slow_hot_lambdas(nm_text, hot_start, hot_end, lo=FAST_FLASH_END):
    """Lambdas and local-class methods (`_ZZ<encoding>EUl...` / `EN...`) whose enclosing function `_Z<encoding>` sits
    in the hot block but which themselves lie in slow flash: a P line or link.ld pin does not carry over to them.
    Function-local statics (`E<len><name>`) are data, not counted. Nested lambdas count when their enclosing lambda
    does. Returns sorted (address, name)."""
    funcs = []
    for line in nm_text.splitlines():
        f = line.split()
        if len(f) == 3 and f[1] in "tTwW" and f[2].startswith("_Z"):
            funcs.append((int(f[0], 16), f[2].split(".")[0]))     # drop .isra/.constprop/.lto_priv suffixes
    hot = {n for a, n in funcs if hot_start <= a < hot_end}
    lambdas = [(a, n) for a, n in funcs if n.startswith("_ZZ") and lo <= a < 0x08100000]
    slow, grown = {}, True
    while grown:              # fixpoint: a flagged lambda encloses its own nested lambdas
        grown = False
        for a, n in lambdas:
            if n not in slow and any(n[i] == "E" and n[i + 1:i + 2] in ("U", "N") and "_Z" + n[3:i] in hot
                                     for i in range(4, len(n) - 1)):
                slow[n] = a
                hot.add(n)
                grown = True
    return sorted((a, n) for n, a in slow.items())


def parse_baseline(text):
    d = dict(re.findall(r"(text|data|bss)=(\d+)", text))
    if set(d) != {"text", "data", "bss"}:
        raise GateError("tools/size_baseline.txt must contain text=N data=N bss=N")
    return {k: int(v) for k, v in d.items()}


APP_END = 0x080CB000           # link.ld FLASH end: littlefs starts here, the image cannot grow past it
FREE_WARN = 4096               # image free below this: WARNING
FREE_FAIL = 512                # image free below this: the gate fails


def image_end(sym):
    """The image end in flash (.data's load bytes close it); KeyError when a symbol is missing."""
    return sym["_sidata"] + sym["_edata"] - sym["_sdata"]


def image_free(sym):
    """(line, warn, fail) for the flash left between the image end and APP_END."""
    try:
        free = APP_END - image_end(sym)
    except KeyError as e:
        return f"  image free: {e.args[0]} missing from the ELF", False, True
    return f"  image free {free} B (to 0x{APP_END:08X})", FREE_FAIL <= free < FREE_WARN, free < FREE_FAIL


# The moving baseline: the last passing gate of this checkout's branch (runs/size-track/last-gate-<branch>.txt in the main
# checkout, written when the gate passes) and HEAD~1's size_track snapshot. tools/size_baseline.txt is the release reference.
STEP_WARN_B = 1024             # one change growing text by more than this against the last passing gate: WARNING
LAST_KEYS = ("text", "data", "bss", "free")


def format_last_gate(now):
    return " ".join(f"{k}={now[k]}" for k in LAST_KEYS) + "\n"


def parse_last_gate(text):
    d = {k: int(v) for k, v in re.findall(r"(text|data|bss|free)=(-?\d+)", text)}
    return d if set(d) == set(LAST_KEYS) else None


def last_gate_path(store, branch):
    return Path(store) / f"last-gate-{re.sub(r'[^A-Za-z0-9._-]', '-', branch)}.txt"


def moving_report(now, last, parent):
    """(lines, warn): `now` against the last passing gate (dict or None) and HEAD~1's snapshot (dict or None)."""
    lines, warn = [], False
    if last:
        d = {k: now[k] - last[k] for k in ("text", "data", "bss")}
        lines.append(f"  vs last passing gate: text {d['text']:+d} B, data {d['data']:+d} B, bss {d['bss']:+d} B, "
                     f"image free {last['free']} -> {now['free']} B")
        warn = d["text"] > STEP_WARN_B
    else:
        lines.append("  vs last passing gate: none on this branch yet")
    if parent:
        pf = parent["totals"]["free"]
        lines.append(f"  vs HEAD~1 ({parent['meta']['version']}): image {pf - now['free']:+d} B, image free {pf} -> {now['free']} B")
    else:
        lines.append("  vs HEAD~1: no size_track snapshot")
    return lines, warn


def release_report(now, base):
    """The release reference (tools/size_baseline.txt, --update-baseline): reported, never a warning."""
    return ["  release reference (tools/size_baseline.txt): "
            + ", ".join(f"{k} {now[k]} ({now[k] - base[k]:+d})" for k in ("text", "data", "bss"))]


# ---- steps ---------------------------------------------------------------------------------------

LIVE = set()                  # the running children of run(), so that a failing lane or a signal can stop all of them
LIVE_LOCK = threading.Lock()
STOP = threading.Event()      # set while the lanes are being stopped: no step starts another child


def kill_groups(procs):
    """SIGTERM to each child's process group, then SIGKILL after 10 s."""
    for sig, wait_s in ((signal.SIGTERM, 10), (signal.SIGKILL, 5)):
        for p in procs:
            try:
                os.killpg(p.pid, sig)
            except ProcessLookupError:
                pass
        end = time.monotonic() + wait_s
        for p in procs:
            try:
                p.wait(max(0, end - time.monotonic()))
            except subprocess.TimeoutExpired:
                pass
        procs = [p for p in procs if p.returncode is None]


def stop_all():
    with LIVE_LOCK:
        STOP.set()
        procs = list(LIVE)
    kill_groups(procs)


def run(cmd, **kw):
    """subprocess.run in its own process group: when the gate is stopped (Ctrl-C, SIGTERM, SIGHUP, a failed step in another
    lane) the whole group gets SIGTERM, then SIGKILL after 10 s, so no make, static_check.sh or docker client is left
    running behind it (the containers stop with their client: every docker run here uses --init)."""
    with LIVE_LOCK:
        if STOP.is_set():
            raise GateError("stopped")
        p = subprocess.Popen(cmd, cwd=ROOT, text=True, errors="replace", stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                             start_new_session=True, **kw)
        LIVE.add(p)
    try:
        with p:
            try:
                out, err = p.communicate()
            except BaseException:
                kill_groups([p])
                raise
    finally:
        with LIVE_LOCK:
            LIVE.discard(p)
    if STOP.is_set():          # killed by stop_all(): the step goes no further
        raise GateError("stopped")
    return subprocess.CompletedProcess(cmd, p.returncode, out, err)


def _stop(signum, _frame):
    raise KeyboardInterrupt(f"signal {signum}")


def docker_tool(*args):
    uid = run(["id", "-u"]).stdout.strip(), run(["id", "-g"]).stdout.strip()
    r = run(["docker", "run", "--rm", "--init", "--user", f"{uid[0]}:{uid[1]}", "-v", f"{ROOT}:/workspace",
             "-w", "/workspace", IMAGE, *args])
    if r.returncode:
        raise GateError(f"{' '.join(args[:2])} failed: {r.stderr.strip()}")
    return r.stdout


def foreign_owned(build, uid):
    """Entries under `build` (itself included) not owned by `uid`; [] when it does not exist."""
    out = []
    if not build.exists():
        return out
    for dirpath, dirs, files in os.walk(build):
        for p in [Path(dirpath)] + [Path(dirpath) / n for n in dirs + files]:
            try:
                if p.lstat().st_uid != uid:
                    out.append(p)
            except OSError:
                pass
    return out


def _docker_chown(build):
    r = run(["docker", "run", "--rm", "--init", "-v", f"{ROOT}:/workspace", "-w", "/workspace", IMAGE,
             "chown", "-R", f"{os.getuid()}:{os.getgid()}", f"/workspace/{build.relative_to(ROOT)}"])
    if r.returncode:
        raise GateError(f"could not take ownership of build/ ({r.stderr.strip()}); run: "
                        f"sudo chown -R {os.getuid()}:{os.getgid()} {build}")


def ensure_build_owned(build, uid, gid, owned=foreign_owned, chown=_docker_chown, say=print):
    """A build/ left behind by an older root docker run breaks the host-uid build: hand it back first."""
    bad = owned(build, uid)
    if bad:
        say(f"build/ has {len(bad)} entries not owned by uid {uid} (e.g. {bad[0]}), left by a root docker run; "
            "fixing with a docker chown")
        chown(build)


def step_build(build="build", *make_args):
    ensure_build_owned(ROOT / build, os.getuid(), os.getgid())
    log = ROOT / build
    log.mkdir(exist_ok=True)
    r = run(["make", "docker-build", "K2_WERROR=1", f"BUILD_DIR={build}", *make_args])
    (log / "gate_build.log").write_text(r.stdout + r.stderr)
    if r.returncode:
        text = r.stdout + r.stderr
        errs = [l for l in text.splitlines() if re.search(r"error|warning", l)][:15]
        raise GateError(f"build failed (warnings are errors in our sources; full log {build}/gate_build.log):\n  "
                        + "\n  ".join(errs or text.splitlines()[-15:]))


def step_invariants(build="build"):
    elf = f"{build}/open_k2.elf"
    errs = check_invariants(docker_tool("arm-none-eabi-objdump", "-h", elf), docker_tool("arm-none-eabi-nm", elf))
    if errs:
        raise GateError("bootloader layout invariants broken (a wrong layout leaves the K2 in DFU):\n  "
                        + "\n  ".join(errs))


FAULT_ROOT = "k2_fault_main"


def stack_depths(root=ROOT, build="build"):
    """(main depth, nested ISR depth, fault depth, unresolved functions on the worst main path, interrupt tier errors)
    from the .ci call graphs of the last build (tools/stack_depth.py: page virtuals and callbacks are followed) and the
    priority writes of the source (stack_depth.irq_tiers)."""
    files = ci_files([root / build / "cg"], root / build)
    if not files:
        raise GateError(f"no .ci call-graph files under {build}/: build with the -fcallgraph-info flags of the Makefile")
    g = Graph(*load_text(p.read_text(errors="replace") for p in files))
    for r in (MAIN_ROOT, FAULT_ROOT):
        if r not in g.frame:
            raise GateError(f"{r} is missing from the call graph, so the depth analysis cannot run")
    tiers, vectored, tier_errs = source_tiers(root)
    res = analyze(g, tiers=tiers)
    main, chain = res["main"]
    tier_errs = tier_errs + check_tiers(g, tiers, vectored)
    return main, res["isr_nested"], g.worst(FAULT_ROOT)[0], [g.dm.get(n, n) for n in chain if n in g.unresolved], tier_errs


def step_stack(build="build"):
    sym = parse_symbols(docker_tool("arm-none-eabi-nm", f"{build}/open_k2.elf"))
    main, isr, fault, lower, tier_errs = stack_depths(ROOT, build)
    if sym.get("_ebss"):
        print(f"  free RAM above .bss/.noinit {RAM_TOP - static_end(sym)} B (floor {MIN_STACK_BYTES} B)")
    print(f"  main loop {main} B, nested ISR {isr} B, [FAULT] handler {fault} B "
          f"(python3 tools/stack_depth.py shows the path)")
    errs = check_stack(sym, main, isr, fault) + [f"interrupt tiers: {e}" for e in tier_errs]
    if lower:
        errs.append("the worst main-loop path has indirect calls the analysis cannot resolve, so its depth is only "
                    "a lower bound: add a RESOLVE rule in tools/stack_depth.py for " + "; ".join(lower))
    if errs:
        raise GateError("stack budget:\n  " + "\n  ".join(errs))
    if sym.get("_psp_top") and sym.get("_eguard"):
        psp = sym["_psp_top"] - sym["_eguard"]
        print(f"  PSP stack {psp} B, {psp - main - EXC_FRAME} B free after the worst path")


def step_map(build="build"):
    errs = check_map((ROOT / build / "open_k2.map").read_text())
    if errs:
        raise GateError("heap or C++ runtime linked into the firmware:\n  " + "\n  ".join(errs))


SKIPPED = []          # (step, reason) of every step that did not really run, repeated after "GATE PASSED"
NO_HOT_BLOCK = os.environ.get("K2_HOT_BLOCK") == "0"    # Makefile K2_HOT_BLOCK=0: the A/B image without the placement


def step_hot(build="build"):
    if NO_HOT_BLOCK:
        SKIPPED.append(("hot block", "K2_HOT_BLOCK=0: this image has no hot block"))
        print("  SKIPPED (K2_HOT_BLOCK=0: this image has no hot block)")
        return
    elf = f"{build}/open_k2.elf"
    info, errs = check_hot(docker_tool("arm-none-eabi-nm", elf))
    hot_list = ROOT / "tools" / "zw_hot.txt"
    if hot_list.exists():
        sized = docker_tool("arm-none-eabi-nm", "-S", elf)
        info += list_coverage(sized, hot_list.read_text())
        list_errs, list_info = list_errors(sized, hot_list.read_text())
        errs += list_errs
        info += list_info
    print("\n".join(info))
    if errs:
        raise GateError("hot block:\n  " + "\n  ".join(errs))


def step_boot(build="build"):
    """The linked image boots in the CPU emulator (tools/boot_emu.py): the host tests never run the ARM image."""
    r = run(["docker", "run", "--rm", "--init", "-v", f"{ROOT}:/workspace:ro", "-w", "/workspace", IMAGE,
             "python3", "tools/boot_emu.py", f"{build}/open_k2.elf"])
    out = (r.stdout + r.stderr).strip()
    if "No module named 'unicorn'" in out:
        raise GateError("the builder image has no CPU emulator: rebuild it with make docker-image")
    if r.returncode:
        raise GateError("the image does not boot in the emulator (do not flash it; tools/boot_emu.py -v lists the functions "
                        "reached):\n  " + out.replace("\n", "\n  "))
    print("  " + out)


def step_ids():
    r = run([sys.executable, "tools/check_cmd_ids.py"])
    if r.returncode:
        raise GateError("remote command ids collide:\n  " + r.stderr.strip().replace("\n", "\n  "))


def step_doclinks():
    r = run([sys.executable, "tools/check_doc_links.py"])
    if r.returncode:
        raise GateError("dead doc links (fix the path or the heading):\n  " + (r.stderr or r.stdout).strip().replace("\n", "\n  "))


def step_quirkguards():
    r = run([sys.executable, "tools/check_quirk_guards.py"])
    if r.returncode:
        raise GateError("quirk guards or unrun tests (docs/features/CHARGER_QUIRKS.md Guard column, tests main()):\n  " +
                        (r.stderr or r.stdout).strip().replace("\n", "\n  "))
    print("  " + r.stdout.strip())


def step_strings():
    r = run([sys.executable, "tools/check_strings.py"])
    if r.returncode:
        raise GateError("plain text literals (wrap in K2_P or mark k2-plain: <reason>):\n  " +
                        (r.stderr or r.stdout).strip().replace("\n", "\n  "))


QUICK = "--quick" in sys.argv   # make gate-quick: without the steps of FULL_ONLY, the tests narrowed
CI = "--ci" in sys.argv         # the GitHub runner: image steps only (no host tests, sanitizers or perf)
HARD = "--hard" in sys.argv     # make hard-gate: pre-release full pass (gcc+clang sanitizers, specrows, variants, static)


def make_target(target):
    r = run(["make", f"-j{os.environ.get('K2_J', '4')}", "-Otarget", target])
    if r.returncode:
        (ROOT / "build").mkdir(exist_ok=True)
        (ROOT / "build" / f"gate_{target}.log").write_text(r.stdout + r.stderr)   # the assertion text
        raise GateError(f"make {target} failed (full log build/gate_{target}.log):\n" + failed_tests(r.stdout + r.stderr))


# The make targets of the test steps; tests/test_gate_runs_tests.py holds every file of tests/ to them.
HOST_TEST_TARGETS = ("test-host",)
# The tests a build flag compiles in run in the sanitizer pass of that flag (tools/static_check.sh): {flag: its pass}. The gcc
# pass is hard-gate's.
FLAG_PASSES = {"K2_OPPO_PROBE": "clang", "K2_SPECROWS": "gcc"}
WEB_TEST_TARGETS = ("node-tests",)


def step_tests():
    for target in HOST_TEST_TARGETS:
        make_target(target)


def step_web_tests():
    for target in WEB_TEST_TARGETS:
        make_target(target)


def failed_tests(log):
    """The failing test names (node's ✖ lines, make's *** lines, host tests' FAIL lines), then the last 25 lines of the log: a node
    failure early in a parallel run scrolls out of the tail."""
    lines = log.splitlines()
    names = list(dict.fromkeys(l.strip() for l in lines if re.match(r"\s*(✖ |not ok |make: \*\*\*|FAIL\b)", l)))[:40]
    return ("failing:\n" + "\n".join(names) + "\n---\n" if names else "") + "\n".join(lines[-25:])


SIZE_NOW = None   # this run's {text, data, bss, free}, recorded as the branch's last passing gate when the gate passes


def size_store():
    import size_track   # the main checkout's runs/size-track (shared by every worktree)
    return size_track.store_dir()


def parent_snapshot(store):
    """HEAD~1's size_track snapshot (a clean or -ovf one), or None."""
    import size_track
    sha = run(["git", "rev-parse", "--short=8", "HEAD~1"]).stdout.strip()
    cands = [p for pat in (f"*-{sha}_*.json.gz", f"*-{sha}-ovf_*.json.gz") for p in Path(store).glob(pat)] if sha else []
    return size_track.load(max(cands, key=lambda p: p.stat().st_mtime)) if cands else None


def current_branch():
    return run(["git", "rev-parse", "--abbrev-ref", "HEAD"]).stdout.strip() or "HEAD"


def step_size():
    global SIZE_NOW
    now = parse_size(docker_tool("arm-none-eabi-size", ELF))
    if "--update-baseline" in sys.argv:
        BASELINE.write_text(f"# arm-none-eabi-size of build/open_k2.elf (one image, all USB modes); update with "
                            f"`python3 tools/gate.py --update-baseline`\n"
                            f"text={now['text']} data={now['data']} bss={now['bss']}\n")
        print("  baseline updated")
        return
    line, low, fail = image_free(parse_symbols(docker_tool("arm-none-eabi-nm", ELF)))
    print(line)
    if fail:
        raise GateError(f"image free under {FREE_FAIL} B: the next feature cannot link; trim flash first")
    if CI:   # the runner has no runs/size-track store: the release reference only, nothing recorded
        print("\n".join(release_report(now, parse_baseline(BASELINE.read_text()))))
        if low:
            print(f"  WARNING: image free under {FREE_WARN} B")
        return
    now["free"] = int(re.search(r"free (-?\d+) B", line).group(1))
    store = size_store()
    lp = last_gate_path(store, current_branch())
    lines, warn = moving_report(now, parse_last_gate(lp.read_text()) if lp.exists() else None, parent_snapshot(store))
    print("\n".join(lines + release_report(now, parse_baseline(BASELINE.read_text()))))
    if low:
        print(f"  WARNING: image free under {FREE_WARN} B")
    if warn:
        print(f"  WARNING: text grew more than {STEP_WARN_B} B since the last passing gate. Explain the growth in the "
              "commit body (Key Changes).")
    SIZE_NOW = now


def record_passing_gate():
    """A passing gate: its sizes become the branch's last-gate baseline, and on the full gate its build gets a size_track
    snapshot (merge commits too, which the post-commit hook skips). A failure here is reported, never fatal."""
    if SIZE_NOW is None:
        return
    try:
        lp = last_gate_path(size_store(), current_branch())
        lp.write_text(format_last_gate(SIZE_NOW))
        print(f"size baseline: {lp}")
    except OSError as e:
        print(f"size baseline not written: {e}")
    if QUICK:
        return
    r = run([sys.executable, str(ROOT / "tools/size_track.py"), "snap"])
    print(r.stdout.strip().splitlines()[-1] if r.returncode == 0 and r.stdout.strip() else
          f"size_track snap failed: {(r.stderr or r.stdout).strip()[-300:]}")


def sanitize_errors(log):
    """Sanitizer reports outside third_party, plus failed test targets, from one build/static/sanitize-*.log."""
    lines = log.splitlines()
    return ([l for l in lines if re.search(r"runtime error|AddressSanitizer|LeakSanitizer", l) and "third_party" not in l]
            + [l for l in lines if l.startswith("make: ***")])


def sanitize_verdict(name, log):
    """The errors of one sanitizer pass, each tagged with the pass name. The pass must end with the line
    tools/static_check.sh writes ("[sanitize] <name>: docker exit 0, N tests passed", N > 0): a log without it means the
    container never ran (no docker, no image), and that fails too, never passes silently. An incremental run re-runs
    only what changed, so the closing line, not the test output, is what proves the suite ran."""
    errs = sanitize_errors(log)
    done = re.search(rf"^\[sanitize\] {re.escape(name)}: docker exit (\d+), (\d+) tests passed$", log, re.M)
    if not done:
        errs.append("the pass did not finish (no closing line; did the docker run start?)")
    elif int(done.group(2)) == 0:
        errs.append("no test passed")
    elif int(done.group(1)) != 0 and not errs:
        errs.append(f"docker run exited {done.group(1)} without a report")
    return [f"[{name}] {e}" for e in errs]


SANITIZE_PASSES = ("gcc", "clang") if HARD else ("clang",)


def step_sanitize():
    """Host tests under ASan + UBSan in the builder image (clang by default; gcc + clang on --hard). Incremental."""
    mode = "sanitize" if HARD else "sanitize-clang"
    r = run(["bash", "tools/static_check.sh", mode])
    if r.returncode:
        raise GateError(f"tools/static_check.sh {mode} did not run:\n  " + (r.stdout + r.stderr).strip())
    errs = []
    for name in SANITIZE_PASSES:
        log = ROOT / f"build/static/sanitize-{name}.log"
        errs += sanitize_verdict(name, log.read_text(errors="replace") if log.exists() else "")
    if errs:
        raise GateError("sanitizer host tests (full logs build/static/sanitize-*.log):\n  "
                        + "\n  ".join(errs[:15]))


def step_static():
    """The slower report-only analysers (clang-tidy, ARM g++ -fanalyzer, cppcheck): the counts are printed, never a failure."""
    r = run(["bash", "tools/static_check.sh", "all"])
    if r.returncode:
        raise GateError("tools/static_check.sh did not run:\n  " + (r.stdout + r.stderr).strip())
    print("  " + r.stdout.strip().replace("\n", "\n  "))


def variant_image(build, *flags, full=True):
    """One build variant in its own directory (incremental after the first run): -Werror build and layout invariants,
    plus the stack and map checks with `full`. Returns its ELF path."""
    step_build(build, *flags)
    step_invariants(build)
    if full:
        step_stack(build)
        step_map(build)
    return f"{build}/open_k2.elf"


def variant_size(name, elf):
    print(f"  {name} variant ({elf}): " + parse_size_line(docker_tool("arm-none-eabi-size", elf)))


NET_BUILD = "build-net"       # the K2_NET=1 variant's own build directory (the default build is K2_NET=0)


def step_net_variant():
    """The K2_NET=1 build (lwIP, NCM, the web dashboard) is off by default, so nothing else compiles it: build it in
    its own directory (incremental after the first run) and hold it to the same -Werror, layout, stack and map
    checks. Its size is not compared against the baseline (that is the default image's)."""
    variant_size("K2_NET=1", variant_image(NET_BUILD, "K2_NET=1"))


SPECROWS_BUILD = "build-specrows"  # the K2_SPECROWS=1 variant's own build directory


def step_specrows_variant():
    """K2_SPECROWS=1 (the PD spec per-transition list: engine rows, journal rows file, list detail page, remote form 8)
    is off by default, so nothing else compiles the firmware with it: build it in its own directory (the flag changes
    struct layouts, so never share a directory with a K2_SPECROWS=0 build) and hold it to the same checks. Size is
    reported, not compared."""
    variant_size("K2_SPECROWS=1", variant_image(SPECROWS_BUILD, "K2_PDSPEC=1", "K2_SPECROWS=1"))


SELFTEST_BUILD = "build-selftest"  # the K2_SELFTEST=1 variant's own build directory


def step_selftest_variant():
    """The perf gate's image (K2_SELFTEST=1, docs/dev/MATH_SELFTEST.md) in build-selftest/, after the default build: it
    links, keeps the layout, stack and map rules, its hot block fits the window, it has flash left, and every measured
    function sits on the same side of the zero-wait window end as in the shipping image (build/)."""
    if NO_HOT_BLOCK:
        SKIPPED.append(("K2_SELFTEST=1 variant", "K2_HOT_BLOCK=0: the selftest image copies the shipping placement"))
        print("  SKIPPED (K2_HOT_BLOCK=0)")
        return
    elf = variant_image(SELFTEST_BUILD, "K2_SELFTEST=1", "K2_ZW_REF=build")
    step_hot(SELFTEST_BUILD)
    files = ci_files([ROOT / SELFTEST_BUILD / "cg"], ROOT / SELFTEST_BUILD)
    edges = load_text(p.read_text(errors="replace") for p in files)[2]
    measured = selftest_measured(edges)
    if not measured:
        raise GateError(f"no selftest check in the call graph of {SELFTEST_BUILD}/ (cg files missing?)")
    ship_nm, st_nm = docker_tool("arm-none-eabi-nm", "-S", ELF), docker_tool("arm-none-eabi-nm", "-S", elf)
    disasm = docker_tool("arm-none-eabi-objdump", "-d", elf)
    map_text = (ROOT / SELFTEST_BUILD / "open_k2.map").read_text(errors="replace")
    moved, moved_errs = selftest_evicted(st_nm, map_text, disasm, edges)
    info, errs = check_selftest_placement(ship_nm, st_nm, None, moved)
    errs = moved_errs + errs
    info += check_selftest_placement(ship_nm, st_nm, measured)[0]
    info.append(f"  selftest: {len(moved)} functions no check reaches moved past the window for the check bodies")
    slow = selftest_slow_checks(edges, (ROOT / "src/core/math_selftest.cpp").read_text(), ship_nm, st_nm)
    (ROOT / SELFTEST_BUILD / "selftest_ws.json").write_text(json.dumps(
        {"version": perf_gate.image_version(ROOT / SELFTEST_BUILD / "open_k2.bin"), "checks": slow}, indent=1) + "\n")
    # Entry points: every check calls only what ships out of line, at the shipping size (docs/dev/MATH_SELFTEST.md).
    ship_at, ship_size = elf_funcs(docker_tool("arm-none-eabi-readelf", "-sW", ELF))
    st_at, st_size = elf_funcs(docker_tool("arm-none-eabi-readelf", "-sW", elf))
    entries = selftest_entries(disasm, st_at)
    faults = selftest_entry_faults(entries, st_size, ship_size)
    info.append(f"  selftest entry points: {len({n for v in entries.values() for n in v})} shipping functions called by "
                f"{len(entries)} checks, {sum(map(len, faults.values()))} not in the shipping image as called")
    errs += [f"{check}: {n}: {why}" for check, v in faults.items() for n, why in v]
    # The outliner leaves what the checks measure alone in both images; in the shipping one it knows it by tools/outline_keep.txt.
    outline = ROOT / SELFTEST_BUILD / "outline" / "report.json"
    unlisted = json.loads(outline.read_text())["unlisted"] if outline.exists() else []
    errs += [f"{n}: a check reaches it, so tools/outline_keep.txt must list it (its header has the command)" for n in unlisted]
    # The deadline checks' cold closure at its pinned spot: their cycles move only when that code does.
    deadline = {c for c, k in perf_gate.load_baseline().get("classes", {}).items() if k == "deadline"}
    pin_info, pin_errs = check_selftest_pins(disasm, st_nm, map_text, deadline)
    info += pin_info
    errs += pin_errs
    cold = selftest_bodies(st_nm)[1]
    # By class (tools/perf_baseline.json): the deadline and hot bodies get window room, the cold ones never do.
    src = (ROOT / "src/core/math_selftest.cpp").read_text()
    check_of = {fn[len("check_"):]: name for name, fn in re.findall(r'\{"(\w+)", (check_\w+),', src)}
    classes = perf_gate.load_baseline().get("classes", {})
    body_info, body_errs = body_window_errors(ship_nm, st_nm, classes, check_of)
    info += body_info
    errs += body_errs
    errs += body_alignment_errors(st_nm, classes, check_of)
    info.append(f"  selftest bodies past the window (cold and io checks): {', '.join(cold) or 'none'}")
    fns = sorted({f for v in slow.values() for f in v})
    info.append(f"  selftest: {len(fns)} functions inlined in shipping still run with wait states here, so "
                f"{len(slow)} checks may read slow (perf-check marks them): " + (", ".join(sorted(slow)) or "none"))
    line, low, fail = image_free(parse_symbols(docker_tool("arm-none-eabi-nm", elf)))
    print("\n".join(info + [line.replace("image free", "selftest image free", 1)]))
    variant_size("K2_SELFTEST=1", elf)
    if errs:
        raise GateError("the selftest image does not measure the shipping code at its shipping place (tools/zw_place.py "
                        "--match; entry points: src/core/math_selftest.cpp opaque()):\n  " + "\n  ".join(errs))
    if fail:
        raise GateError(f"selftest image free under {FREE_FAIL} B: the perf gate's image will stop linking")
    if low:
        print(f"  WARNING: selftest image free under {FREE_WARN} B")


NOWEBUSB_BUILD = "build-nowebusb"  # the K2_WEBUSB=0 variant's own build directory


def step_nowebusb_variant():
    """K2_WEBUSB=0 (no vendor interface, no WebUSB descriptors) is not shipped, so nothing else compiles it and it rotted
    once (2026-12-12): build it in its own directory, incremental after the first run. Full gate only, not gate-quick."""
    variant_size("K2_WEBUSB=0", variant_image(NOWEBUSB_BUILD, "K2_WEBUSB=0", full=False))


LAB_BUILD = "build-lab"  # the K2_LAB=1 variant's own build directory


def step_lab_variant():
    """K2_LAB=1 (the CDC command parser, its backend and the protocol lab; off in the shipping image): build it in its own
    directory and hold it to the same checks as the default image."""
    variant_size("K2_LAB=1", variant_image(LAB_BUILD, "K2_LAB=1"))


TWINIMPORT_BUILD = "build-twinimport"  # the K2_TWIN_IMPORT=1 variant's own build directory


def step_twinimport_variant():
    """K2_TWIN_IMPORT=1 (Cmd::Twin IMPORT, the lab rig's made-up twins) is off in the shipping image, so nothing else compiles
    the firmware with it: build it in its own directory and hold it to the same checks. Size is reported, not compared."""
    variant_size("K2_TWIN_IMPORT=1", variant_image(TWINIMPORT_BUILD, "K2_TWIN_IMPORT=1"))


def parse_size_line(text):
    s = parse_size(text)
    return f"text={s['text']} data={s['data']} bss={s['bss']}"


def step_perf():
    """The on-device selftest against tools/perf_baseline.json (tools/perf_gate.py): never flashes, checks the build
    that is on the K2 now, SKIPPED (never failed) when there is no device, no baseline numbers, or another build."""
    if NO_HOT_BLOCK:       # the baseline is the placed (default) build's
        reason = "K2_HOT_BLOCK=0: the baseline is the default build's"
        print(f"  SKIPPED ({reason})")
    else:
        try:
            reason = perf_gate.perf_check(perf_gate.image_version())
        except perf_gate.PerfError as e:
            raise GateError(str(e))
    if reason and PERF_ONLY:     # `make perf-check` asked for the numbers: a skip is no answer
        raise GateError(f"perf check did not run: {reason}")
    if reason:
        SKIPPED.append(("perf (device selftest)", reason))


def _take_flag(name):
    """True when `make <name>=1 gate` or the env set the flag. The flag is then removed from the env and MAKEFLAGS, so
    the default steps still build and test the default image; only the flag's own variant step builds with it."""
    flags = os.environ.get("MAKEFLAGS", "").split(" ")
    on = os.environ.pop(name, None) == "1" or f"{name}=1" in flags
    os.environ["MAKEFLAGS"] = " ".join(f for f in flags if not f.startswith(name + "="))
    return on


NET = _take_flag("K2_NET")                     # K2_NET=1 variant disabled in hard-gate (overflows 798 KB FLASH); opt-in only
SPECROWS = _take_flag("K2_SPECROWS") or HARD   # likewise the K2_SPECROWS=1 variant
LAB = _take_flag("K2_LAB") or HARD             # the K2_LAB=1 variant: opt-in on gate, always on hard-gate
TWINIMPORT = _take_flag("K2_TWIN_IMPORT") or HARD   # likewise the K2_TWIN_IMPORT=1 variant
_take_flag("K2_SELFTEST")                      # `make gate K2_SELFTEST=1` (the old pre-release form): the variant runs anyway

PERF_NAME = "perf (device selftest vs tools/perf_baseline.json; skipped without a matching device)"
PERF_ONLY = "--perf-only" in sys.argv        # make perf-check: only this step, and a skip fails

STEPS = [("build (-Werror, docker as host uid)", step_build), ("bootloader invariants", step_invariants),
         ("stack budget", step_stack), ("map: no malloc / operator new / __cxa_ / 64-bit divmod", step_map),
         ("hot block inside the zero-wait flash window", step_hot), ("boot in the CPU emulator", step_boot),
         ("remote command ids", step_ids),
         ("plain string literal guard", step_strings), ("doc links", step_doclinks),
         ("quirk guards (CHARGER_QUIRKS.md Guard cells; every test_ function runs)", step_quirkguards),
         ("tests (C++, Python)", step_tests), ("web tests (node, alone)", step_web_tests),
         ("sanitizers: host tests under ASan/UBSan (docker)", step_sanitize), ("size report", step_size),
         ("K2_SELFTEST=1 variant (-Werror, layout, stack, map, hot, placement, free)", step_selftest_variant),
         ("K2_WEBUSB=0 variant (-Werror build, layout)", step_nowebusb_variant)] + (
         [(PERF_NAME, step_perf)] if HARD else []) + (
         [("K2_NET=1 variant (-Werror, layout, stack, map)", step_net_variant)] if NET else []) + (
         [("K2_SPECROWS=1 variant (-Werror, layout, stack, map)", step_specrows_variant)] if SPECROWS else []) + (
         [("K2_LAB=1 variant (-Werror, layout, stack, map)", step_lab_variant)] if LAB else []) + (
         [("K2_TWIN_IMPORT=1 variant (-Werror, layout, stack, map)", step_twinimport_variant)] if TWINIMPORT else [])

# What only the full gate runs: a second look at code the quick gate has tested, or an image that is never flashed to a user.
FULL_ONLY = (step_sanitize, step_perf, step_selftest_variant, step_nowebusb_variant)
CI_STEPS = (step_build, step_invariants, step_stack, step_map, step_hot, step_boot, step_size)

# Steps run in lanes that go at the same time, the steps of one lane one after another: what is not listed reads build/ and
# follows the build step ("image"). The "variants" lane starts when the build is done (the selftest image copies its
# placement). None: alone after every lane (the web tests, whose wall-clock waits a full machine misses; a device or report step).
LANES = {step_ids: "text", step_strings: "text", step_doclinks: "text", step_quirkguards: "text", step_tests: "tests",
         step_sanitize: "sanitize", step_web_tests: None, step_perf: None, step_static: None,
         **dict.fromkeys((step_selftest_variant, step_nowebusb_variant, step_net_variant, step_specrows_variant,
                          step_lab_variant, step_twinimport_variant), "variants")}


class LaneOutput:
    """sys.stdout while lanes run: a lane thread's prints collect in its step's buffer, the rest goes straight out."""

    def __init__(self, real):
        self.real = real
        self.local = threading.local()

    def write(self, text):
        return (getattr(self.local, "buf", None) or self.real).write(text)

    def flush(self):
        self.real.flush()


def run_steps(steps, lanes=LANES, build=step_build):
    """Run the (name, fn) steps, each lane of `lanes` in its own thread, and print each step's output in one block when it
    ends. Returns None, or (number, name, exception) of the first step that failed; the other lanes are then stopped."""
    todo, alone = {}, []
    for i, (name, fn) in enumerate(steps, 1):
        lane = lanes.get(fn, "image")
        (alone if lane is None else todo.setdefault(lane, [])).append((i, name, fn))
    built = threading.Event()
    if all(fn is not build for _, fn in steps):
        built.set()
    out = LaneOutput(sys.stdout)
    lock = threading.Lock()
    failed = []

    def one(i, name, fn):
        out.local.buf = buf = io.StringIO()
        t0, error = time.monotonic(), None
        try:
            fn()
        except BaseException as e:
            error = e
        finally:
            out.local.buf = None
        with lock:
            if STOP.is_set():      # stopped because of another step: what this one says means nothing
                return False
            took = f"  ({time.monotonic() - t0:.0f} s)\n" if error is None else ""
            out.real.write(f"== gate {i}/{len(steps)}: {name}\n{buf.getvalue()}{took}")
            out.real.flush()
            if error is None:
                return True
            failed.append((i, name, error))
            STOP.set()
        stop_all()
        return False

    def lane(name, rows):
        try:
            if name == "variants":
                built.wait()
            for i, step_name, fn in rows:
                if STOP.is_set() or not one(i, step_name, fn):
                    break
                if fn is build:
                    built.set()
        finally:
            if any(fn is build for _, _, fn in rows):
                built.set()        # a failed build still releases its waiters; they see STOP

    real, sys.stdout = sys.stdout, out
    threads = [threading.Thread(target=lane, args=item) for item in todo.items()]
    try:
        for t in threads:
            t.start()
        while any(t.is_alive() for t in threads):      # a timed join: signals reach this thread
            for t in threads:
                t.join(0.2)
        for step in alone:
            if failed or not one(*step):
                break
    except BaseException:
        stop_all()
        built.set()
        for t in threads:
            t.join()
        raise
    finally:
        sys.stdout = real
        STOP.clear()
    return failed[0] if failed else None


def main():
    if "--perf-baseline" in sys.argv:       # make perf-baseline
        try:
            perf_gate.perf_baseline(perf_gate.image_version(), only=perf_gate.checks_arg(sys.argv))
        except perf_gate.PerfError as e:
            print(f"PERF BASELINE FAILED: {e}", file=sys.stderr)
            return 1
        return 0
    steps = [(PERF_NAME, step_perf)] if PERF_ONLY else STEPS   # make perf-check: always the perf step
    os.environ.pop("K2_TEST_QUICK", None)   # only the quick gate narrows: a leftover variable must not narrow the full one
    if QUICK:
        steps = [s for s in steps if s[1] not in FULL_ONLY]
        os.environ["K2_TEST_QUICK"] = "1"
    if CI:
        steps = [s for s in steps if s[1] in CI_STEPS]
    steps = steps + ([("static analysers (report only: tidy, -fanalyzer, cppcheck)", step_static)] if ("--static" in sys.argv or HARD) else [])
    t0 = time.monotonic()
    if any(fn is step_tests for _, fn in steps):
        # The host tests run beside the build, so the K2LOG table is brought up to date first, as the build would.
        run([sys.executable, "tools/logdb.py", "gen", "build/gen/k2_logdb.hpp"])
    failed = run_steps(steps)
    if failed:
        i, name, e = failed
        if not isinstance(e, GateError):
            raise e
        print(f"\nGATE FAILED at step {i} ({name}):\n{e}", file=sys.stderr)
        return 1
    print(f"\nwall {time.monotonic() - t0:.0f} s", end="")
    print("\nPERF CHECK DONE" if "--perf-only" in sys.argv else
          "\nQUICK GATE PASSED" if QUICK else
          "\nCI IMAGE CHECKS PASSED (image steps only)" if CI else "\nGATE PASSED")
    if "--perf-only" not in sys.argv:
        record_passing_gate()
    for name, reason in SKIPPED:
        print(f"*** SKIPPED: {name}: {reason}")
    return 0


if __name__ == "__main__":
    for s in (signal.SIGTERM, signal.SIGHUP):
        signal.signal(s, _stop)
    sys.exit(main())
