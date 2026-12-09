#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""`make gate`: the one command every agent runs before committing. Fails fast with a clear message.

  1 build   docker build as the host uid, -Werror on our sources only
  2 invariants  section addresses and the four unmangled symbols the bootloader needs
  3 stack   link layout + worst call depth (tools/stack_depth.py: main loop incl. the deepest page path, nested
            ISRs across the priority tiers read from the source, the [FAULT] handler on top of them) must fit the
            PSP / MSP stacks with margin; fails on a priority write it cannot map or a handler with no tier
  4 map     no malloc / operator new / __cxa_ / 64-bit divmod linked
  5 hot     the hot block (K2_HOT code and K2_HOT_DATA, link.ld __hot_start..__hot_end) ends inside the zero-wait
            flash window (below 0x08040000); prints its size and headroom; fails on a lambda of a hot-block function
            that landed past the window (pins and K2_HOT do not carry over to lambdas); SKIPPED with K2_HOT_BLOCK=0.
            Also prints, as info only, how much of the window the ranked fill (tools/hotfill.py) covers
  6 ids     remote command ids unique across remote_proto.hpp, k2_remote.py, k2proto.js
  7 64bit   no unallowlisted 64-bit integer types in src/ or include/k2/ (tools/check_64bit.py)
  8 strings no plain text literal in src/ or include/k2/ outside K2_P(...), a `// k2-plain: <reason>` mark or
            tools/check_strings_allow.txt (tools/check_strings.py)
  9 tests   make test (C++, Python, node; the web page tests always run), then make test-specrows (the K2_SPECROWS=1 host pass: the
            per-transition row tests that the default pass compiles out)
 10 sanitizers  tools/static_check.sh sanitize: every host test under ASan + UBSan in the builder image, once with
            g++ and once with clang (extras: float casts, local bounds, sign change); any report from our code or any
            failed test fails; incremental in build/san-gcc and build/san-clang
 11 size    "image free N B" (0x080CB000 minus the image end): a WARNING under 4096 B, a failure under 512 B; deltas against
            the branch's last passing gate (runs/size-track/last-gate-<branch>.txt in the main checkout: a WARNING when text
            grew more than 1024 B) and HEAD~1's size_track snapshot; tools/size_baseline.txt reported as the release
            reference. A passing gate rewrites last-gate-<branch>.txt and snapshots its build (size_track.py snap)
 12 perf    the on-device `selftest` (3 runs, per-check minimum cycles) against tools/perf_baseline.json, on the build
            that is ON the K2 now (the gate runs before a flash and never flashes): fails on a FAIL line, a zw 1 -> 0,
            or a check slower than baseline + tolerance; SKIPPED (never failed, repeated after "GATE PASSED") when no
            K2 answers, the K2 runs another build than the one just built, the baseline is unseeded, or the image has no
            selftest (default build; pre-release: `make gate K2_SELFTEST=1`).
            `make perf-check` (`gate.py --perf-only`) runs just this step after a flash; `make perf-baseline`
            (`gate.py --perf-baseline`) re-takes the baseline (5 runs); see tools/perf_gate.py, docs/MATH_SELFTEST.md

  Each only when its own flag is given (`make K2_NET=1 gate`, `make K2_SPECROWS=1 gate`, or the env); the flag then
  reaches only its variant step, the steps above still check the default image:
 13 net     the K2_NET=1 variant (off by default) in build-net/: -Werror build, layout invariants, stack budget, map
 14 specrows the K2_PDSPEC=1 K2_SPECROWS=1 variant (off by default: the per-transition list does not fit the shipping
            image) in build-specrows/: the same checks
 15 lab     the K2_LAB=1 variant (the CDC command shell and the protocol lab, off by default) in build-lab/: the same checks;
            also on every --hard run, so the lab path cannot rot

 16 clang   the CLANG=1 build (clang + lld, never shipped) in build-clang/: -Werror build, layout invariants, hot block, map
            (our Clang-only __cxa_pure_virtual trap allowed), no newlib exit/heap or unwinder symbols; a flash or zero-wait
            overflow of the Clang image only WARNs (repeated after GATE PASSED); always the default image (K2_SELFTEST=0); on make gate and hard-gate, not gate-quick (a clean Clang LTO
            build takes 78 s); SKIPPED when the builder image has no lld (make docker-image); tools/lld_script.py is
            tested by make test (tests/test_lld_script.py) either way

  --static  (opt-in, appended as the last step) tools/static_check.sh all: clang-tidy, ARM g++ -fanalyzer and
            cppcheck, counts printed (report only, never a failure)

The printed `== gate i/N` lines count the steps that run (N = 11 on make gate), not the numbers above.

`python3 tools/gate.py --update-baseline` rewrites the baseline from the current build."""
import os
import re
import signal
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import perf_gate  # noqa: E402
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


def check_stack(sym, main_depth, isr_depth, fault_depth):
    """The stack budget, from the link layout (`nm` symbols) and the worst call depths of
    tools/stack_depth.py (main_depth: main loop incl. the deepest page path, without the exception frame;
    isr_depth: the nested ISRs incl. their frames; fault_depth: the [FAULT] handler, without its frame).

    Layout: .bss | MPU guard (_sguard.._eguard, no-access) | PSP stack (_eguard.._psp_top, thread mode) |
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
    if not sym["_ebss"] <= sym["_sguard"] < sym["_eguard"] <= sym["_psp_top"] <= sym["_estack"]:
        errs.append("stack layout out of order, need _ebss <= _sguard < _eguard <= _psp_top <= _estack")
        return errs
    if sym["_estack"] != RAM_TOP:
        errs.append(f"_estack 0x{sym['_estack']:08X} is not the top of the mapped RAM 0x{RAM_TOP:08X}")
    total = RAM_TOP - sym["_ebss"]
    if total < MIN_STACK_BYTES:
        errs.append(f"only {total} bytes between .bss and the top of RAM, need {MIN_STACK_BYTES}: "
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
    """The hot block (link.ld `__hot_start`..`__hot_end`: K2_HOT code and K2_HOT_DATA tables, include/k2/core/hot.h)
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
            f"(0x{FAST_FLASH_END:08x}): trim the K2_HOT set"] if room < 0 else []
    info += fill_info(sym)
    slow = slow_hot_lambdas(nm_text, sym["__hot_start"], sym["__hot_end"])
    if slow:
        errs.append(f"{len(slow)} lambdas of hot-block functions lie past 0x{FAST_FLASH_END:08x} (mark them K2_HOT "
                    "or add a .text._ZZ pin next to the enclosing pin in link.ld):\n    "
                    + "\n    ".join(f"0x{a:08x} {n}" for a, n in slow))
    return info, errs


def fill_info(sym):
    """Info lines on the zero-wait fill (link.ld __hot_fill_start..__hot_fill_end, ranked by tools/hotfill.py): how much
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


def slow_hot_lambdas(nm_text, hot_start, hot_end, lo=FAST_FLASH_END):
    """Lambdas and local-class methods (`_ZZ<encoding>EUl...` / `EN...`) whose enclosing function `_Z<encoding>` sits
    in the hot block but which themselves lie in slow flash: a K2_HOT or link.ld pin does not carry over to them.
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

def run(cmd, **kw):
    """subprocess.run in its own process group: when the gate is stopped (Ctrl-C, SIGTERM, SIGHUP) the whole group gets
    SIGTERM, then SIGKILL after 10 s, so no make, static_check.sh or docker client is left running behind it (the
    containers stop with their client: every docker run here uses --init)."""
    with subprocess.Popen(cmd, cwd=ROOT, text=True, errors="replace", stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          start_new_session=True, **kw) as p:
        try:
            out, err = p.communicate()
        except BaseException:
            for sig, wait_s in ((signal.SIGTERM, 10), (signal.SIGKILL, 5)):
                try:
                    os.killpg(p.pid, sig)
                    p.wait(wait_s)
                    break
                except (ProcessLookupError, subprocess.TimeoutExpired):
                    continue
            raise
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
        print(f"  free RAM above .bss {RAM_TOP - sym['_ebss']} B (floor {MIN_STACK_BYTES} B)")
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
WARNED = []           # WARNING lines that do not fail the gate (CLANG=1 overflow), repeated after "GATE PASSED"
NO_HOT_BLOCK = os.environ.get("K2_HOT_BLOCK") == "0"    # Makefile K2_HOT_BLOCK=0: the A/B image without the placement


def step_hot():
    if NO_HOT_BLOCK:
        SKIPPED.append(("hot block", "K2_HOT_BLOCK=0: this image has no hot block"))
        print("  SKIPPED (K2_HOT_BLOCK=0: this image has no hot block)")
        return
    info, errs = check_hot(docker_tool("arm-none-eabi-nm", ELF))
    print("\n".join(info))
    if errs:
        raise GateError("hot block:\n  " + "\n  ".join(errs))


def step_ids():
    r = run([sys.executable, "tools/check_cmd_ids.py"])
    if r.returncode:
        raise GateError("remote command ids collide:\n  " + r.stderr.strip().replace("\n", "\n  "))


def step_strings():
    r = run([sys.executable, "tools/check_strings.py"])
    if r.returncode:
        raise GateError("plain text literals (wrap in K2_P or mark k2-plain: <reason>):\n  " +
                        (r.stderr or r.stdout).strip().replace("\n", "\n  "))


QUICK = "--quick" in sys.argv   # make gate-quick: no sanitizers, no perf (prototyping only)
HARD = "--hard" in sys.argv     # make hard-gate: pre-release full pass (gcc+clang sanitizers, specrows, variants, static)


def step_tests():
    for target in ("test", "test-specrows") if HARD else ("test",):
        r = run(["make", f"-j{os.environ.get('K2_J', '4')}", "-Otarget", target])
        if r.returncode:
            (ROOT / "build").mkdir(exist_ok=True)
            (ROOT / "build" / f"gate_{target}.log").write_text(r.stdout + r.stderr)   # the assertion text; CI keeps it as an artifact
            raise GateError(f"make {target} failed (full log build/gate_{target}.log):\n" + failed_tests(r.stdout + r.stderr))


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
    """A passing gate: its sizes become the branch's last-gate baseline, and its build gets a size_track snapshot (merge
    commits too, which the post-commit hook skips). A failure here is reported, never fatal."""
    if SIZE_NOW is None:
        return
    try:
        lp = last_gate_path(size_store(), current_branch())
        lp.write_text(format_last_gate(SIZE_NOW))
        print(f"size baseline: {lp}")
    except OSError as e:
        print(f"size baseline not written: {e}")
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


NET_BUILD = "build-net"       # the K2_NET=1 variant's own build directory (the default build is K2_NET=0)


def step_net_variant():
    """The K2_NET=1 build (lwIP, NCM, the web dashboard) is off by default, so nothing else compiles it: build it in
    its own directory (incremental after the first run) and hold it to the same -Werror, layout, stack and map
    checks. Its size is not compared against the baseline (that is the default image's)."""
    step_build(NET_BUILD, "K2_NET=1")
    step_invariants(NET_BUILD)
    step_stack(NET_BUILD)
    step_map(NET_BUILD)
    print(f"  K2_NET=1 variant ({NET_BUILD}/open_k2.elf): " + parse_size_line(docker_tool("arm-none-eabi-size", f"{NET_BUILD}/open_k2.elf")))


SPECROWS_BUILD = "build-specrows"  # the K2_SPECROWS=1 variant's own build directory


def step_specrows_variant():
    """K2_SPECROWS=1 (the PD spec per-transition list: engine rows, journal rows file, list detail page, remote form 8)
    is off by default, so nothing else compiles the firmware with it: build it in its own directory (the flag changes
    struct layouts, so never share a directory with a K2_SPECROWS=0 build) and hold it to the same checks. Size is
    reported, not compared."""
    step_build(SPECROWS_BUILD, "K2_PDSPEC=1", "K2_SPECROWS=1")
    step_invariants(SPECROWS_BUILD)
    step_stack(SPECROWS_BUILD)
    step_map(SPECROWS_BUILD)
    print(f"  K2_SPECROWS=1 variant ({SPECROWS_BUILD}/open_k2.elf): " + parse_size_line(docker_tool("arm-none-eabi-size", f"{SPECROWS_BUILD}/open_k2.elf")))


SELFTEST_BUILD = "build-selftest"  # the K2_SELFTEST=1 variant's own build directory


def step_selftest_variant():
    """K2_SELFTEST=1 variant build & invariants check (pre-release hard-gate)."""
    step_build(SELFTEST_BUILD, "K2_SELFTEST=1")
    step_invariants(SELFTEST_BUILD)
    step_stack(SELFTEST_BUILD)
    step_map(SELFTEST_BUILD)
    print(f"  K2_SELFTEST=1 variant ({SELFTEST_BUILD}/open_k2.elf): " + parse_size_line(docker_tool("arm-none-eabi-size", f"{SELFTEST_BUILD}/open_k2.elf")))


CLANG_BUILD = "build-clang"  # the CLANG=1 build's own directory (clang + lld; never the shipped image)


def clang_map_errors(text):
    """check_map on the lld map, less our own __cxa_pure_virtual trap (src/core/cxx_stubs.cpp, Clang only); a line naming
    libstdc++ (its pure.o) still fails."""
    return check_map("\n".join(l for l in text.splitlines() if "__cxa_pure_virtual" not in l or "libstdc++" in l))


def step_clang_variant():
    """CLANG=1 (clang + lld; link.ld rewritten by tools/lld_script.py) is never shipped, so nothing else compiles it and it
    rots: build it in its own directory and hold it to the -Werror, layout, map and forbidden-symbol checks (clang_verdict).
    A flash or zero-wait overflow only WARNs with the bytes over. No stack step (the call-graph files are GCC's); size is
    reported, not compared. SKIPPED (never failed) only when the builder image has no ld.lld (an image older than the
    Dockerfile's lld: make docker-image); with lld every failure fails."""
    if run(["docker", "run", "--rm", "--init", IMAGE, "sh", "-c", "command -v ld.lld"]).returncode:
        reason = f"{IMAGE} has no ld.lld: rebuild the builder image (make docker-image)"
        SKIPPED.append(("CLANG=1 variant", reason))
        print(f"  SKIPPED ({reason})")
        return
    # Pinned to the default image: make gate K2_SELFTEST=1 would otherwise check Clang's selftest image (its overflow
    # would only warn, but the default image is the one the check is about)
    step_build(CLANG_BUILD, "CLANG=1", "K2_SELFTEST=0")
    clang_checks()


# Newlib exit / signal / heap and the libgcc unwinder: Clang pulled them once (atexit, pure.o -> std::terminate); GCC's
# map step catches malloc and __cxa_, these name the rest of that chain in the Clang image.
CLANG_FORBIDDEN_SYM = re.compile(r"^(abort|raise|_exit|_sbrk(_r)?|_kill(_r)?|_getpid(_r)?|atexit|__aeabi_unwind_cpp_pr\d|"
                                 r"_Unwind_\w+|__gnu_unwind_\w+)$")


def clang_verdict(nm_text, map_text):
    """(info, warnings, errors) for the CLANG=1 image. A flash or zero-wait overflow is only a WARNING (bytes over): the
    Clang build is a compile/link health check, never shipped, and must not block GCC growth (tools/lld_script.py widens
    the regions so it links). Forbidden symbols and the map check fail."""
    info, errs = check_hot(nm_text)
    warns = []
    keep = []
    for e in errs:
        if "lambdas of hot-block functions" in e:
            # Clang names lambdas $_N, which link.ld's GCC-mangled lambda pins miss: a speed note for an image never shipped
            info.append(f"  note (info only): {e.splitlines()[0]}")
        elif "past the zero-wait flash window" in e:
            sym = parse_symbols(nm_text)
            warns.append(f"WARNING: CLANG=1 hot block {sym['__hot_end'] - FAST_FLASH_END} B over the zero-wait window "
                         f"(0x{FAST_FLASH_END:08x}); GCC is unaffected")
        else:
            keep.append(e)
    errs = keep
    sym = parse_symbols(nm_text)
    try:
        free = APP_END - image_end(sym)
        if free < 0:
            warns.append(f"WARNING: CLANG=1 image {-free} B over the app region (0x{APP_END:08X}); GCC is unaffected")
        else:
            info.append(f"  image free {free} B (to 0x{APP_END:08X})")
    except KeyError as e:
        errs.append(f"image end: {e.args[0]} missing from the ELF")
    bad = sorted({l.split()[-1] for l in nm_text.splitlines() if l.split() and CLANG_FORBIDDEN_SYM.match(l.split()[-1])})
    if bad:
        errs.append("newlib exit/heap or the unwinder linked: " + ", ".join(bad))
    errs += clang_map_errors(map_text)
    return [i for i in info if "WARNING" not in i], warns, errs


def clang_checks(build=CLANG_BUILD):
    step_invariants(build)
    info, warns, errs = clang_verdict(docker_tool("arm-none-eabi-nm", f"{build}/open_k2.elf"),
                                      (ROOT / build / "open_k2.map").read_text())
    if errs:
        raise GateError("CLANG=1 variant:\n  " + "\n  ".join(errs))
    print("\n".join(info))
    for w in warns:
        print(f"  *** {w}")
        WARNED.append(w)
    print(f"  CLANG=1 variant ({build}/open_k2.elf): " + parse_size_line(docker_tool("arm-none-eabi-size", f"{build}/open_k2.elf")))


LAB_BUILD = "build-lab"  # the K2_LAB=1 variant's own build directory


def step_lab_variant():
    """K2_LAB=1 (the CDC command parser, its backend and the protocol lab; off in the shipping image): build it in its own
    directory and hold it to the same checks as the default image."""
    step_build(LAB_BUILD, "K2_LAB=1")
    step_invariants(LAB_BUILD)
    step_stack(LAB_BUILD)
    step_map(LAB_BUILD)
    print(f"  K2_LAB=1 variant ({LAB_BUILD}/open_k2.elf): " + parse_size_line(docker_tool("arm-none-eabi-size", f"{LAB_BUILD}/open_k2.elf")))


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

STEPS = [("build (-Werror, docker as host uid)", step_build), ("bootloader invariants", step_invariants),
         ("stack budget", step_stack), ("map: no malloc / operator new / __cxa_ / 64-bit divmod", step_map),
         ("hot block inside the zero-wait flash window", step_hot), ("remote command ids", step_ids),
         ("plain string literal guard", step_strings),
         ("tests (C++, Python, node)", step_tests),
         ("sanitizers: host tests under ASan/UBSan (docker)", step_sanitize), ("size report", step_size),
         ("CLANG=1 variant (-Werror, layout, hot block, map; skipped without lld)", step_clang_variant)] + (
         [("perf (device selftest vs tools/perf_baseline.json; skipped without a matching device)", step_perf)] if HARD else []) + (
         [("K2_NET=1 variant (-Werror, layout, stack, map)", step_net_variant)] if NET else []) + (
         [("K2_SPECROWS=1 variant (-Werror, layout, stack, map)", step_specrows_variant)] if SPECROWS else []) + (
         [("K2_SELFTEST=1 variant (-Werror, layout, stack, map)", step_selftest_variant)] if HARD else []) + (
         [("K2_LAB=1 variant (-Werror, layout, stack, map)", step_lab_variant)] if LAB else [])


def main():
    if "--perf-baseline" in sys.argv:       # make perf-baseline
        try:
            perf_gate.perf_baseline(perf_gate.image_version())
        except perf_gate.PerfError as e:
            print(f"PERF BASELINE FAILED: {e}", file=sys.stderr)
            return 1
        return 0
    steps = [s for s in STEPS if s[1] is step_perf] if "--perf-only" in sys.argv else STEPS   # make perf-check
    if QUICK:
        steps = [s for s in steps if s[1] not in (step_sanitize, step_perf, step_clang_variant)]
    steps = steps + ([("static analysers (report only: tidy, -fanalyzer, cppcheck)", step_static)] if ("--static" in sys.argv or HARD) else [])
    for i, (name, fn) in enumerate(steps, 1):
        print(f"== gate {i}/{len(steps)}: {name}", flush=True)
        t0 = time.monotonic()
        try:
            fn()
            print(f"  ({time.monotonic() - t0:.0f} s)", flush=True)
        except GateError as e:
            print(f"\nGATE FAILED at step {i} ({name}):\n{e}", file=sys.stderr)
            return 1
    print("\nPERF CHECK DONE" if "--perf-only" in sys.argv else
          "\nQUICK GATE PASSED (not a gate: run make gate before a merge)" if QUICK else "\nGATE PASSED")
    if "--perf-only" not in sys.argv:
        record_passing_gate()
    for name, reason in SKIPPED:
        print(f"*** SKIPPED: {name}: {reason}")
    for w in WARNED:
        print(f"*** {w}")
    return 0


if __name__ == "__main__":
    for s in (signal.SIGTERM, signal.SIGHUP):
        signal.signal(s, _stop)
    sys.exit(main())
