#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Full-spectrum firmware auditor (Flash, Stack, RAM/Static, Performance) via Gemini Decision 2.

Combines deterministic ELF/build telemetry (``readelf``, ``llvm-nm``, ``size_report.py``
TSVs, ``stack_depth.py`` call graphs, ``zw_hot.txt``, ``perf_baseline.json``) with source
slice extraction and evaluates domain-specific ``noul`` / ``choice`` / ``score`` rubrics
through ``gemini-decision-2`` (Decisions API) to produce a complete optimization report.

Usage:
    python3 tools/decision_audit.py --dry-run
    GEMINI_API_KEY=... python3 tools/decision_audit.py
    GEMINI_API_KEY=... python3 tools/decision_audit.py --domains flash,ram,perf --top 20 --ram-top 15 --perf-top 15
"""
from __future__ import annotations

import argparse
import concurrent.futures
import dataclasses
import json
import os
import re
import subprocess
import sys
import urllib.error
import urllib.request
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_MODEL = "gemini-decision-2"
DECISIONS_URL = "https://generativelanguage.googleapis.com/v1beta/decisions"
INPUT_COST_PER_M = 0.10

FLASH_BASE = 0x08003800
FLASH_END = 0x080CB000
ZW_LIMIT = 0x08040000
RAM_BASE = 0x20000000
RAM_TOP = 0x20018000
STATE_4KB_LIMIT = 4096
FRAME_WARN_BYTES = 768

sys.path.insert(0, str(Path(__file__).resolve().parent))
import stack_depth  # noqa: E402

SOURCE_PREFIXES = ("src/", "include/k2/")
CLONE_RE = re.compile(r"\s*\[clone [^\]]*\]")
NM_LINE_RE = re.compile(r"^([0-9a-f]+)\s+([0-9a-f]+)\s+(\w)\s+(.*?)(?:\t(\S+?):(\d+))?$")
READELF_SEC_RE = re.compile(r"^\s*\[\s*\d+\]\s+(\S+)\s+\S+\s+([0-9a-f]+)\s+[0-9a-f]+\s+([0-9a-f]+)")

FLASH_STACK_QUESTIONS: dict[str, dict[str, Any]] = {
    "duplicated_branches": {
        "type": "noul",
        "instructions": (
            "Does this function duplicate non-trivial logic across if/else or switch arms "
            "that could be collapsed into a lookup table or shared parameterized helper?"
        ),
    },
    "unrolled_table_candidate": {
        "type": "noul",
        "instructions": (
            "Does this function construct data, format labels, or dispatch variants procedurally "
            "where a constexpr table or compact descriptor array would be much smaller?"
        ),
    },
    "large_stack_locals": {
        "type": "noul",
        "instructions": (
            "Does this function declare large local buffers/arrays/structs (>64 B) on the stack "
            "inside a path that makes further calls (a candidate to split noinline or lease k2::scratch)?"
        ),
    },
    "by_value_large_struct": {
        "type": "noul",
        "instructions": (
            "Does this function pass or copy non-trivial structs by value (instead of const&) "
            "or hold redundant copies of large objects on the stack?"
        ),
    },
    "heavy_template_or_std": {
        "type": "noul",
        "instructions": (
            "Is flash size likely inflated by template instantiations, std:: algorithms/containers, "
            "or header helpers inlined repeatedly into this function?"
        ),
    },
    "loose_globals_literal_pool": {
        "type": "noul",
        "instructions": (
            "Does the code reference multiple loose module globals or scattered constants/strings "
            "that inflate ARM Thumb literal pools instead of one constinit State struct?"
        ),
    },
    "noinline_cold_split": {
        "type": "noul",
        "instructions": (
            "Does this function mix a small fast/hot or common path with cold error, logging, "
            "UI-paint, or setup branches that should be split into a [[gnu::noinline]] helper?"
        ),
    },
    "page_local_reimplementation": {
        "type": "noul",
        "instructions": (
            "If this is UI/page/remote code, does it duplicate formatting, list/card layout, "
            "or wire boilerplate that could reuse a shared kit or table helper?"
        ),
    },
    "primary_driver": {
        "type": "choice",
        "instructions": "What is the primary driver of flash size or stack depth in this function?",
        "criteria": {
            "duplicated_branches_or_dispatch": "Repeated branch/switch/handler logic across similar cases.",
            "procedural_instead_of_table": "Code building menus, descriptors, or constants that belong in a constexpr table.",
            "inlined_or_template_bloat": "Heavy inlining, template/span/lambda cloning, or multi-site helper expansion.",
            "large_stack_or_copies": "Large local buffers/arrays or by-value struct copies inflating stack frame depth.",
            "dense_state_machine": "Inherently complex protocol, hardware state machine, or dispatcher with little fat.",
        },
    },
    "flash_roi": {
        "type": "score",
        "instructions": "Rate expected flash (ROM) byte savings ROI from refactoring this function.",
        "criteria": [
            "0: Minimal (<64 B) or already compact state machine",
            "1: Small (64-192 B)",
            "2: Moderate (192-512 B)",
            "3: High (>512 B via table-driving, helper sharing, or deduplication)",
        ],
    },
    "stack_ram_roi": {
        "type": "score",
        "instructions": "Rate expected PSP stack or .bss/.data RAM savings ROI from refactoring this function.",
        "criteria": [
            "0: Minimal (<32 B)",
            "1: Small (32-96 B)",
            "2: Moderate (96-256 B)",
            "3: High (>256 B via const&, k2::scratch, or noinline cold split)",
        ],
    },
    "refactor_safety": {
        "type": "score",
        "instructions": (
            "Rate how safe refactoring this function is on bare-metal Cortex-M4F "
            "(considering USB-PD deadlines, FUSB302 Auto-CRC/Hard Reset quirks, and ISR timing)."
        ),
        "criteria": [
            "0: High risk (ISR, PD wire timing, Auto-CRC/Hard Reset, or ADC/VOOC fast path)",
            "1: Medium risk (session state machine or shared UI/driver boundary)",
            "2: Low risk (cold UI paint, remote handler, planning, or formatting logic)",
        ],
    },
}

RAM_QUESTIONS: dict[str, dict[str, Any]] = {
    "transient_scratch_candidate": {
        "type": "noul",
        "instructions": (
            "Is any large buffer or array inside this static object only needed during one action, "
            "save/load, render, or test stage (a candidate to move into k2::scratch or stack)?"
        ),
    },
    "oversized_buffers_or_padding": {
        "type": "noul",
        "instructions": (
            "Does this struct/array contain oversized capacities, wider integer types than needed, "
            "poor field alignment/padding, or redundant shadow copies?"
        ),
    },
    "state_exceeds_4kb_offset": {
        "type": "noul",
        "instructions": (
            "Does this module State struct exceed ~4 KB or place large arrays before hot small flags/scalars, "
            "forcing extra Thumb-2 base-address arithmetic instead of single-ldr offsets?"
        ),
    },
    "accidental_data_init": {
        "type": "noul",
        "instructions": (
            "If this mutable object has non-zero initializers (or omits constinit zero-init), "
            "could it move from .data into zero-initialized .bss or const .rodata?"
        ),
    },
    "overlay_sharing_candidate": {
        "type": "noul",
        "instructions": (
            "Is this buffer tied to one mutually exclusive USB/device mode or tool stage "
            "that could share RAM in the link.ld OVERLAY or page/mode arena?"
        ),
    },
    "rodata_compressible_or_dedup": {
        "type": "noul",
        "instructions": (
            "If this is a read-only table/font/descriptor in flash, does it waste flash through wide entries, "
            "unpacked strings, or duplicated constants that could be compacted?"
        ),
    },
    "primary_ram_driver": {
        "type": "choice",
        "instructions": "What is the primary cause of static RAM or .rodata footprint here?",
        "criteria": {
            "large_persistent_ring_or_cache": "Fixed ring buffer, framebuffer, DMA buffer, or cache kept live across ticks.",
            "transient_buffer_kept_static": "Temporary/modal buffer kept in .bss instead of k2::scratch or OVERLAY.",
            "wide_struct_or_shadow_copies": "Oversized fields, duplicate structs, or uncompacted arrays inside State/Ui.",
            "rodata_table_or_asset": "Read-only bitmap/font/protocol descriptor table in flash.",
            "minimal_hardware_backing": "Tightly sized hardware/protocol state with little slack.",
        },
    },
    "ram_savings_roi": {
        "type": "score",
        "instructions": "Rate expected .bss / .noinit / .data RAM savings ROI (which directly grows PSP stack headroom).",
        "criteria": [
            "0: Minimal (<64 B)",
            "1: Small (64-256 B)",
            "2: Moderate (256-1024 B)",
            "3: High (>1024 B via scratch lease, OVERLAY, shrinking ring/struct, or State field packing)",
        ],
    },
    "flash_rodata_roi": {
        "type": "score",
        "instructions": "Rate secondary Flash (.rodata or ldr literal-pool) ROI from compacting or reordering this object.",
        "criteria": [
            "0: Minimal (<64 B)",
            "1: Small (64-256 B)",
            "2: Moderate (256-1024 B)",
            "3: High (>1024 B)",
        ],
    },
    "refactor_safety": {
        "type": "score",
        "instructions": "Rate how safe modifying this static object's layout or lifetime is (considering DMA/ISR/persistence).",
        "criteria": [
            "0: High risk (DMA target, ISR shared buffer, .noinit retention, or cross-module ABI)",
            "1: Medium risk (module State accessed across poll/timers)",
            "2: Low risk (cold tool buffer, UI page buffer, or single-owner descriptor)",
        ],
    },
}

PERF_QUESTIONS: dict[str, dict[str, Any]] = {
    "cold_code_in_hot_fn": {
        "type": "noul",
        "instructions": (
            "Does this hot or zero-wait-pinned function inline cold logging, formatting, UI, init, "
            "or rare error recovery branches that bloat the zero-wait window (<0x08040000)?"
        ),
    },
    "redundant_per_tick_work": {
        "type": "noul",
        "instructions": (
            "Does this hot poll/tick/update function recompute hashes/UI strings/telemetry unconditionally "
            "every iteration instead of gating on dirty flags, edge changes, or dividers?"
        ),
    },
    "blocking_or_busy_wait": {
        "type": "noul",
        "instructions": (
            "Does this function perform busy-waits, synchronous bit-bang/I2C retries, or unbounded loops "
            "that risk stalling USB-PD response deadlines (~25 ms) or SysTick/ISR latency?"
        ),
    },
    "expensive_math_or_div": {
        "type": "noul",
        "instructions": (
            "Does this hot path perform avoidable division/modulo, un-hoisted float conversions, "
            "or repeated multi-word arithmetic that could use shifts, reciprocals, or math_opt.hpp?"
        ),
    },
    "state_or_literal_reload": {
        "type": "noul",
        "instructions": (
            "Does this function reload scattered globals, literal-pool constants, or >4 KB State offsets "
            "repeatedly inside loops instead of caching locals or keeping hot fields first?"
        ),
    },
    "zw_split_candidate": {
        "type": "noul",
        "instructions": (
            "If this function sits near/past 0x08040000 or consumes large zero-wait bytes, "
            "could splitting a tiny hot fast-path from a [[gnu::noinline]] slow path save cycles or ZW space?"
        ),
    },
    "primary_perf_driver": {
        "type": "choice",
        "instructions": "What is the main performance or zero-wait bottleneck in this function?",
        "criteria": {
            "zw_bloat_from_cold_branches": "Cold paths inflating a hot/pinned function and pushing siblings into 3.3x wait-state flash.",
            "per_tick_recomputation": "Unconditional polling, formatting, or redraw checks running every loop pass.",
            "bus_io_or_wait_loop": "Synchronous I2C/SPI/bit-bang waits or polling loops dominating execution time.",
            "scalar_math_or_mem_access": "Division, float conversion, struct copies, or scattered global/literal-pool loads.",
            "already_tight_hot_path": "Lean zero-wait routine with minimal avoidable cycle overhead.",
        },
    },
    "perf_cycles_roi": {
        "type": "score",
        "instructions": "Rate expected CPU cycle / deadline-margin improvement ROI on Cortex-M4F.",
        "criteria": [
            "0: Minimal (already tight / I/O bound)",
            "1: Small (minor loop/branch cleanup)",
            "2: Moderate (noticeable tick/ISR/parse speedup or dirty-gating win)",
            "3: High (eliminates wait-state penalty, hot-loop blocking, or repeated heavy work)",
        ],
    },
    "zw_window_relief_roi": {
        "type": "score",
        "instructions": "Rate expected zero-wait window (<0x08040000) byte relief from splitting/shrinking this function.",
        "criteria": [
            "0: Minimal (<64 B)",
            "1: Small (64-256 B)",
            "2: Moderate (256-1024 B)",
            "3: High (>1024 B freed inside <0x08040000 or pulls spilled hot code back zero-wait)",
        ],
    },
    "refactor_safety": {
        "type": "score",
        "instructions": "Rate how safe optimizing this routine is with respect to PD/VOOC/I2C/USB timing contracts.",
        "criteria": [
            "0: High risk (ISR / bit-bang / Auto-CRC / calibrated delay timing)",
            "1: Medium risk (PD/fastcharge state machine or FUSB302 polling)",
            "2: Low risk (cold split, caching invariants, or UI tick gating)",
        ],
    },
}


@dataclasses.dataclass
class Hotspot:
    name: str
    flash_bytes: int
    stack_bytes: int
    source_path: str
    line: int
    elf_addr: int = 0
    in_zw: bool | None = None
    on_main_chain: bool = False
    on_isr_chain: bool = False
    inlined_from: list[tuple[str, int]] = dataclasses.field(default_factory=list)
    score: float = 0.0
    snippet: str = ""


@dataclasses.dataclass
class RamObject:
    name: str
    size_bytes: int
    addr: int
    section: str  # .data, OVERLAY, .bss, .noinit, .rodata
    source_path: str
    line: int
    exceeds_4kb: bool = False
    snippet: str = ""


@dataclasses.dataclass
class PerfTarget:
    name: str
    mangled: str
    zw_kind: str  # P, H, or ""
    heat: float
    zw_recorded_bytes: int
    elf_bytes: int
    elf_addr: int
    spilled_zw: bool
    source_path: str
    line: int
    inlined_from: list[tuple[str, int]] = dataclasses.field(default_factory=list)
    score: float = 0.0
    snippet: str = ""


def normalize_sym(name: str) -> str:
    """Normalize demangled symbol name so functions.tsv and stack_depth entries match."""
    s = CLONE_RE.sub("", name).strip()
    s = s.replace("(anonymous namespace)::", "")
    s = re.sub(r"std::span<([^>]*?), 4294967295u>", r"span<\1>", s)
    return s


def rel_workspace_path(path: str | None) -> str:
    if not path:
        return ""
    if path.startswith("/workspace/"):
        return path[len("/workspace/") :]
    root_prefix = str(ROOT) + "/"
    if path.startswith(root_prefix):
        return path[len(root_prefix) :]
    return path


def latest_functions_tsv(root: Path = ROOT) -> Path | None:
    """Find newest runs/size/*/functions.tsv by modification time."""
    size_dir = root / "runs" / "size"
    if not size_dir.is_dir():
        return None
    cands = sorted(size_dir.glob("*/functions.tsv"), key=lambda p: p.stat().st_mtime, reverse=True)
    return cands[0] if cands else None


def parse_functions_tsv(tsv_path: Path) -> list[Hotspot]:
    """Parse functions.tsv generated by tools/size_report.py."""
    out: dict[str, Hotspot] = {}
    for ln in tsv_path.read_text(errors="replace").splitlines():
        parts = ln.split("\t")
        if len(parts) < 4 or parts[0] == "size":
            continue
        size = int(parts[0])
        raw_name = parts[2]
        src = parts[3]
        if ":" in src:
            path, line_s = src.rsplit(":", 1)
            line = int(line_s) if line_s.isdigit() else 0
        else:
            path, line = src, 0
        if not path.startswith(SOURCE_PREFIXES):
            continue
        key = normalize_sym(raw_name)
        prev = out.get(key)
        if prev is None:
            out[key] = Hotspot(
                name=CLONE_RE.sub("", raw_name),
                flash_bytes=size,
                stack_bytes=0,
                source_path=path,
                line=line,
            )
        else:
            prev.flash_bytes += size
    return list(out.values())


def parse_inline_tsv(inline_path: Path) -> dict[str, list[tuple[str, int]]]:
    """Parse optional inline.tsv generated by tools/size_report.py (full mode)."""
    out: dict[str, list[tuple[str, int]]] = {}
    if not inline_path.is_file():
        return out
    for ln in inline_path.read_text(errors="replace").splitlines():
        parts = ln.split("\t")
        if len(parts) < 4 or parts[0] == "function":
            continue
        key = normalize_sym(parts[0])
        out.setdefault(key, []).append((parts[2], int(parts[3])))
    for key in out:
        out[key].sort(key=lambda x: -x[1])
    return out


def parse_readelf_sections(text: str) -> dict[str, tuple[int, int]]:
    """Parse ``readelf -S -W`` output into {section_name: (addr, size)}."""
    secs: dict[str, tuple[int, int]] = {}
    for ln in text.splitlines():
        m = READELF_SEC_RE.match(ln)
        if m:
            secs[m.group(1)] = (int(m.group(2), 16), int(m.group(3), 16))
    return secs


def parse_llvm_nm(text: str) -> list[dict[str, Any]]:
    """Parse ``llvm-nm -S [-C] [-l]`` lines."""
    out: list[dict[str, Any]] = []
    for ln in text.splitlines():
        m = NM_LINE_RE.match(ln)
        if not m:
            continue
        addr_s, size_s, kind, name, path, line_s = m.groups()
        out.append(
            {
                "addr": int(addr_s, 16),
                "size": int(size_s, 16),
                "kind": kind,
                "name": name,
                "path": rel_workspace_path(path),
                "line": int(line_s) if line_s else 0,
            }
        )
    return out


def run_host_elf_tools(elf_path: Path) -> tuple[dict[str, tuple[int, int]], list[dict[str, Any]], dict[str, tuple[int, int]]]:
    """Inspect ELF sections and symbols quickly on host via readelf + llvm-nm."""
    if not elf_path.is_file():
        return {}, [], {}
    re_out = subprocess.run(["readelf", "-S", "-W", str(elf_path)], capture_output=True, text=True, errors="replace")
    secs = parse_readelf_sections(re_out.stdout) if re_out.returncode == 0 else {}
    nm_c = subprocess.run(["llvm-nm", "-S", "-C", "-l", str(elf_path)], capture_output=True, text=True, errors="replace")
    syms = parse_llvm_nm(nm_c.stdout) if nm_c.returncode == 0 else []
    nm_m = subprocess.run(["llvm-nm", "-S", str(elf_path)], capture_output=True, text=True, errors="replace")
    mangled: dict[str, tuple[int, int]] = {}
    if nm_m.returncode == 0:
        for row in parse_llvm_nm(nm_m.stdout):
            if row["kind"] in "TtWw" and FLASH_BASE <= row["addr"] < FLASH_END and row["size"] > 0:
                base = row["name"].split(".")[0]
                addr, sz = mangled.get(base, (row["addr"], 0))
                # Track earliest address and summed size for LTO clones.
                mangled[base] = (min(addr, row["addr"]), sz + row["size"])
    return secs, syms, mangled


def parse_zw_hot(zw_path: Path) -> list[dict[str, Any]]:
    """Parse tools/zw_hot.txt entries: P/H, heat, recorded bytes, mangled symbol."""
    if not zw_path.is_file():
        return []
    out: list[dict[str, Any]] = []
    for ln in zw_path.read_text(errors="replace").splitlines():
        ln = ln.strip()
        if not ln or ln.startswith("#"):
            continue
        parts = ln.split(None, 3)
        if len(parts) < 4 or parts[0] not in ("P", "H"):
            continue
        out.append({"kind": parts[0], "heat": float(parts[1]), "bytes": int(parts[2]), "mangled": parts[3]})
    return out


def collect_stack_info(build_dir: str = "build", root: Path = ROOT) -> dict[str, Any]:
    """Collect stack budget, frame sizes, worst chains, and unresolved/dynamic warnings."""
    cg_dir = root / build_dir / "cg"
    files = stack_depth.ci_files([str(cg_dir)], str(root / build_dir))
    if not files:
        return {"frames": {}, "main_chain": set(), "isr_chain": set(), "main_bytes": 0, "isr_nested": 0, "top_frames": []}
    g = stack_depth.Graph(*stack_depth.load_text(p.read_text(errors="replace") for p in files), resolve=True)
    tiers, vectored, tier_errs = stack_depth.source_tiers()
    res = stack_depth.analyze(g, stack_depth.MAIN_ROOT, None, tiers)

    frames: dict[str, int] = {}
    for raw, fbytes in g.frame.items():
        if not fbytes:
            continue
        key = normalize_sym(g.dm.get(raw, raw))
        if fbytes > frames.get(key, 0):
            frames[key] = fbytes

    main_bytes, main_raw_chain = res["main"]
    main_chain = {normalize_sym(g.dm.get(n, n)) for n in main_raw_chain}
    isr_chain: set[str] = set()
    isr_depths: dict[str, int] = {}
    for r, (dd, ch) in res["isr"].items():
        isr_depths[r] = dd
        isr_chain.update(normalize_sym(g.dm.get(n, n)) for n in ch)

    top_frames = sorted(((f, g.dm.get(n, n)) for n, f in g.frame.items() if f), reverse=True)[:15]
    unresolved_on_chain = [g.dm.get(n, n) for n in main_raw_chain if n in g.unresolved]
    dynamic_frames = sorted(g.dm.get(n, n) for n, k in g.kind.items() if k != "static")
    return {
        "frames": frames,
        "main_chain": main_chain,
        "isr_chain": isr_chain,
        "main_bytes": main_bytes,
        "isr_nested": res["isr_nested"],
        "isr_depths": isr_depths,
        "top_frames": top_frames,
        "unresolved_on_chain": unresolved_on_chain,
        "dynamic_frames": dynamic_frames,
        "tier_errs": tier_errs + stack_depth.check_tiers(g, tiers, vectored),
        "main_chain_detail": stack_depth.Graph.describe(g, main_raw_chain, 12),
    }


def collect_system_telemetry(
    secs: dict[str, tuple[int, int]],
    syms: list[dict[str, Any]],
    mangled: dict[str, tuple[int, int]],
    stack_info: dict[str, Any],
    zw_entries: list[dict[str, Any]],
    perf_baseline_path: Path,
) -> dict[str, Any]:
    """Assemble Flash, ZW window, RAM, Stack, and Perf telemetry + deterministic alerts."""
    bounds = {s["name"]: s["addr"] for s in syms if s["name"] in (
        "__hot_start", "__hot_end", "__hot_fill_start", "__hot_fill_end",
        "_sdata", "_edata", "_sbss", "_ebss", "_snoinit", "_enoinit", "_sguard", "_eguard", "_psp_top", "_estack"
    )}
    flash_end = max((a + sz for name, (a, sz) in secs.items() if FLASH_BASE <= a < FLASH_END), default=FLASH_BASE)
    image_used = max(0, flash_end - FLASH_BASE)
    image_free = FLASH_END - flash_end
    hot_start = bounds.get("__hot_start", 0)
    hot_end = bounds.get("__hot_end", 0)
    fill_end = bounds.get("__hot_fill_end", 0)

    psp_size = bounds.get("_psp_top", 0) - bounds.get("_eguard", 0)
    msp_size = bounds.get("_estack", 0) - bounds.get("_psp_top", 0)
    static_ram_end = max(bounds.get("_ebss", 0), bounds.get("_enoinit", 0))
    ram_free_above_static = RAM_TOP - static_ram_end if static_ram_end else 0
    main_bytes = stack_info.get("main_bytes", 0)
    psp_margin = psp_size - (main_bytes + stack_depth.EXC_FRAME) if psp_size and main_bytes else 0

    zw_spills = []
    zw_spill_seen = set()
    zw_kept_heat = 0.0
    zw_spill_heat = 0.0
    for e in zw_entries:
        info = mangled.get(e["mangled"])
        if not info:
            continue
        addr, sz = info
        if addr + sz > ZW_LIMIT:
            zw_spill_heat += e["heat"]
            zw_spill_seen.add(addr)
            zw_spills.append({"mangled": e["mangled"], "kind": e["kind"], "heat": e["heat"], "addr": addr, "bytes": sz})
        else:
            zw_kept_heat += e["heat"]
    if fill_end > ZW_LIMIT:
        for s in syms:
            if ZW_LIMIT <= s["addr"] < fill_end and s["kind"] in "TtWw" and s["size"] > 0 and s["addr"] not in zw_spill_seen:
                zw_spill_seen.add(s["addr"])
                zw_spills.append({"mangled": s["name"], "kind": "K2_HOT", "heat": 0.0, "addr": s["addr"], "bytes": s["size"]})
    zw_spills.sort(key=lambda x: (-x["heat"], -x["bytes"]))

    perf_info: dict[str, Any] = {}
    if perf_baseline_path.is_file():
        pb = json.loads(perf_baseline_path.read_text(errors="replace"))
        checks = pb.get("checks", {})
        gaps = pb.get("zw_gaps", {})
        bad_zw = [
            f"{k} (zw {v.get('zw')}/{v.get('zw_n')})"
            for k, v in checks.items()
            if v.get("zw_n") and v.get("zw", 0) < v.get("zw_n", 0) and k not in gaps
        ]
        perf_info = {
            "version": pb.get("version", "?"),
            "checks_count": len(checks),
            "zw_gaps": gaps,
            "unaccepted_zw_misses": bad_zw,
        }

    alerts: list[str] = []
    if image_free < 4096:
        alerts.append(f"LOW FLASH MARGIN: {image_free} B free to 0x{FLASH_END:08X}")
    if fill_end > ZW_LIMIT:
        alerts.append(f"ZERO-WAIT FILL OVERFLOW: __hot_fill_end=0x{fill_end:08X} ({fill_end - ZW_LIMIT} B past 0x08040000; {len(zw_spills)} hot entries spilled)")
    if psp_size and psp_margin < 1500:
        alerts.append(f"TIGHT PSP MARGIN: {psp_margin} B left after worst main-loop path ({main_bytes} B + 104 B frame in {psp_size} B PSP)")
    for fbytes, fname in stack_info.get("top_frames", []):
        if fbytes >= FRAME_WARN_BYTES:
            alerts.append(f"LARGE STACK FRAME ({fbytes} B / 1024 B limit): {fname}")

    return {
        "flash": {
            "image_used": image_used,
            "image_free": image_free,
            "text_bytes": secs.get(".text", (0, 0))[1],
            "hot_block_bytes": max(0, hot_end - hot_start),
            "hot_block_headroom_to_zw": ZW_LIMIT - hot_end if hot_end else 0,
            "hot_fill_end": fill_end,
            "zw_overflow_bytes": max(0, fill_end - ZW_LIMIT) if fill_end else 0,
        },
        "ram": {
            "data_plus_ramfunc_bytes": secs.get(".data", (0, 0))[1],
            "overlay_sniff_bytes": secs.get(".mode_sniff", (0, 0))[1],
            "overlay_trans_bytes": secs.get(".mode_trans", (0, 0))[1],
            "bss_bytes": secs.get(".bss", (0, 0))[1],
            "noinit_bytes": secs.get(".noinit", (0, 0))[1],
            "free_above_static": ram_free_above_static,
            "psp_size": psp_size,
            "msp_size": msp_size,
            "main_stack_bytes": main_bytes,
            "psp_margin_bytes": psp_margin,
            "isr_nested_bytes": stack_info.get("isr_nested", 0),
        },
        "perf": {
            "zw_entries": len(zw_entries),
            "zw_kept_heat": round(zw_kept_heat, 1),
            "zw_spill_heat": round(zw_spill_heat, 1),
            "zw_spills": zw_spills[:20],
            "baseline": perf_info,
        },
        "alerts": alerts,
    }


def extract_lines_window(file_path: Path, start_line: int, before: int = 4, after: int = 80) -> str:
    """Read a numbered window around a declaration line."""
    if not file_path.is_file() or start_line <= 0:
        return ""
    lines = file_path.read_text(errors="replace").splitlines()
    lo = max(0, start_line - 1 - before)
    hi = min(len(lines), start_line - 1 + after)
    return "\n".join(f"{i + 1:5d}: {lines[i]}" for i in range(lo, hi))


def extract_function_slice(
    file_path: Path, start_line: int, max_lines: int = 200, context_before: int = 6
) -> str:
    """Extract a function body starting near start_line using brace depth tracking."""
    if not file_path.is_file() or start_line <= 0:
        return ""
    lines = file_path.read_text(errors="replace").splitlines()
    idx_start = max(0, start_line - 1)
    if idx_start >= len(lines):
        return ""
    if "{" not in lines[idx_start]:
        for back in range(idx_start - 1, max(-1, idx_start - 8), -1):
            if "{" in lines[back]:
                idx_start = back
                break
            if "}" in lines[back] or ";" in lines[back]:
                break
    idx0 = max(0, idx_start - context_before)

    depth = 0
    seen_brace = False
    end_idx = min(len(lines), idx_start + max_lines)
    in_block_comment = False

    for i in range(idx_start, min(len(lines), idx_start + max_lines)):
        ln = lines[i]
        j = 0
        in_str = False
        str_ch = ""
        while j < len(ln):
            ch = ln[j]
            nxt = ln[j + 1] if j + 1 < len(ln) else ""
            if in_block_comment:
                if ch == "*" and nxt == "/":
                    in_block_comment = False
                    j += 2
                    continue
                j += 1
                continue
            if in_str:
                if ch == "\\" and j + 1 < len(ln):
                    j += 2
                    continue
                if ch == str_ch:
                    in_str = False
                j += 1
                continue
            if ch == "/" and nxt == "/":
                break
            if ch == "/" and nxt == "*":
                in_block_comment = True
                j += 2
                continue
            if ch in ('"', "'"):
                in_str = True
                str_ch = ch
                j += 1
                continue
            if ch == "{":
                depth += 1
                seen_brace = True
            elif ch == "}":
                depth -= 1
                if seen_brace and depth <= 0:
                    end_idx = i + 1
                    break
            j += 1
        if seen_brace and depth <= 0:
            break

    sliced = lines[idx0:end_idx]
    out = [f"{idx0 + k + 1:5d}: {text}" for k, text in enumerate(sliced)]
    if seen_brace and depth > 0 and end_idx < len(lines):
        out.append(f"  ... [truncated at {max_lines} lines from line {start_line}]")
    return "\n".join(out)


def locate_symbol_decl(demangled: str, source_hint: str = "", line_hint: int = 0, root: Path = ROOT) -> tuple[str, int, str]:
    """Locate a RAM/.rodata object's declaration and enclosing struct/class definition."""
    if source_hint and line_hint > 0 and source_hint.startswith(SOURCE_PREFIXES):
        snippet = extract_lines_window(root / source_hint, line_hint, before=20, after=60)
        if snippet:
            return source_hint, line_hint, snippet

    short_ident = normalize_sym(demangled).split("::")[-1]
    parts = [p for p in normalize_sym(demangled).split("::") if p]
    ns_hint = next((p for p in parts[:-1] if p != "k2"), "")

    decl_re = re.compile(rf"\b{re.escape(short_ident)}\b\s*(?:\[|=|;|\{{|\()")
    search_dirs = [root / "src", root / "include" / "k2"]
    candidates: list[tuple[int, str, int, list[str]]] = []
    for base in search_dirs:
        if not base.is_dir():
            continue
        for fp in base.rglob("*"):
            if fp.suffix not in (".cpp", ".hpp", ".h"):
                continue
            rel = rel_workspace_path(str(fp))
            text = fp.read_text(errors="replace")
            if short_ident not in text:
                continue
            lines = text.splitlines()
            for idx, ln in enumerate(lines, 1):
                if decl_re.search(ln) and not ln.lstrip().startswith("//"):
                    score = 0
                    if ns_hint and ns_hint in rel:
                        score += 5
                    if ns_hint and ns_hint in text:
                        score += 3
                    if fp.suffix == ".cpp":
                        score += 1
                    candidates.append((score, rel, idx, lines))
                    break

    if not candidates:
        return source_hint or "-", line_hint, ""

    candidates.sort(key=lambda x: -x[0])
    _, rel, idx, lines = candidates[0]
    lo = max(0, idx - 45)
    hi = min(len(lines), idx + 35)
    win = "\n".join(f"{i + 1:5d}: {lines[i]}" for i in range(lo, hi))
    # If declaration references a State/Ui struct defined nearby or in companion header, include top of struct.
    type_m = re.search(r"([A-Za-z_]\w+)\s+" + re.escape(short_ident) + r"\b", lines[idx - 1])
    if type_m and type_m.group(1) not in ("uint8_t", "uint16_t", "uint32_t", "int", "char", "auto"):
        tname = type_m.group(1)
        t_re = re.compile(rf"\b(?:struct|class)\s+{re.escape(tname)}\b")
        extra = ""
        for scan_rel in (rel, rel.replace("src/", "include/k2/").replace(".cpp", ".hpp")):
            sp = root / scan_rel
            if not sp.is_file():
                continue
            slines = sp.read_text(errors="replace").splitlines()
            for j, sln in enumerate(slines, 1):
                if t_re.search(sln):
                    extra = f"\n=== TYPE DEFINITION ({scan_rel}:{j}) ===\n" + extract_function_slice(sp, j, max_lines=100, context_before=2)
                    break
            if extra:
                break
        win += extra
    return rel, idx, win


def merge_hotspots(
    flash_spots: list[Hotspot],
    frames: dict[str, int],
    main_chain: set[str],
    isr_chain: set[str],
    inlined: dict[str, list[tuple[str, int]]] | None = None,
    sym_addrs: dict[str, tuple[int, int]] | None = None,
    min_flash: int = 800,
    min_frame: int = 128,
) -> list[Hotspot]:
    """Attach stack frame data and prioritize hotspots by combined flash + stack weight."""
    merged: list[Hotspot] = []
    for h in flash_spots:
        key = normalize_sym(h.name)
        h.stack_bytes = frames.get(key, 0)
        h.on_main_chain = key in main_chain
        h.on_isr_chain = key in isr_chain
        if inlined:
            h.inlined_from = [(f, b) for f, b in inlined.get(key, []) if f != h.source_path][:6]
        if sym_addrs and key in sym_addrs:
            addr, _ = sym_addrs[key]
            h.elf_addr = addr
            h.in_zw = addr < ZW_LIMIT
        if h.flash_bytes < min_flash and h.stack_bytes < min_frame:
            continue
        chain_bonus = 1.35 if (h.on_main_chain or h.on_isr_chain) else 1.0
        h.score = (h.flash_bytes + h.stack_bytes * 8.0) * chain_bonus
        merged.append(h)
    merged.sort(key=lambda x: (-x.score, -x.flash_bytes, x.name))
    return merged


def collect_ram_targets(
    secs: dict[str, tuple[int, int]],
    syms: list[dict[str, Any]],
    root: Path = ROOT,
    min_ram: int = 256,
    min_rodata: int = 1024,
) -> list[RamObject]:
    """Extract top .bss, .noinit, .data, OVERLAY, and .rodata symbols with source slices."""
    data_a, data_sz = secs.get(".data", (0, 0))
    sniff_a, sniff_sz = secs.get(".mode_sniff", (0, 0))
    trans_a, trans_sz = secs.get(".mode_trans", (0, 0))
    bss_a, bss_sz = secs.get(".bss", (0, 0))
    noi_a, noi_sz = secs.get(".noinit", (0, 0))
    ov_lo = min(a for a, sz in ((sniff_a, sniff_sz), (trans_a, trans_sz)) if sz > 0) if (sniff_sz or trans_sz) else 0
    ov_hi = max(a + sz for a, sz in ((sniff_a, sniff_sz), (trans_a, trans_sz)) if sz > 0) if (sniff_sz or trans_sz) else 0

    targets: list[RamObject] = []
    seen: set[str] = set()
    for s in syms:
        sz = s["size"]
        addr = s["addr"]
        name = s["name"]
        if sz == 0 or name in seen:
            continue
        sec = ""
        if RAM_BASE <= addr < RAM_TOP:
            if "ram_" in name and data_a <= addr < data_a + data_sz:
                continue  # skip .ramfunc flash-erase code
            if ov_lo and ov_lo <= addr < ov_hi:
                sec = "OVERLAY"
            elif bss_a <= addr < bss_a + bss_sz:
                sec = ".bss"
            elif noi_a <= addr < noi_a + noi_sz:
                sec = ".noinit"
            elif data_a <= addr < data_a + data_sz:
                sec = ".data"
            else:
                continue
            if sz < min_ram:
                continue
        elif FLASH_BASE <= addr < FLASH_END and s["kind"] in "Rr" and sz >= min_rodata:
            sec = ".rodata"
        else:
            continue

        seen.add(name)
        src, ln, snip = locate_symbol_decl(name, s["path"], s["line"], root)
        if sec == ".rodata" and not snip and not s["path"]:
            continue  # skip opaque LTO unnamed tables unless matched in source
        targets.append(
            RamObject(
                name=name,
                size_bytes=sz,
                addr=addr,
                section=sec,
                source_path=src,
                line=ln,
                exceeds_4kb=(sec in (".bss", ".data") and sz > STATE_4KB_LIMIT),
                snippet=snip,
            )
        )
    targets.sort(key=lambda x: (-x.size_bytes, x.name))
    return targets


def collect_perf_targets(
    zw_entries: list[dict[str, Any]],
    mangled_elf: dict[str, tuple[int, int]],
    syms: list[dict[str, Any]],
    fill_end: int = 0,
    inlined: dict[str, list[tuple[str, int]]] | None = None,
    root: Path = ROOT,
) -> list[PerfTarget]:
    """Select hottest and spilled-zero-wait routines from zw_hot.txt + K2_HOT overflow."""
    by_addr: dict[int, dict[str, Any]] = {}
    for s in syms:
        if FLASH_BASE <= s["addr"] < FLASH_END and s["kind"] in "TtWw" and s["path"].startswith(SOURCE_PREFIXES):
            by_addr.setdefault(s["addr"], s)

    targets: list[PerfTarget] = []
    seen: set[str] = set()
    for e in zw_entries:
        info = mangled_elf.get(e["mangled"])
        if not info:
            continue
        addr, sz = info
        sym = by_addr.get(addr)
        if not sym:
            continue
        dname = CLONE_RE.sub("", sym["name"])
        key = normalize_sym(dname)
        if key in seen:
            continue
        seen.add(key)
        spilled = addr + sz > ZW_LIMIT
        if not spilled and e["heat"] <= 0 and sz < 300:
            continue
        inl = [(f, b) for f, b in (inlined or {}).get(key, []) if f != sym["path"]][:6]
        priority = (e["heat"] + 25.0) * (3.0 if spilled else 1.0) + (sz / 100.0)
        targets.append(
            PerfTarget(
                name=dname,
                mangled=e["mangled"],
                zw_kind=e["kind"],
                heat=e["heat"],
                zw_recorded_bytes=e["bytes"],
                elf_bytes=sz,
                elf_addr=addr,
                spilled_zw=spilled,
                source_path=sym["path"],
                line=sym["line"],
                inlined_from=inl,
                score=priority,
            )
        )
    if fill_end > ZW_LIMIT:
        for s in syms:
            if ZW_LIMIT <= s["addr"] < fill_end and s["kind"] in "TtWw" and s["size"] >= 128 and s["path"].startswith(SOURCE_PREFIXES):
                dname = CLONE_RE.sub("", s["name"])
                key = normalize_sym(dname)
                if key in seen:
                    continue
                seen.add(key)
                inl = [(f, b) for f, b in (inlined or {}).get(key, []) if f != s["path"]][:6]
                targets.append(
                    PerfTarget(
                        name=dname,
                        mangled=dname,
                        zw_kind="K2_HOT",
                        heat=0.0,
                        zw_recorded_bytes=0,
                        elf_bytes=s["size"],
                        elf_addr=s["addr"],
                        spilled_zw=True,
                        source_path=s["path"],
                        line=s["line"],
                        inlined_from=inl,
                        score=80.0 + (s["size"] / 50.0),
                    )
                )
    targets.sort(key=lambda x: (-x.score, -x.heat, -x.elf_bytes))
    return targets


def build_flash_stack_payload(h: Hotspot, root: Path = ROOT, max_lines: int = 200) -> str:
    snippet = h.snippet or extract_function_slice(root / h.source_path, h.line, max_lines=max_lines)
    flags = []
    if h.on_main_chain:
        flags.append("ON_WORST_MAIN_STACK_CHAIN")
    if h.on_isr_chain:
        flags.append("ON_ISR_STACK_CHAIN")
    if h.in_zw is False:
        flags.append("WAIT_STATE_FLASH_>=0x08040000")
    flag_s = ", ".join(flags) if flags else "none"
    inlined_s = (
        "\nLTO inlined from other files: " + ", ".join(f"{f} ({b} B)" for f, b in h.inlined_from)
        if h.inlined_from
        else ""
    )
    return (
        f"Target: open-k2-firmware (AT32F403A Cortex-M4F, bare-metal C++23, no heap, -Os)\n"
        f"Domain: Flash & Stack Analysis\n"
        f"Symbol: {h.name}\n"
        f"Location: {h.source_path}:{h.line}\n"
        f"Flash bytes: {h.flash_bytes} B\n"
        f"Stack frame: {h.stack_bytes} B (limit 1024 B)\n"
        f"Flags: {flag_s}{inlined_s}\n\n"
        f"=== C++ SOURCE SLICE ===\n{snippet}\n"
    )


def build_ram_payload(r: RamObject) -> str:
    flags = []
    if r.exceeds_4kb:
        flags.append("EXCEEDS_4KB_SINGLE_LDR_OFFSET")
    if r.section == ".bss":
        flags.append("DIRECTLY_REDUCES_PSP_STACK")
    flag_s = ", ".join(flags) if flags else "none"
    return (
        f"Target: open-k2-firmware (AT32F403A Cortex-M4F, 96 KB total SRAM, PSP shares remainder above .bss/.noinit)\n"
        f"Domain: Static Memory & RAM Analysis\n"
        f"Symbol: {r.name}\n"
        f"Section: {r.section} @ 0x{r.addr:08X}\n"
        f"Static size: {r.size_bytes} B\n"
        f"Location: {r.source_path}:{r.line}\n"
        f"Flags: {flag_s}\n\n"
        f"=== DECLARATION & TYPE CONTEXT ===\n{r.snippet}\n"
    )


def build_perf_payload(p: PerfTarget, root: Path = ROOT, max_lines: int = 180) -> str:
    snippet = p.snippet or extract_function_slice(root / p.source_path, p.line, max_lines=max_lines)
    zw_s = f"SPILLED_WAIT_STATE (0x{p.elf_addr:08X} >= 0x08040000)" if p.spilled_zw else f"zero-wait (0x{p.elf_addr:08X})"
    inl_s = (
        "\nLTO inlined from other files: " + ", ".join(f"{f} ({b} B)" for f, b in p.inlined_from)
        if p.inlined_from
        else ""
    )
    return (
        f"Target: open-k2-firmware (AT32F403A Cortex-M4F, zero-wait flash <0x08040000, wait-state flash ~3.3x slower)\n"
        f"Domain: Performance & Zero-Wait Hot-Path Analysis\n"
        f"Symbol: {p.name}\n"
        f"Location: {p.source_path}:{p.line}\n"
        f"Hot-list class: {p.zw_kind or '-'} | Profile heat: {p.heat:.1f}\n"
        f"ELF size: {p.elf_bytes} B (zw_hot recorded: {p.zw_recorded_bytes} B, delta: {p.elf_bytes - p.zw_recorded_bytes:+d} B)\n"
        f"Placement: {zw_s}{inl_s}\n\n"
        f"=== C++ SOURCE SLICE ===\n{snippet}\n"
    )


def estimate_tokens(text: str) -> int:
    return max(1, (len(text) + 3) // 4)


def parse_decision_response(data: dict[str, Any]) -> dict[str, Any]:
    """Normalize answers from Decisions REST JSON or SDK response dict."""
    answers = data.get("answers", {})
    parsed: dict[str, Any] = {}
    for qid, val in answers.items():
        if "noul" in val:
            parsed[qid] = {"type": "noul", "value": float(val["noul"]), "conf": float(val.get("confidence", 0.0))}
        elif "choice" in val:
            parsed[qid] = {
                "type": "choice",
                "value": val["choice"],
                "conf": float(val.get("confidence", 0.0)),
                "probs": val.get("probabilities", {}),
            }
        elif "score" in val:
            parsed[qid] = {
                "type": "score",
                "value": float(val["score"]),
                "conf": float(val.get("confidence", 0.0)),
                "probs": val.get("probabilities", []),
            }
        else:
            parsed[qid] = {"type": "unknown", "raw": val}
    usage = data.get("usage", {})
    return {
        "answers": parsed,
        "input_tokens": int(usage.get("totalInputTokens", usage.get("total_input_tokens", 0)) or 0),
        "output_tokens": int(usage.get("totalOutputTokens", usage.get("total_output_tokens", 0)) or 0),
    }


def call_decisions_rest(
    payload: str,
    api_key: str,
    model: str = DEFAULT_MODEL,
    questions: dict[str, dict[str, Any]] = FLASH_STACK_QUESTIONS,
    timeout: int = 30,
) -> dict[str, Any]:
    """Invoke POST /v1beta/decisions with stdlib urllib (zero third-party dependencies)."""
    body = json.dumps({"model": model, "input": payload, "questions": questions}).encode("utf-8")
    req = urllib.request.Request(
        DECISIONS_URL,
        data=body,
        headers={"Content-Type": "application/json", "x-goog-api-key": api_key},
        method="POST",
    )
    try:
        with urllib.request.urlopen(req, timeout=timeout) as resp:
            raw = json.loads(resp.read().decode("utf-8"))
    except urllib.error.HTTPError as e:
        err_body = e.read().decode("utf-8", errors="replace")[:400]
        raise RuntimeError(f"Decisions API HTTP {e.code}: {err_body}") from e
    return parse_decision_response(raw)


def rank_findings(results: list[dict[str, Any]]) -> list[dict[str, Any]]:
    """Rank flash+stack findings by expected byte/stack ROI weighted by size and safety."""
    for r in results:
        ans = r["decision"]["answers"]
        flash_roi = ans.get("flash_roi", {}).get("value", 0.0)
        stack_roi = ans.get("stack_ram_roi", {}).get("value", 0.0)
        safety = ans.get("refactor_safety", {}).get("value", 1.0)
        size_factor = (r["flash_bytes"] / 1000.0) + (r["stack_bytes"] / 128.0)
        safety_mult = 0.65 + 0.25 * safety
        r["priority_score"] = round((flash_roi * 1.4 + stack_roi * 1.1) * max(1.0, size_factor) * safety_mult, 2)
    return sorted(results, key=lambda x: (-x["priority_score"], -x["flash_bytes"]))


def rank_ram_findings(results: list[dict[str, Any]]) -> list[dict[str, Any]]:
    """Rank static memory targets by expected RAM + .rodata ROI weighted by byte footprint."""
    for r in results:
        ans = r["decision"]["answers"]
        ram_roi = ans.get("ram_savings_roi", {}).get("value", 0.0)
        ro_roi = ans.get("flash_rodata_roi", {}).get("value", 0.0)
        safety = ans.get("refactor_safety", {}).get("value", 1.0)
        sec_mult = 1.3 if r["section"] in (".bss", ".noinit", ".data") else 0.7
        size_factor = max(1.0, r["size_bytes"] / 1024.0)
        safety_mult = 0.65 + 0.25 * safety
        r["priority_score"] = round((ram_roi * 1.6 * sec_mult + ro_roi * 0.8) * size_factor * safety_mult, 2)
    return sorted(results, key=lambda x: (-x["priority_score"], -x["size_bytes"]))


def rank_perf_findings(results: list[dict[str, Any]]) -> list[dict[str, Any]]:
    """Rank hot-path targets by cycle + zero-wait relief ROI weighted by heat and spill status."""
    for r in results:
        ans = r["decision"]["answers"]
        cyc_roi = ans.get("perf_cycles_roi", {}).get("value", 0.0)
        zw_roi = ans.get("zw_window_relief_roi", {}).get("value", 0.0)
        safety = ans.get("refactor_safety", {}).get("value", 1.0)
        heat_mult = min(5.0, 1.0 + (r["heat"] / 200.0)) * (1.8 if r["spilled_zw"] else 1.0)
        safety_mult = 0.65 + 0.25 * safety
        r["priority_score"] = round((cyc_roi * 1.5 + zw_roi * 1.2) * heat_mult * safety_mult, 2)
    return sorted(results, key=lambda x: (-x["priority_score"], -x["heat"]))


def format_telemetry_section(tel: dict[str, Any], stack_info: dict[str, Any], ram_top: list[RamObject]) -> list[str]:
    """Render deterministic Flash, Hot-Window, RAM, Stack, and Performance baseline summary."""
    fl, rm, pf = tel["flash"], tel["ram"], tel["perf"]
    lines = [
        "## 1. Firmware Telemetry & Resource Snapshot",
        "",
        f"- **Flash Image**: `{fl['image_used']:,} B` used / `817,152 B`, **`{fl['image_free']:,} B` free** to `0x080CB000` (`.text = {fl['text_bytes']:,} B`)",
        f"- **Zero-Wait Window (`< 0x08040000`)**: Hot pins `{fl['hot_block_bytes']:,} B` (`{fl['hot_block_headroom_to_zw']:,} B` before `0x08040000`); fill ends at `0x{fl['hot_fill_end']:08X}` (`{fl['zw_overflow_bytes']:,} B` past `0x08040000`)",
        f"- **Static RAM (`96 KB`)**: `.data+.ramfunc = {rm['data_plus_ramfunc_bytes']:,} B`, `OVERLAY = max({rm['overlay_sniff_bytes']:,}, {rm['overlay_trans_bytes']:,}) B`, `.bss = {rm['bss_bytes']:,} B`, `.noinit = {rm['noinit_bytes']:,} B`, free above static = `{rm['free_above_static']:,} B`",
        f"- **Stacks (`PSP` / `MSP`)**: `PSP = {rm['psp_size']:,} B` (worst main path `{rm['main_stack_bytes']:,} B + 104 B`, **`{rm['psp_margin_bytes']:,} B` margin**); `MSP = {rm['msp_size']:,} B` (nested ISRs `{rm['isr_nested_bytes']:,} B`)",
        f"- **Zero-Wait Heat**: `{pf['zw_entries']}` hot entries (`{pf['zw_kept_heat']}` sampled heat in ZW, `{pf['zw_spill_heat']}` spilled across `{len(pf['zw_spills'])}` entries)",
    ]
    if tel["alerts"]:
        lines += ["", "### Deterministic Alerts"] + [f"- **{a}**" for a in tel["alerts"]]
    if pf["zw_spills"]:
        lines += ["", "### Zero-Wait Spills (`>= 0x08040000`)", "", "| Kind | Heat | Size | Address | Mangled Symbol |", "|---|---:|---:|---|---|"]
        for sp in pf["zw_spills"][:10]:
            lines.append(f"| `{sp['kind']}` | {sp['heat']:.1f} | {sp['bytes']} B | `0x{sp['addr']:08X}` | `{sp['mangled']}` |")
    if ram_top:
        lines += ["", "### Largest Static Memory Consumers", "", "| Size | Section | Address | Location | Symbol |", "|---:|---|---|---|---|"]
        for r in ram_top[:10]:
            warn = " **[>4KB]**" if r.exceeds_4kb else ""
            lines.append(f"| {r.size_bytes} B | `{r.section}` | `0x{r.addr:08X}` | `{r.source_path}:{r.line}` | `{r.name}`{warn} |")
    if stack_info.get("top_frames"):
        lines += ["", "### Largest Stack Frames (`build/cg`)", "", "| Frame | Function |", "|---:|---|"]
        for fbytes, fname in stack_info["top_frames"][:10]:
            lines.append(f"| {fbytes} B | `{fname}` |")
    lines.append("")
    return lines


def format_markdown_report(
    flash_results: list[dict[str, Any]],
    model: str,
    tel: dict[str, Any] | None = None,
    stack_info: dict[str, Any] | None = None,
    ram_objects: list[RamObject] | None = None,
    ram_results: list[dict[str, Any]] | None = None,
    perf_results: list[dict[str, Any]] | None = None,
) -> str:
    """Format full multi-domain report (or backlog table if called standalone)."""
    if tel is None:
        lines = [
            f"# Gemini Decision 2 Optimization Backlog (`{model}`)",
            "",
            "| Rank | Priority | Flash | Stack | Flash ROI | Stack ROI | Safety | Primary Driver | Symbol |",
            "|---:|---:|---:|---:|---:|---:|---:|---|---|",
        ]
        _append_flash_rows(lines, flash_results)
        return "\n".join(lines) + "\n"

    lines = [f"# Full-Spectrum Optimization Audit (`{model}`)", ""]
    lines += format_telemetry_section(tel, stack_info or {}, ram_objects or [])

    if flash_results:
        lines += [
            "## 2. Flash & Stack Optimization Backlog (Decision 2)",
            "",
            "| Rank | Priority | Flash | Stack | Flash ROI | Stack ROI | Safety | Primary Driver | Symbol |",
            "|---:|---:|---:|---:|---:|---:|---:|---|---|",
        ]
        _append_flash_rows(lines, flash_results)
        lines.append("")

    if ram_results:
        lines += [
            "## 3. Static Memory, `.bss`, `.noinit`, `.data` & `.rodata` Audit (Decision 2)",
            "",
            "| Rank | Priority | Size | Section | RAM ROI | Rodata ROI | Safety | Primary Driver | Symbol |",
            "|---:|---:|---:|---|---:|---:|---:|---|---|",
        ]
        for idx, r in enumerate(ram_results, 1):
            ans = r["decision"]["answers"]
            lines.append(
                f"| {idx} | {r['priority_score']:.1f} | {r['size_bytes']} B | `{r['section']}` | "
                f"{ans.get('ram_savings_roi', {}).get('value', 0.0):.2f}/3 | "
                f"{ans.get('flash_rodata_roi', {}).get('value', 0.0):.2f}/3 | "
                f"{ans.get('refactor_safety', {}).get('value', 0.0):.2f}/2 | "
                f"`{ans.get('primary_ram_driver', {}).get('value', '-')}` | `{r['name']}` (`{r['source_path']}:{r['line']}`) |"
            )
            _append_noul_flags(lines, ans, 8)
        lines.append("")

    if perf_results:
        lines += [
            "## 4. Performance & Zero-Wait Hot-Path Audit (Decision 2)",
            "",
            "| Rank | Priority | Heat | ELF Size | ZW Status | Cycles ROI | ZW ROI | Safety | Primary Driver | Symbol |",
            "|---:|---:|---:|---:|---|---:|---:|---:|---|---|",
        ]
        for idx, r in enumerate(perf_results, 1):
            ans = r["decision"]["answers"]
            zw_s = "SPILLED" if r["spilled_zw"] else "zero-wait"
            lines.append(
                f"| {idx} | {r['priority_score']:.1f} | {r['heat']:.1f} | {r['elf_bytes']} B | `{zw_s}` | "
                f"{ans.get('perf_cycles_roi', {}).get('value', 0.0):.2f}/3 | "
                f"{ans.get('zw_window_relief_roi', {}).get('value', 0.0):.2f}/3 | "
                f"{ans.get('refactor_safety', {}).get('value', 0.0):.2f}/2 | "
                f"`{ans.get('primary_perf_driver', {}).get('value', '-')}` | `{r['name']}` (`{r['source_path']}:{r['line']}`) |"
            )
            _append_noul_flags(lines, ans, 9)
        lines.append("")

    return "\n".join(lines) + "\n"


def _append_noul_flags(lines: list[str], ans: dict[str, Any], col_span: int) -> None:
    flagged = [
        f"{k}={v['value']:.2f}"
        for k, v in ans.items()
        if v.get("type") == "noul" and float(v.get("value", 0.0)) >= 0.60
    ]
    if flagged:
        lines.append(f"| " + " | " * (col_span - 2) + f"Flags: {', '.join(flagged)} | |")


def _append_flash_rows(lines: list[str], results: list[dict[str, Any]]) -> None:
    for idx, r in enumerate(results, 1):
        ans = r["decision"]["answers"]
        chain = " [chain]" if (r["on_main_chain"] or r["on_isr_chain"]) else ""
        lines.append(
            f"| {idx} | {r['priority_score']:.1f} | {r['flash_bytes']} B | {r['stack_bytes']} B{chain} | "
            f"{ans.get('flash_roi', {}).get('value', 0.0):.2f}/3 | "
            f"{ans.get('stack_ram_roi', {}).get('value', 0.0):.2f}/3 | "
            f"{ans.get('refactor_safety', {}).get('value', 0.0):.2f}/2 | "
            f"`{ans.get('primary_driver', {}).get('value', '-')}` | `{r['name']}` (`{r['source_path']}:{r['line']}`) |"
        )
        _append_noul_flags(lines, ans, 8)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--tsv", type=Path, help="functions.tsv from tools/size_report.py (defaults to latest in runs/size/)")
    ap.add_argument("--build", default="build", help="build directory containing open_k2.elf and cg/*.ci (default: build)")
    ap.add_argument("--domains", default="all", help="comma-separated subset of flash,ram,perf or 'all' (default: all)")
    ap.add_argument("--top", type=int, default=20, help="flash/stack hotspots to audit (default: 20)")
    ap.add_argument("--ram-top", type=int, default=15, help="static RAM/.rodata objects to audit (default: 15)")
    ap.add_argument("--perf-top", type=int, default=15, help="hot/spilled functions to audit (default: 15)")
    ap.add_argument("--min-flash", type=int, default=800, help="minimum flash bytes when stack is small")
    ap.add_argument("--min-frame", type=int, default=128, help="minimum stack frame bytes when flash is small")
    ap.add_argument("--max-lines", type=int, default=200, help="max source lines per function slice")
    ap.add_argument("--model", default=DEFAULT_MODEL, help=f"Decisions model (default: {DEFAULT_MODEL})")
    ap.add_argument("--workers", type=int, default=4, help="parallel API requests (default: 4)")
    ap.add_argument("--dry-run", action="store_true", help="print full telemetry, targets, and cost estimate without calling API")
    ap.add_argument("--out", type=Path, help="output directory (default: runs/decision-audit)")
    a = ap.parse_args(argv)

    want = {"flash", "ram", "perf"} if a.domains == "all" else {d.strip() for d in a.domains.split(",") if d.strip()}
    elf_path = ROOT / a.build / "open_k2.elf"
    secs, elf_syms, mangled_elf = run_host_elf_tools(elf_path)
    zw_entries = parse_zw_hot(ROOT / "tools" / "zw_hot.txt")
    stack_info = collect_stack_info(a.build, ROOT)
    tel = collect_system_telemetry(secs, elf_syms, mangled_elf, stack_info, zw_entries, ROOT / "tools" / "perf_baseline.json")

    tsv = a.tsv or latest_functions_tsv(ROOT)
    inlined = parse_inline_tsv(tsv.parent / "inline.tsv") if tsv and tsv.is_file() else {}
    sym_addrs = {normalize_sym(s["name"]): (s["addr"], s["size"]) for s in elf_syms if FLASH_BASE <= s["addr"] < FLASH_END and s["kind"] in "TtWw"}

    flash_cands: list[tuple[Hotspot, str, int]] = []
    if "flash" in want:
        spots = parse_functions_tsv(tsv) if tsv and tsv.is_file() else [
            Hotspot(CLONE_RE.sub("", s["name"]), s["size"], 0, s["path"], s["line"])
            for s in elf_syms
            if FLASH_BASE <= s["addr"] < FLASH_END and s["kind"] in "TtWw" and s["path"].startswith(SOURCE_PREFIXES)
        ]
        merged = merge_hotspots(
            spots, stack_info["frames"], stack_info["main_chain"], stack_info["isr_chain"],
            inlined=inlined, sym_addrs=sym_addrs, min_flash=a.min_flash, min_frame=a.min_frame,
        )[: a.top]
        for h in merged:
            pl = build_flash_stack_payload(h, ROOT, max_lines=a.max_lines)
            flash_cands.append((h, pl, estimate_tokens(pl)))

    all_ram = collect_ram_targets(secs, elf_syms, ROOT)
    ram_cands: list[tuple[RamObject, str, int]] = []
    if "ram" in want:
        for r in all_ram[: a.ram_top]:
            pl = build_ram_payload(r)
            ram_cands.append((r, pl, estimate_tokens(pl)))

    perf_cands: list[tuple[PerfTarget, str, int]] = []
    if "perf" in want:
        fill_end = tel["flash"]["hot_fill_end"]
        for p in collect_perf_targets(zw_entries, mangled_elf, elf_syms, fill_end=fill_end, inlined=inlined, root=ROOT)[: a.perf_top]:
            pl = build_perf_payload(p, ROOT, max_lines=a.max_lines)
            perf_cands.append((p, pl, estimate_tokens(pl)))

    total_tok = sum(t for _, _, t in flash_cands) + sum(t for _, _, t in ram_cands) + sum(t for _, _, t in perf_cands)
    est_cost = (total_tok / 1_000_000.0) * INPUT_COST_PER_M
    print("\n".join(format_telemetry_section(tel, stack_info, all_ram)))
    print(f"Selected targets: flash/stack={len(flash_cands)}, ram/static={len(ram_cands)}, perf/hot={len(perf_cands)} (~{total_tok:,} input tokens, est. ${est_cost:.5f}, $0 output)")

    if a.dry_run:
        if flash_cands:
            print("\nFlash/Stack candidates:")
            for i, (h, _, tok) in enumerate(flash_cands, 1):
                print(f"  {i:2d}. {h.flash_bytes:5d} B flash  {h.stack_bytes:4d} B stack  ~{tok:5d} tok  {h.name}")
        if ram_cands:
            print("\nRAM/Static candidates:")
            for i, (r, _, tok) in enumerate(ram_cands, 1):
                print(f"  {i:2d}. {r.size_bytes:5d} B {r.section:7s}  ~{tok:5d} tok  {r.source_path}:{r.line}  {r.name}")
        if perf_cands:
            print("\nPerformance/Hot candidates:")
            for i, (p, _, tok) in enumerate(perf_cands, 1):
                zw = "SPILLED" if p.spilled_zw else "ZW"
                print(f"  {i:2d}. heat={p.heat:7.1f}  {p.elf_bytes:5d} B  {zw:7s}  ~{tok:5d} tok  {p.name}")
        return 0

    api_key = os.environ.get("GEMINI_API_KEY") or os.environ.get("GOOGLE_API_KEY")
    if not api_key:
        print("Set GEMINI_API_KEY (or GOOGLE_API_KEY) to run live Gemini Decision 2 calls, or pass --dry-run.", file=sys.stderr)
        return 2

    def eval_flash(item: tuple[Hotspot, str, int]) -> dict[str, Any]:
        h, pl, tok = item
        return {
            "name": h.name, "source_path": h.source_path, "line": h.line, "flash_bytes": h.flash_bytes,
            "stack_bytes": h.stack_bytes, "on_main_chain": h.on_main_chain, "on_isr_chain": h.on_isr_chain,
            "est_tokens": tok, "decision": call_decisions_rest(pl, api_key=api_key, model=a.model, questions=FLASH_STACK_QUESTIONS),
        }

    def eval_ram(item: tuple[RamObject, str, int]) -> dict[str, Any]:
        r, pl, tok = item
        return {
            "name": r.name, "section": r.section, "addr": r.addr, "size_bytes": r.size_bytes,
            "source_path": r.source_path, "line": r.line, "exceeds_4kb": r.exceeds_4kb,
            "est_tokens": tok, "decision": call_decisions_rest(pl, api_key=api_key, model=a.model, questions=RAM_QUESTIONS),
        }

    def eval_perf(item: tuple[PerfTarget, str, int]) -> dict[str, Any]:
        p, pl, tok = item
        return {
            "name": p.name, "source_path": p.source_path, "line": p.line, "heat": p.heat,
            "elf_bytes": p.elf_bytes, "elf_addr": p.elf_addr, "spilled_zw": p.spilled_zw,
            "est_tokens": tok, "decision": call_decisions_rest(pl, api_key=api_key, model=a.model, questions=PERF_QUESTIONS),
        }

    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, a.workers)) as ex:
        f_fut = [ex.submit(eval_flash, it) for it in flash_cands]
        r_fut = [ex.submit(eval_ram, it) for it in ram_cands]
        p_fut = [ex.submit(eval_perf, it) for it in perf_cands]
        f_res = rank_findings([f.result() for f in f_fut])
        r_res = rank_ram_findings([f.result() for f in r_fut])
        p_res = rank_perf_findings([f.result() for f in p_fut])

    out_dir = a.out or (ROOT / "runs" / "decision-audit")
    out_dir.mkdir(parents=True, exist_ok=True)
    md = format_markdown_report(f_res, a.model, tel=tel, stack_info=stack_info, ram_objects=all_ram, ram_results=r_res, perf_results=p_res)
    payload_json = {"model": a.model, "telemetry": tel, "flash_stack": f_res, "ram_static": r_res, "perf_hot": p_res}
    (out_dir / "report.json").write_text(json.dumps(payload_json, indent=2) + "\n")
    (out_dir / "report.md").write_text(md)
    (out_dir / "backlog.json").write_text(json.dumps(f_res, indent=2) + "\n")
    (out_dir / "backlog.md").write_text(format_markdown_report(f_res, a.model))
    print("\n" + md)
    print(f"Saved full report to {out_dir / 'report.md'} and {out_dir / 'report.json'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
