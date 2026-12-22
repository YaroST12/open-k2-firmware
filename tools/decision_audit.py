#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Full-spectrum firmware auditor (Flash, Stack, RAM/Static, Performance, ZW Layout) via Gemini Decision 2.

Combines deterministic ELF/build telemetry (``readelf``, ``llvm-nm``, ``size_report.py``
TSVs, ``stack_depth.py`` call graphs, ``zw_hot.txt``, ``perf_baseline.json``, and
``build-selftest/zw_fill.ld``) with source/diff slices and evaluates domain-specific
``noul`` / ``choice`` / ``score`` rubrics through ``gemini-decision-2`` (Decisions API).

Usage:
    python3 tools/decision_audit.py --dry-run
    GEMINI_API_KEY=... python3 tools/decision_audit.py --domains flash,ram,perf,zw
    GEMINI_API_KEY=... python3 tools/decision_audit.py --diff HEAD~1 --fail-on-risk 2.0
    make perf-check 2>&1 | GEMINI_API_KEY=... python3 tools/decision_audit.py --perf-log -
    python3 tools/decision_audit.py --dry-run --perf-log perf.txt --perf-base runs/perf-cmp/<old> --perf-cur runs/perf-cmp/<new>
        (no model needed: each regressed check is classified code / placement / both from the two ELFs)

An image older than the sources is refused with exit 5 (--allow-stale: audited, and the report says so); docs, tests and
host tools do not count. Rebuild build/ and build-selftest/, then run size_report.py: only a report of the same image is used.

perf-check prints its failures ("PERF FAILED: ...") to stderr, so pipe with 2>&1 (it exits non-zero on a skip too).
--fail-on-risk is a model score: advice for a human, never a gate step (the same diff can pass once and fail the next).
"""
from __future__ import annotations

import argparse
import bisect
import concurrent.futures
import dataclasses
import datetime
import hashlib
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
# tools/zw_place.py --match keeps this much clear of the crossing function when the fill is already placed.
ZW_MATCH_MARGIN = 16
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

ZW_EVICT_QUESTIONS: dict[str, dict[str, Any]] = {
    "is_cold_setup_error_or_ui_log": {
        "type": "noul",
        "instructions": (
            "Does this function currently sitting in <0x08040000 zero-wait flash primarily handle "
            "cold setup, rare error recovery, remote command formatting, or slow UI rendering rather than per-tick/ISR/PD deadlines?"
        ),
    },
    "zero_or_low_deadline_criticality": {
        "type": "noul",
        "instructions": (
            "Is this function free of tight hardware/protocol deadlines (<25 ms PD reply, bit-bang edge timing, Tier-0 ISR) "
            "so running from wait-state flash or moving cold helpers out would be harmless?"
        ),
    },
    "inlines_cold_callees": {
        "type": "noul",
        "instructions": (
            "Is zero-wait flash occupancy inflated here by LTO-inlined callees or non-essential branches "
            "that should be marked [[gnu::noinline]] (or, only when placed_by says K2_HOT catch-all, stripped of K2_HOT)?"
        ),
    },
    "safe_to_drop_k2_hot_or_pin": {
        "type": "noul",
        "instructions": (
            "Can this function's zero-wait placement be safely removed (or the function split) to reclaim slack for "
            "selftest/hot routines? Read the 'Placed by' line of the payload: if it names a zw_hot.txt P/H line, dropping "
            "K2_HOT moves nothing, so judge removing or demoting that line (or a profile refresh); if it says K2_HOT "
            "catch-all only, judge dropping K2_HOT."
        ),
    },
    "primary_zw_bloat_cause": {
        "type": "choice",
        "instructions": "Why is this large function consuming scarce zero-wait flash (<0x08040000)?",
        "criteria": {
            "cold_recovery_or_error_path": "Cold recovery, error formatting, logging, or rare edge branches kept hot.",
            "ui_or_remote_in_zw": "Cold UI layout/page paint or remote protocol handler pulled into zero-wait fill.",
            "unsplit_init_or_setup": "Once-per-run init, planning, or teardown fused into a hot poll/tick function.",
            "justified_isr_or_wire_deadline": "Timing-critical PD wire/ISR/bit-bang code that genuinely needs zero-wait.",
            "tiny_or_already_lean": "Already compact hot leaf with minimal recoverable bytes.",
        },
    },
    "zw_eviction_roi": {
        "type": "score",
        "instructions": "Rate zero-wait bytes (<0x08040000) recoverable by evicting or cold-splitting this function.",
        "criteria": [
            "0: Minimal (<128 B) or must stay wholly zero-wait",
            "1: Small (128-512 B)",
            "2: Moderate (512-1536 B)",
            "3: High (>1536 B reclaimed for zero-wait room / spilled K2_HOT & selftest bodies)",
        ],
    },
    "refactor_safety": {
        "type": "score",
        "instructions": "Rate safety of removing this function's zero-wait placement (the lever named in 'Placed by': a zw_hot.txt line or K2_HOT) or evicting cold branches from zero-wait flash here.",
        "criteria": [
            "0: High risk (ISR closure, I2C/dpdm bit-bang, or <25ms PD wire deadline)",
            "1: Medium risk (hot poll loop needing a careful noinline split)",
            "2: Low risk (cold setup/remote/planning/UI code safe to run with wait states)",
        ],
    },
}

DIFF_ZW_QUESTIONS: dict[str, dict[str, Any]] = {
    "grows_zw_footprint": {
        "type": "noul",
        "instructions": (
            "Does this diff likely increase instruction bytes inside K2_HOT functions, zw_hot.txt entries, "
            "or selftest deadline closures (shrinking zero-wait room slack)?"
        ),
    },
    "adds_cold_branch_in_hot_path": {
        "type": "noul",
        "instructions": (
            "Does this diff add K2LOG formatting, string manipulation, UI/error setup, or rare recovery logic "
            "inline inside a hot or K2_HOT routine instead of a cold [[gnu::noinline]] helper?"
        ),
    },
    "adds_inlined_helpers_or_templates": {
        "type": "noul",
        "instructions": (
            "Does this diff add lambdas, header helpers, or std:: algorithms inside a hot function "
            "that LTO will clone or inline into <0x08040000?"
        ),
    },
    "touches_selftest_closure": {
        "type": "noul",
        "instructions": (
            "Does this diff alter code/tables reached by selftest deadline or hot checks "
            "(pd_sink, pd_codec, ufcs_codec, result_rows, tu_fifo, systick)?"
        ),
    },
    "diff_zw_verdict": {
        "type": "choice",
        "instructions": "What is the zero-wait layout risk verdict for this diff?",
        "criteria": {
            "safe_or_shrinks_zw": "Neutral or shrinks zero-wait footprint without touching hot boundaries.",
            "minor_zw_growth_split_advised": "Adds modest code to a hot file; splitting cold parts with noinline is advised.",
            "high_spill_risk_split_required": "Likely shrinks zero-wait room enough to flip selftest bodies or spill K2_HOT siblings.",
        },
    },
    "zw_crowding_risk": {
        "type": "score",
        "instructions": "Rate risk that this change triggers zero-wait spillover or a selftest layout flip.",
        "criteria": [
            "0: Negligible (cold code only or shrinks ZW)",
            "1: Low (<128 B hot risk)",
            "2: Moderate (128-512 B hot growth or touches hot closure)",
            "3: High (>512 B hot bloat, K2_HOT added to cold code, or touches pinned PD/UFCS hot path)",
        ],
    },
    "refactor_safety": {
        "type": "score",
        "instructions": "Rate how safe it is to wrap/split the new additions into cold [[gnu::noinline]] helpers.",
        "criteria": [
            "0: Risky (must stay inline on wire deadline / ISR)",
            "1: Moderate",
            "2: Safe (cold helper/branch can be outlined immediately)",
        ],
    },
}

PERF_TRIAGE_QUESTIONS: dict[str, dict[str, Any]] = {
    "likely_layout_artifact": {
        "type": "noul",
        "instructions": (
            "Given the selftest layout state (BODY ZW vs cold placement, room slack, and git diff summary), "
            "is this check's cycle delta primarily a flash placement / zero-wait boundary artifact? "
            "If the payload has a DETERMINISTIC VERDICT it is ground truth, not a guess: answer yes for 'placement', no for 'code', partly for 'both'."
        ),
    },
    "likely_body_slot_swap": {
        "type": "noul",
        "instructions": (
            "Did this check swap its K2_ST_BODY harness between zero-wait room and wait-state flash "
            "(or vice versa) with another check?"
        ),
    },
    "likely_true_code_regression": {
        "type": "noul",
        "instructions": (
            "Does the diff or un-changed layout indicate a real algorithmic/code slowdown inside the measured function "
            "(rather than a body slot flip or flash alignment noise)? If the payload has a DETERMINISTIC VERDICT, "
            "answer yes only for 'code' or 'both' and explain what the listed functions changed."
        ),
    },
    "safe_to_retake_baseline": {
        "type": "noul",
        "instructions": (
            "If this check got noticeably faster cleanly (or reflects settled layout), "
            "should the perf baseline be re-taken for it?"
        ),
    },
    "triage_action": {
        "type": "choice",
        "instructions": "Recommended engineering response for this perf-check delta:",
        "criteria": {
            "ignore_body_layout_flip": "Artifact of greedy K2_ST_BODY room packing; fix zw_place.py placement or reclaim room.",
            "retake_baseline_only": "Genuine improvement or settled placement; re-take baseline.",
            "reclaim_zw_room_via_eviction": "Hot code/closure got squeezed out of zero-wait; evict cold bloat from <0x08040000.",
            "investigate_code_regression": "Real regression in measured code; inspect objdump/source diff.",
        },
    },
    "urgency": {
        "type": "score",
        "instructions": "Rate engineering urgency to act on this perf check result.",
        "criteria": [
            "0: Informational / within noise / safe retake",
            "1: Low (layout cliff artifact without shipping impact)",
            "2: Moderate (shipping hot check slowed or small ZW margin lost)",
            "3: High (deadline code regressed or spilled to wait-state flash)",
        ],
    },
}


@dataclasses.dataclass
class ZwOccupant:
    name: str
    elf_bytes: int
    elf_addr: int
    zw_kind: str
    heat: float
    source_path: str
    line: int
    inlined_from: list[tuple[str, int]] = dataclasses.field(default_factory=list)
    score: float = 0.0
    snippet: str = ""
    placed_by: str = ""


@dataclasses.dataclass
class DiffTarget:
    path: str
    is_hot_file: bool
    hot_syms_in_file: int
    bytes_in_zw: int
    hunks_text: str
    score: float = 0.0


@dataclasses.dataclass
class PerfRegressionCase:
    check_name: str
    delta_pct: float
    cycles_note: str
    body_status: str
    in_hot_diff: bool
    layout_context: str
    verdict: dict[str, Any] | None = None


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


def tsv_image(tsv: Path) -> str:
    """The version of the image a size report measured (image.txt, written by tools/size_report.py), "" when not recorded."""
    p = tsv.parent / "image.txt"
    return p.read_text().strip() if p.is_file() else ""


def latest_functions_tsv(root: Path = ROOT, version: str | None = None) -> Path | None:
    """Find newest runs/size/*/functions.tsv by modification time; with a version, only reports of that image."""
    size_dir = root / "runs" / "size"
    if not size_dir.is_dir():
        return None
    cands = sorted(size_dir.glob("*/functions.tsv"), key=lambda p: p.stat().st_mtime, reverse=True)
    if version is not None:
        cands = [c for c in cands if tsv_image(c) == version]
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


def resolve_build_dir(build_arg: str, root: Path = ROOT) -> Path:
    """Resolve build directory relative to CWD, repo root, or git common repo (for worktrees)."""
    p = Path(build_arg)
    if p.is_absolute():
        return p
    if (Path.cwd() / p).exists():
        return (Path.cwd() / p).resolve()
    if (root / p).exists():
        return (root / p).resolve()
    r = subprocess.run(["git", "rev-parse", "--git-common-dir"], cwd=root, capture_output=True, text=True)
    if r.returncode == 0 and r.stdout.strip():
        common = Path(r.stdout.strip())
        if not common.is_absolute():
            common = (root / common).resolve()
        cand = common.parent / p
        if cand.exists():
            return cand
    return root / p


def describe_build_dir(build_dir: Path, root: Path = ROOT) -> dict[str, Any]:
    """Which firmware version a build dir holds and whether it is the commit being audited."""
    ver = None
    try:
        import perf_gate  # same directory as this script
        ver = perf_gate.image_version(build_dir / "open_k2.bin")
    except Exception:  # noqa: BLE001 - a missing or odd image just means "unknown"
        ver = None
    head = subprocess.run(["git", "rev-parse", "--short=8", "HEAD"], cwd=root, capture_output=True, text=True).stdout.strip()
    ver_hash = ver.rsplit("-", 1)[-1] if ver and "-" in ver else ""
    if ver_hash == "dirty":
        ver_hash = ver.rsplit("-", 2)[-2]
    match = bool(ver_hash and head and (head.startswith(ver_hash[:7]) or ver_hash.startswith(head[:7])))
    try:
        outside = root.resolve() not in build_dir.resolve().parents
    except OSError:
        outside = False
    info = {"path": str(build_dir), "version": ver, "head": head, "matches_head": match, "outside_tree": outside}
    info["stale"] = stale_reason(build_dir, ver, ver_hash, root)
    return info


# What goes into the image: a commit that touches none of these (docs, tests, host tools) does not make a build stale.
IMAGE_INPUTS = ("src", "include", "third_party", "Makefile", "*.ld", "tools/zw_hot.txt", "tools/zw_place.py", "tools/speed_files.txt")


def stale_reason(build_dir: Path, version: str | None, commit: str, root: Path = ROOT) -> str:
    """Why the image in build_dir does not describe the sources of root ("" = it does). Compared with the work tree, so
    uncommitted edits count. A -dirty image is current while no changed input is newer than its ELF."""
    elf = build_dir / "open_k2.elf"
    if not elf.is_file():
        return f"no image in {build_dir}"
    if not version or not re.fullmatch(r"[0-9a-f]{7,40}", commit):
        return f"image version {version or 'unknown'} names no commit"
    r = subprocess.run(["git", "diff", "--name-only", "--ignore-submodules=dirty", commit, "--", *IMAGE_INPUTS], cwd=root, capture_output=True, text=True)
    if r.returncode != 0:
        return f"commit {commit} of image {version} is not in this repository"
    changed = r.stdout.split()
    if version.endswith("-dirty"):
        built = elf.stat().st_mtime
        changed = [f for f in changed if not (root / f).exists() or (root / f).stat().st_mtime > built]
    if not changed:
        return ""
    n = subprocess.run(["git", "rev-list", "--count", f"{commit}..HEAD"], cwd=root, capture_output=True, text=True).stdout.strip()
    return f"image {version} is {n or '?'} commits behind HEAD, {len(changed)} image source files differ ({', '.join(changed[:3])}{', ...' if len(changed) > 3 else ''})"


def format_build_note(label: str, info: dict[str, Any]) -> list[str]:
    lines = [f"{label} build: {info['path']}  version: {info['version'] or 'unknown'}  (HEAD {info['head']})"]
    if info["outside_tree"]:
        lines.append(f"WARNING: {label} build is outside this worktree (fell back to another checkout's build).")
    if info.get("stale"):
        lines.append(f"WARNING: STALE {label} build: {info['stale']}.")
    elif not info["matches_head"]:
        lines.append(f"{label} build is not HEAD, but no image source changed since.")
    return lines


def collect_stack_info(build_dir: Path, root: Path = ROOT) -> dict[str, Any]:
    """Collect stack budget, frame sizes, worst chains, and unresolved/dynamic warnings."""
    cg_dir = build_dir / "cg"
    files = stack_depth.ci_files([str(cg_dir)], str(build_dir))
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


def flash_image_end(secs: dict[str, tuple[int, int]], bounds: dict[str, int]) -> int:
    """Image end in flash as tools/gate.py counts it: the load image of .data (_sidata + its size) closes it.
    Falls back to the last flash section when the symbols are missing."""
    if all(k in bounds for k in ("_sidata", "_sdata", "_edata")):
        return bounds["_sidata"] + bounds["_edata"] - bounds["_sdata"]
    return max((a + sz for name, (a, sz) in secs.items() if FLASH_BASE <= a < FLASH_END), default=FLASH_BASE)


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
        "_sidata", "_sdata", "_edata", "_sbss", "_ebss", "_snoinit", "_enoinit", "_sguard", "_eguard", "_psp_top", "_estack"
    )}
    flash_end = flash_image_end(secs, bounds)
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
            "zw_spill_count": len(zw_spills),
            "zw_spills": zw_spills[:20],
            "baseline": perf_info,
        },
        "alerts": alerts,
    }


ST_BODY_LD_RE = re.compile(r"\*\(\.text\.selftest_body\.([^)\s]+)\)")
ST_CHECK_RE = re.compile(r"::check_([A-Za-z0-9_]+)\(.*Out&\)$")


def parse_selftest_fill_ld(ld_path: Path) -> dict[str, Any]:
    """Parse build-selftest/zw_fill.ld for BODY placement (ZW vs cold) and copies count."""
    if not ld_path.is_file():
        return {}
    bodies_zw: list[str] = []
    bodies_cold: list[str] = []
    copies_zw = 0
    bodies_inside: list[str] = []
    stage = "inside"
    for raw in ld_path.read_text(errors="replace").splitlines():
        ln = raw.strip()
        if not ln or ln.startswith("/*"):
            continue
        if "__zw_match_inside_end" in ln:
            stage = "room"
            continue
        if "__zw_match_end" in ln:
            stage = "cold"
            continue
        if "__st_pin_start" in ln or "__st_pin_end" in ln:
            continue
        m = ST_BODY_LD_RE.search(ln)
        if m:
            if stage == "room":
                bodies_zw.append(m.group(1))
            elif stage == "inside":
                # Before the inside-end marker: placed by the window fill, i.e. zero-wait, not cold.
                bodies_inside.append(m.group(1))
                bodies_zw.append(m.group(1))
            else:
                bodies_cold.append(m.group(1))
        elif stage == "room" and ln.startswith("*("):
            copies_zw += 1
    return {"bodies_zw": bodies_zw, "bodies_cold": bodies_cold, "copies_zw": copies_zw, "bodies_inside": bodies_inside}


def collect_selftest_layout(
    selftest_dir: Path,
    ship_secs: dict[str, tuple[int, int]],
    ship_syms: list[dict[str, Any]],
) -> dict[str, Any]:
    """Inspect build-selftest ELF/ld and shipping crossing function for spillover diagnostics."""
    ship_bounds = {s["name"]: s["addr"] for s in ship_syms if s["name"] in ("__hot_start", "__hot_end", "__hot_fill_start", "__hot_fill_end")}
    zw_occ = [s for s in ship_syms if FLASH_BASE <= s["addr"] < ZW_LIMIT and s["kind"] in "TtWw" and s["size"] > 0]
    across = next(
        ({"name": CLONE_RE.sub("", s["name"]), "addr": s["addr"], "size": s["size"]}
         for s in ship_syms if s["kind"] in "TtWw" and s["addr"] < ZW_LIMIT < s["addr"] + s["size"]),
        None,
    )
    out: dict[str, Any] = {
        "ship_hot_block_bytes": max(0, ship_bounds.get("__hot_end", 0) - ship_bounds.get("__hot_start", 0)),
        "ship_zw_occupant_count": len(zw_occ),
        "ship_across": across,
        "ship_zw_top_names": [CLONE_RE.sub("", s["name"]) for s in sorted(zw_occ, key=lambda x: -x["size"])[:20]],
    }

    st_elf = selftest_dir / "open_k2.elf"
    fill_ld = selftest_dir / "zw_fill.ld"
    ld_info = parse_selftest_fill_ld(fill_ld)
    if not st_elf.is_file():
        if ld_info:
            out.update(ld_info)
        return out

    _, st_syms, _ = run_host_elf_tools(st_elf)
    bounds = {s["name"]: s["addr"] for s in st_syms if s["name"] in (
        "__hot_start", "__hot_end", "__hot_fill_start", "__zw_match_inside_end", "__zw_match_end", "__st_pin_start", "__st_pin_end"
    )}
    inside_end = bounds.get("__zw_match_inside_end", 0)
    match_end = bounds.get("__zw_match_end", 0)
    # Usable room ends at the shipping function that crosses ZW_LIMIT (it cannot move), less zw_place.py's margin.
    room_end = across["addr"] if across else ZW_LIMIT
    room_slack = max(0, room_end - inside_end - ZW_MATCH_MARGIN) if inside_end else 0
    unused_slack = max(0, ZW_LIMIT - match_end) if match_end else 0

    check_bodies: dict[str, dict[str, Any]] = {}
    for s in st_syms:
        m = ST_CHECK_RE.search(s["name"])
        if m and FLASH_BASE <= s["addr"] < FLASH_END and s["size"] > 0:
            cname = m.group(1)
            check_bodies[cname] = {
                "addr": s["addr"],
                "size": s["size"],
                "in_zw": (s["addr"] + s["size"]) <= ZW_LIMIT,
            }

    cold_names = ld_info.get("bodies_cold", [])
    need = 0
    for cname, info in check_bodies.items():
        if any(cname in b for b in cold_names):
            need += info["size"]
    out.update({
        **ld_info,
        "room_slack_bytes": room_slack,
        "room_end": room_end,
        "bodies_cold_need_bytes": need,
        "room_miss_bytes": max(0, need - room_slack) if need else 0,
        "unused_slack_bytes": unused_slack,
        "st_pin_start": bounds.get("__st_pin_start", 0),
        "st_pin_end": bounds.get("__st_pin_end", 0),
        "check_bodies": check_bodies,
    })
    return out


def diff_layouts(prev: dict[str, Any], cur: dict[str, Any]) -> list[str]:
    """Detect zero-wait flips, slack shrinkage, and pin-alignment shifts between snapshots."""
    if not prev or not cur:
        return []
    alerts: list[str] = []
    prev_zw = set(prev.get("bodies_zw", []))
    prev_cold = set(prev.get("bodies_cold", []))
    cur_zw = set(cur.get("bodies_zw", []))
    cur_cold = set(cur.get("bodies_cold", []))
    for b in sorted(prev_zw & cur_cold):
        alerts.append(f"LAYOUT BODY FLIP (REGRESSION RISK): `{b}` moved ZW -> cold wait-state flash")
    for b in sorted(prev_cold & cur_zw):
        alerts.append(f"LAYOUT BODY FLIP: `{b}` moved cold -> ZW flash")

    p_room, c_room = prev.get("room_slack_bytes"), cur.get("room_slack_bytes")
    if isinstance(p_room, int) and isinstance(c_room, int) and p_room != c_room:
        alerts.append(f"SELFTEST ROOM SLACK DELTA: {p_room} B -> {c_room} B ({c_room - p_room:+d} B)")

    p_pin, c_pin = prev.get("st_pin_start"), cur.get("st_pin_start")
    if p_pin and c_pin and p_pin != c_pin:
        alerts.append(f"SELFTEST PINNED CLOSURE SHIFT: __st_pin_start 0x{p_pin:08X} -> 0x{c_pin:08X} ({c_pin - p_pin:+d} B)")

    p_hot, c_hot = prev.get("ship_hot_block_bytes"), cur.get("ship_hot_block_bytes")
    if isinstance(p_hot, int) and isinstance(c_hot, int) and p_hot != c_hot:
        alerts.append(f"SHIPPING HOT BLOCK DELTA: {p_hot} B -> {c_hot} B ({c_hot - p_hot:+d} B)")
    return alerts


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
                    if ns_hint:
                        if fp.stem == ns_hint or fp.stem.startswith(ns_hint + "_"):
                            score += 10
                        elif re.search(rf"(?:^|[/_]){re.escape(ns_hint)}(?:[/_.]|$)", rel):
                            score += 6
                        if re.search(rf"\bnamespace\b.*\b{re.escape(ns_hint)}\b", text):
                            score += 5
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


def collect_zw_occupants(
    zw_entries: list[dict[str, Any]],
    mangled_elf: dict[str, tuple[int, int]],
    syms: list[dict[str, Any]],
    inlined: dict[str, list[tuple[str, int]]] | None = None,
    min_bytes: int = 512,
) -> list[ZwOccupant]:
    """Identify large functions sitting inside <0x08040000 with low heat-per-byte for eviction/split."""
    by_addr_info: dict[int, tuple[str, float]] = {}
    for e in zw_entries:
        info = mangled_elf.get(e["mangled"])
        if info:
            addr, _ = info
            prev = by_addr_info.get(addr)
            if prev is None or e["heat"] > prev[1]:
                by_addr_info[addr] = (e["kind"], e["heat"])

    out: list[ZwOccupant] = []
    seen: set[str] = set()
    for s in syms:
        addr, sz = s["addr"], s["size"]
        if not (FLASH_BASE <= addr < ZW_LIMIT) or s["kind"] not in "TtWw" or sz < min_bytes:
            continue
        if not s["path"].startswith(SOURCE_PREFIXES):
            continue
        dname = CLONE_RE.sub("", s["name"])
        key = normalize_sym(dname)
        if key in seen:
            continue
        seen.add(key)
        kind, heat = by_addr_info.get(addr, ("K2_HOT/fill", 0.0))
        placed_by = (
            f"zw_hot.txt {kind} line (dropping K2_HOT moves nothing; levers: that line, or a profile refresh)"
            if kind in ("P", "H") else "K2_HOT catch-all only (not in zw_hot.txt)"
        )
        inl = [(f, b) for f, b in (inlined or {}).get(key, []) if f != s["path"]][:6]
        # Rank largest low-heat occupants first so cold/setup giants surface immediately.
        score = sz / (1.0 + heat / 80.0)
        if kind != "P":
            score *= 1.25
        out.append(
            ZwOccupant(
                name=dname, elf_bytes=sz, elf_addr=addr, zw_kind=kind, heat=heat,
                source_path=s["path"], line=s["line"], inlined_from=inl, score=score, placed_by=placed_by,
            )
        )
    out.sort(key=lambda x: (-x.score, -x.elf_bytes))
    return out


def collect_diff_zw_targets(
    diff_ref: str,
    root: Path,
    syms: list[dict[str, Any]],
    hot_src_files: set[str],
) -> list[DiffTarget]:
    """Split git diff into per-file targets annotated with ZW residency and K2_HOT status."""
    cmd = ["git", "diff", "--unified=12", "--cached"] if diff_ref == "staged" else ["git", "diff", "--unified=12", diff_ref]
    r = subprocess.run(cmd, cwd=root, capture_output=True, text=True, errors="replace")
    if r.returncode != 0:
        raise RuntimeError(f"git diff failed ({diff_ref}): {r.stderr.strip()[:300]}")

    zw_by_file: dict[str, tuple[int, int]] = {}
    for s in syms:
        if FLASH_BASE <= s["addr"] < ZW_LIMIT and s["kind"] in "TtWw" and s["path"].startswith(SOURCE_PREFIXES):
            cnt, b = zw_by_file.get(s["path"], (0, 0))
            zw_by_file[s["path"]] = (cnt + 1, b + s["size"])

    chunks: dict[str, list[str]] = {}
    cur_file: str | None = None
    for ln in r.stdout.splitlines():
        if ln.startswith("diff --git "):
            m = re.search(r" b/(\S+)$", ln)
            cur_file = m.group(1) if m else None
            if cur_file:
                chunks.setdefault(cur_file, [])
        elif cur_file is not None:
            chunks[cur_file].append(ln)

    targets: list[DiffTarget] = []
    for rel, lines in chunks.items():
        if not (rel.startswith(SOURCE_PREFIXES) or rel in ("tools/zw_hot.txt", "link.ld")):
            continue
        is_hot = rel in hot_src_files or rel in ("tools/zw_hot.txt", "link.ld", "src/core/math_selftest.cpp")
        cnt, b = zw_by_file.get(rel, (0, 0))
        if not is_hot and cnt == 0:
            continue
        hunk_txt = "\n".join(lines[:220])
        if len(lines) > 220:
            hunk_txt += f"\n... [truncated {len(lines) - 220} diff lines]"
        targets.append(
            DiffTarget(
                path=rel, is_hot_file=is_hot, hot_syms_in_file=cnt, bytes_in_zw=b,
                hunks_text=hunk_txt, score=(5000.0 if is_hot else 0.0) + b + len(lines),
            )
        )
    targets.sort(key=lambda x: (-x.score, x.path))
    return targets


PERF_DELTA_RE = re.compile(r"\b([a-z][a-z0-9_]+)\s*[:\s]+\s*([+-]\d+(?:\.\d+)?)\s*%")
SELFTEST_DELTA_RE = re.compile(r"\[(?:PASS|FAIL)\]\s+(\w+).*?([+-]\d+(?:\.\d+)?)\s*%")
# tools/perf_gate.py: "PERF FAILED: name: slower than the baseline: 1234 cyc vs 1000 (+234, +23.4 %, tolerance ..."
PERF_FAILED_RE = re.compile(r"(\w+): slower than the baseline: .*?\(\+?-?\d+, ([+-]\d+(?:\.\d+)?) %")
# the per-check table row: "  name  1234 cyc (baseline  1000, +234, +23.4 %, tol 50, deadline) 3/3  SLOWER"
PERF_TABLE_RE = re.compile(r"^\s*(\w+)\s+\d+ cyc \(baseline\s+\d+, [+-]?\d+, ([+-]\d+(?:\.\d+)?) %.*\bSLOWER\b")
# a check that fell out of the zero-wait window has no percentage
PERF_ZW_RE = re.compile(r"^(?:PERF FAILED:\s*)?(\w+): (?:zw \d+/\d+ -> \d+/\d+, a function slipped|deadline check at zw)")


def parse_perf_log(text: str, st_layout: dict[str, Any], layout_alerts: list[str], diff_stat: str = "") -> list[PerfRegressionCase]:
    """Parse perf-check output or human summary lines and attach selftest layout status."""
    seen: dict[str, tuple[float, str]] = {}
    for ln in text.splitlines():
        ln = ln.strip()
        m = PERF_FAILED_RE.search(ln) or PERF_TABLE_RE.search(ln)
        if m is None:
            z = PERF_ZW_RE.search(ln)
            if z:
                seen.setdefault(z.group(1), (0.0, ln))
                continue
            m = SELFTEST_DELTA_RE.search(ln) or PERF_DELTA_RE.search(ln)
        if not m:
            continue
        chk, pct_s = m.group(1), m.group(2)
        if chk not in seen:
            seen[chk] = (float(pct_s), ln.strip())

    bodies = st_layout.get("check_bodies", {})
    bodies_zw = set(st_layout.get("bodies_zw", []))
    bodies_cold = set(st_layout.get("bodies_cold", []))
    layout_ctx = (
        f"room_slack={st_layout.get('room_slack_bytes', '?')} B, cold bodies need={st_layout.get('bodies_cold_need_bytes', '?')} B, unused_slack={st_layout.get('unused_slack_bytes', '?')} B\n"
        f"bodies_zw={sorted(bodies_zw)}\nbodies_cold={sorted(bodies_cold)}\n"
        f"layout_alerts={layout_alerts}\n"
        + (f"recent_diff_stat:\n{diff_stat}\n" if diff_stat else "")
    )
    cases: list[PerfRegressionCase] = []
    for chk, (pct, raw_ln) in seen.items():
        binfo = bodies.get(chk, {})
        if binfo:
            bstat = f"{'zero-wait' if binfo.get('in_zw') else 'WAIT-STATE_COLD'} (size={binfo.get('size')} B @ 0x{binfo.get('addr', 0):08X})"
        elif any(chk in b for b in bodies_zw):
            bstat = "BODY in zero-wait room"
        elif any(chk in b for b in bodies_cold):
            bstat = "BODY in WAIT-STATE cold"
        else:
            bstat = "not a K2_ST_BODY or unknown"
        cases.append(
            PerfRegressionCase(
                check_name=chk,
                delta_pct=pct,
                cycles_note=raw_ln,
                body_status=bstat,
                in_hot_diff=(chk.split("_")[0] in diff_stat),
                layout_context=layout_ctx,
            )
        )
    cases.sort(key=lambda x: -abs(x.delta_pct))
    return cases


# ---- deterministic code-vs-placement classifier (perf triage) ---------------------------------------------------

CLONE_SUFFIX_RE = re.compile(r"(\.(?:constprop|isra|part|cold|lto_priv)\.\d+)+$")
_INSN_RE = re.compile(r"^\s*([0-9a-f]+):\s*(?:(?:[0-9a-f]{2} )+\s*)?(.*)$")
_TARGET_RE = re.compile(r"0x[0-9a-f]+ <([^>]+)>")
_WORD_RE = re.compile(r"^\.word\s+0x([0-9a-f]+)$")
ALIGN_MASK = 0xF  # flash line granularity: an address that moves within the line changes nothing, across it may


@dataclasses.dataclass
class Image:
    """One selftest ELF reduced to what the classifier needs: symbols, per-function normalised code, call refs."""
    version: str
    syms: list[dict[str, Any]]                 # mangled nm: addr, size, kind, name
    by_name: dict[str, dict[str, Any]]
    code: dict[str, list[str]]                 # function -> normalised instruction lines
    refs: dict[str, set[str]]                  # function -> names it calls or names in a literal pool
    bounds: dict[str, int]                     # __st_pin_start, __st_pin_end, __zw_match_inside_end, ...
    demangled: dict[int, tuple[str, str]]      # addr -> (demangled name, source path)


def split_disasm(text: str) -> dict[str, list[str]]:
    """{function: instruction lines} from "objdump -d" (llvm or GNU style): a "<addr> <name>:" header opens each."""
    head = re.compile(r"^([0-9a-f]{8}) <(.+)>:$")
    out: dict[str, list[str]] = {}
    cur: list[str] | None = None
    for ln in text.splitlines():
        m = head.match(ln)
        if m:
            cur = out.setdefault(m.group(2), [])
        elif cur is not None and ln.strip() and ln.strip() != "...":   # "..." is objdump's zero padding
            cur.append(ln)
    return out


def make_sym_lookup(syms: list[dict[str, Any]], func_names: set[str]) -> Any:
    """addr -> stable token for a literal-pool word, or None (a plain number). In flash: a function start gives its name, an
    address inside a function <in:name> (a limit or table end, not a reference), a linker marker or any data (tables and packed
    strings move with the layout and compilers merge them) <rodata>. In RAM: the object name, name+0xoff inside one."""
    exact: dict[int, list[str]] = {}
    markers: set[int] = set()
    ram: list[tuple[int, int, str]] = []
    funcs: list[tuple[int, int, str]] = []
    for s in syms:
        n = s["name"]
        if not n or n.startswith("$"):
            continue
        if s["size"] == 0 and n.startswith("__"):
            markers.add(s["addr"])
        if n in func_names:
            exact.setdefault(s["addr"] & ~1, []).append(n)
            if s["size"]:
                funcs.append((s["addr"] & ~1, s["size"], n))
        elif s["size"] and s["addr"] >= 0x20000000:
            ram.append((s["addr"], s["size"], n))
    funcs.sort()
    ram.sort()
    fstarts = [a for a, _, _ in funcs]
    rstarts = [a for a, _, _ in ram]

    def lookup(v: int) -> str | None:
        a = v & ~1
        if FLASH_BASE <= a < FLASH_END:
            if a in markers:
                return "rodata"
            if a in exact:
                return _key(min(exact[a]))
            i = bisect.bisect_right(fstarts, a) - 1
            if i >= 0 and funcs[i][0] <= a < funcs[i][0] + funcs[i][1]:
                return f"in:{_key(funcs[i][2])}"
            return "rodata"
        i = bisect.bisect_right(rstarts, v) - 1
        if i >= 0 and ram[i][0] <= v < ram[i][0] + ram[i][1]:
            return ram[i][2] if v == ram[i][0] else f"{ram[i][2]}+0x{v - ram[i][0]:x}"
        return None
    return lookup


def normalize_insn(raw: str, lookup: Any) -> str:
    """One instruction without its address: branch targets and pc-relative comments as symbol+offset, literal words that
    are addresses as symbol names, the "@ imm" noise dropped. A flash word no symbol holds (merged strings) is "<flash>"."""
    m = _INSN_RE.match(raw)
    body = m.group(2) if m else raw.strip()
    body = re.sub(r"\s+@ imm = .*$", "", body)
    body = _TARGET_RE.sub(lambda t: f"<{t.group(1)}>", body)
    body = re.sub(r"\s+", " ", body).strip()
    w = _WORD_RE.match(body)
    if w:
        v = int(w.group(1), 16)
        n = lookup(v) if (FLASH_BASE <= (v & ~1) < FLASH_END or 0x20000000 <= v < RAM_TOP) else None
        if n:
            body = f".word <{n}>"
    return body


def build_image(disasm: str, nm_text: str, version: str = "", demangled: dict[int, tuple[str, str]] | None = None) -> Image:
    """Image from "objdump -d" text and mangled "nm -S -n" text (pure: tests feed small synthetic text)."""
    import zw_place
    syms = parse_llvm_nm(nm_text)
    by_name: dict[str, dict[str, Any]] = {}
    for s in syms:
        by_name.setdefault(s["name"], s)
    at: dict[int, str] = {}
    for s in syms:
        if s["size"] and s["kind"] in "TtWwdDrRbB":
            at.setdefault(s["addr"], s["name"])
            at.setdefault(s["addr"] & ~1, s["name"])
    raw = split_disasm(disasm)
    lookup = make_sym_lookup(syms, set(raw))
    code = {n: [normalize_insn(ln, lookup) for ln in lines] for n, lines in raw.items()}
    refs = zw_place.code_refs(disasm, at)
    bounds = {s["name"]: s["addr"] for s in syms if s["name"] in (
        "__st_pin_start", "__st_pin_end", "__zw_match_inside_end", "__zw_match_end", "__hot_start", "__hot_fill_start")}
    return Image(version, syms, by_name, code, refs, bounds, demangled or {})


def load_image(build_dir: Path, version: str = "") -> Image:
    """Image of build_dir/open_k2.elf via llvm-objdump / llvm-nm. The version is the directory name, or the image text."""
    elf = build_dir / "open_k2.elf"
    dis = subprocess.run(["llvm-objdump", "-d", "--no-show-raw-insn", str(elf)], capture_output=True, text=True, errors="replace")
    nm = subprocess.run(["llvm-nm", "-S", "-n", str(elf)], capture_output=True, text=True, errors="replace")
    if dis.returncode or nm.returncode:
        raise RuntimeError(f"llvm-objdump/llvm-nm failed on {elf}: {(dis.stderr or nm.stderr).strip()[:200]}")
    if not version:
        m = re.search(r"\d+\.\d+\.\d+-\d+-[0-9a-f]{7,8}", build_dir.name)
        version = m.group(0) if m else ""
    if not version:
        try:
            import perf_gate
            version = perf_gate.image_version(build_dir / "open_k2.bin") or ""
        except Exception:  # noqa: BLE001
            version = ""
    _, dsyms, _ = run_host_elf_tools(elf)
    dem = {s["addr"]: (s["name"], s["path"]) for s in dsyms if s["kind"] in "TtWw"}
    return build_image(dis.stdout, nm.stdout, version, dem)


def closure_of(img: Image, root: str) -> list[str]:
    """Functions reachable from root through bl/b targets and literal-pool words (code only; data are leaves)."""
    seen, todo = {root}, [root]
    while todo:
        for t in img.refs.get(todo.pop(), ()):
            if t not in seen:
                seen.add(t)
                todo.append(t)
    return sorted(n for n in seen if n in img.code)


def data_refs_of(img: Image, funcs: list[str]) -> list[str]:
    """Flash data objects the closure's code names (tables behind a literal pool), sorted."""
    out: set[str] = set()
    for f in funcs:
        for t in img.refs.get(f, ()):
            s = img.by_name.get(t)
            if t not in img.code and s and FLASH_BASE <= s["addr"] < FLASH_END:
                out.add(t)
    return sorted(out)


def side_of(addr: int, size: int) -> str:
    return "zw" if addr + size <= ZW_LIMIT else ("cross" if addr < ZW_LIMIT else "wait")


def place_of(img: Image, name: str) -> dict[str, Any] | None:
    s = img.by_name.get(name)
    if not s:
        return None
    pin = (img.bounds.get("__st_pin_start", 0) <= s["addr"] < img.bounds.get("__st_pin_end", 0)) if img.bounds.get("__st_pin_start") else False
    return {"addr": s["addr"], "size": s["size"], "side": side_of(s["addr"], s["size"]), "in_pin": pin,
            "pin_off": s["addr"] - img.bounds["__st_pin_start"] if pin else None, "mod32": s["addr"] & 31}


def is_data_name(img: Image, name: str, kind: str = "") -> bool:
    """A closure member that is a table, not code: not disassembled, a non-text symbol, or a function-local static (_ZZ...)."""
    s = img.by_name.get(name)
    return name not in img.code or name.startswith("_ZZ") or bool(s and s["kind"] not in "TtWw")


def _move_kinds(pb: dict[str, Any], pc: dict[str, Any]) -> list[str]:
    kinds = []
    if pb["side"] != pc["side"]:
        kinds.append("side")
    if pb["in_pin"] != pc["in_pin"]:
        kinds.append("pin")
    elif pb["in_pin"] and pb["pin_off"] != pc["pin_off"]:
        kinds.append("pinoff")  # the pinned block holds something else before it: every pinned object after it shifts
    return kinds


def _key(name: str) -> str:
    return CLONE_SUFFIX_RE.sub("", name)


def check_root(img: Image, check: str) -> str | None:
    import zw_place
    for n in img.code:
        m = zw_place.CHECK_FN.fullmatch(n)
        if m and m.group(1) == check:
            return n
    return None


def classify_check(base: Image, cur: Image, check: str) -> dict[str, Any]:
    """Verdict for one check: "code" (the closure's normalised code differs), "placement" (same code, window side / pin block /
    flash-line alignment moved), "both", "unchanged" (same code and placement: noise, or data outside the closure) or "unknown"."""
    rb, rc = check_root(base, check), check_root(cur, check)
    res: dict[str, Any] = {"check": check, "verdict": "unknown", "code_changes": [], "added": [], "removed": [], "moved": [],
                           "closure": 0, "base_version": base.version, "cur_version": cur.version}
    if not rb or not rc:
        res["note"] = "check body not found in " + ("both images" if not rb and not rc else ("the baseline image" if not rb else "the current image"))
        return res
    fb, fc = closure_of(base, rb), closure_of(cur, rc)
    kb = {_key(n): n for n in fb}
    kc = {_key(n): n for n in fc}
    res["closure"] = len(kc)
    res["body"] = {"base": place_of(base, rb), "cur": place_of(cur, rc)}
    for k in sorted(kb.keys() - kc.keys()):
        res["removed"].append(kb[k])
    for k in sorted(kc.keys() - kb.keys()):
        res["added"].append(kc[k])
    for k in sorted(kb.keys() & kc.keys()):
        nb, nc = kb[k], kc[k]
        pb, pc = place_of(base, nb), place_of(cur, nc)
        hb = hashlib.sha1("\n".join(base.code[nb]).encode()).hexdigest()
        hc = hashlib.sha1("\n".join(cur.code[nc]).encode()).hexdigest()
        if hb != hc:
            res["code_changes"].append({"name": nc, "base_size": pb["size"] if pb else 0, "cur_size": pc["size"] if pc else 0,
                                        "delta": (pc["size"] - pb["size"]) if pb and pc else 0})
        if pb and pc:
            kinds = _move_kinds(pb, pc)
            if nc == rc and (pb["addr"] & ALIGN_MASK) != (pc["addr"] & ALIGN_MASK):
                kinds.append("align")  # the callees all shift together with unrelated code; only the body's own line matters
            if kinds:
                res["moved"].append({"name": nc, "kinds": kinds, "base": pb, "cur": pc, "is_body": nc == rc,
                                     "data": is_data_name(cur, nc)})
    for d in sorted(set(data_refs_of(base, fb)) & set(data_refs_of(cur, fc))):
        pb, pc = place_of(base, d), place_of(cur, d)
        kinds = _move_kinds(pb, pc) if pb and pc else []
        if kinds:
            res["moved"].append({"name": d, "kinds": kinds, "base": pb, "cur": pc, "is_body": False, "data": True})
    code_changed = bool(res["code_changes"] or res["added"] or res["removed"])
    code_moves = [m for m in res["moved"] if not m.get("data")]
    strong = any(set(m["kinds"]) & {"side", "pin"} for m in code_moves)
    pinoff = any("pinoff" in m["kinds"] for m in code_moves)
    data_only = bool(res["moved"]) and not code_moves
    placed = bool(res["moved"])
    res["placement_strength"] = ("side/pin" if strong else "pin offset" if pinoff else "data" if data_only
                                 else "align only" if placed else "none")
    res["verdict"] = "both" if code_changed and placed else ("code" if code_changed else ("placement" if placed else "unchanged"))
    return res


def inline_evidence(base_ver: str, cur_ver: str, changed: list[str], dem: dict[str, str], track_dir: Path) -> list[str]:
    """Inlined-callee delta of the changed functions from the size-track snapshots of both versions, when present."""
    import glob
    import gzip

    def snap(ver: str) -> dict[str, Any] | None:
        for p in sorted(glob.glob(str(track_dir / f"{ver}_*.json.gz"))):
            try:
                return json.load(gzip.open(p))
            except (OSError, ValueError):
                continue
        return None

    sb, sc = snap(base_ver), snap(cur_ver)
    if not sb or not sc:
        return [f"no size-track snapshot for {base_ver if not sb else cur_ver}: inlined-callee delta unavailable"]
    out: list[str] = []
    for mangled in changed:
        d = dem.get(mangled, "")
        if not d:
            continue
        for callee, info in sc.get("inline", {}).items():
            nc = info.get("hosts", {}).get(d, 0)
            nb = sb.get("inline", {}).get(callee, {}).get("hosts", {}).get(d, 0)
            if nc != nb:
                out.append(f"{d}: inlined {callee} copies {nb} -> {nc}")
        for callee, info in sb.get("inline", {}).items():
            if callee not in sc.get("inline", {}) and info.get("hosts", {}).get(d, 0):
                out.append(f"{d}: inlined {callee} copies {info['hosts'][d]} -> 0")
    return out[:12] or ["size-track: no inlined-callee change in the changed functions"]


def source_diff(base_ver: str, cur_ver: str, paths: list[str], root: Path = ROOT, max_lines: int = 120) -> str:
    """git diff of the changed functions' source files between the two versions' commits, trimmed."""
    hb, hc = base_ver.rsplit("-", 1)[-1], cur_ver.rsplit("-", 1)[-1]
    if not paths or not hb or not hc:
        return ""
    for h in (hb, hc):
        if subprocess.run(["git", "cat-file", "-e", f"{h}^{{commit}}"], cwd=root, capture_output=True).returncode:
            return f"(commit {h} is not in this repository: source diff unavailable)"
    r = subprocess.run(["git", "diff", "--no-color", "-U1", hb, hc, "--", *paths], cwd=root, capture_output=True, text=True, errors="replace")
    lines = r.stdout.splitlines()
    if len(lines) > max_lines:
        lines = lines[:max_lines] + [f"... ({len(r.stdout.splitlines()) - max_lines} more diff lines)"]
    return "\n".join(lines)


def build_verdict(base: Image, cur: Image, check: str, track_dir: Path, root: Path = ROOT) -> dict[str, Any]:
    """classify_check plus the evidence for code verdicts: inlined-callee delta and the source diff."""
    v = classify_check(base, cur, check)
    if v["verdict"] in ("code", "both"):
        changed = [c["name"] for c in v["code_changes"]] + v["added"]
        dem = {n: CLONE_RE.sub("", cur.demangled.get(cur.by_name[n]["addr"], ("", ""))[0]) for n in changed if n in cur.by_name}
        paths = sorted({cur.demangled.get(cur.by_name[n]["addr"], ("", ""))[1] for n in changed if n in cur.by_name} - {""})
        v["inline_evidence"] = inline_evidence(base.version, cur.version, changed, dem, track_dir)
        v["source_diff"] = source_diff(base.version, cur.version, paths, root)
    return v


def _where(p: dict[str, Any]) -> str:
    pin = f"/pin+0x{p['pin_off']:x}" if p.get("in_pin") else ""
    return f"{p['side']}{pin}@0x{p['addr']:08X} ({p['size']} B, mod32 {p['mod32']})"


def _short(name: str, n: int = 90) -> str:
    return name if len(name) <= n else name[: n - 3] + "..."


def format_verdict_lines(v: dict[str, Any], limit: int = 8) -> list[str]:
    """Plain lines for one verdict: used in the report, the dry run and the model prompt."""
    lines = [f"verdict: {v['verdict']}" + (f" ({v['placement_strength']})" if v["verdict"] in ("placement", "both") else "")
             + f" | closure {v['closure']} functions | {v['base_version'] or '?'} -> {v['cur_version'] or '?'}"]
    if v.get("note"):
        lines.append(v["note"])
    bd = v.get("body") or {}
    if bd.get("base") and bd.get("cur"):
        b, c = bd["base"], bd["cur"]
        lines.append(f"body: {_where(b)} -> {_where(c)}")
    for c in v["code_changes"][:limit]:
        lines.append(f"code differs: {_short(c['name'])} ({c['base_size']} -> {c['cur_size']} B, {c['delta']:+d})")
    for n in v["added"][:limit]:
        lines.append(f"added to closure: {_short(n)}")
    for n in v["removed"][:limit]:
        lines.append(f"left the closure: {_short(n)}")
    shifted = [m for m in v["moved"] if m["kinds"] == ["pinoff"] and not m.get("is_body")]
    groups: dict[int, list[dict[str, Any]]] = {}
    for m in shifted:
        groups.setdefault(m["cur"]["pin_off"] - m["base"]["pin_off"], []).append(m)
    for delta, g in sorted(groups.items(), key=lambda kv: -len(kv[1])):
        nd = sum(1 for m in g if m.get("data"))
        lines.append(f"pinned block: {len(g)} objects ({len(g) - nd} code, {nd} data) shifted by {delta:+#x} "
                     f"(pin offsets {min(m['base']['pin_off'] for m in g):#x}..{max(m['base']['pin_off'] for m in g):#x})")
    rest = [m for m in v["moved"] if m not in shifted]
    # tables first (they are the placement cause the code hash cannot show), then the rest
    shown = [m for m in shifted if m.get("data")][:limit] + rest[:limit]
    for m in shown:
        b, c = m["base"], m["cur"]
        lines.append(
            f"moved ({'+'.join(m['kinds'])}){' BODY' if m.get('is_body') else ''}{' data' if m.get('data') else ''}: {_short(m['name'])} "
            f"{_where(b)} -> {_where(c)}")
    lines += [f"inline: {x}" for x in v.get("inline_evidence", [])]
    if v.get("source_diff"):
        lines.append("source diff:\n" + v["source_diff"])
    return lines


def format_verdict_section(cases: list[dict[str, Any]]) -> list[str]:
    """Report lines for the deterministic verdicts (no model involved; shown in report.md and --dry-run)."""
    if not cases:
        return []
    lines = ["## 6b. Deterministic code-vs-placement verdicts (disassembly of both images, no model)", ""]
    for c in cases:
        body = format_verdict_lines(c)
        lines.append(f"- **{c['check']}** ({c['delta_pct']:+.1f} %): {body[0]}")
        lines += [f"  - {x}" for x in body[1:] if not x.startswith("source diff:")]
        if c.get("source_diff"):
            lines += ["", "  Source diff:", "", "  ~~~diff"] + [f"  {x}" for x in c["source_diff"].splitlines()] + ["  ~~~", ""]
    lines.append("")
    return lines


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


def build_zw_payload(z: ZwOccupant, root: Path = ROOT, max_lines: int = 180, window_start: int = 0) -> str:
    snippet = z.snippet or extract_function_slice(root / z.source_path, z.line, max_lines=max_lines)
    inl_s = (
        "\nLTO inlined from other files: " + ", ".join(f"{f} ({b} B)" for f, b in z.inlined_from)
        if z.inlined_from
        else ""
    )
    return (
        f"Target: open-k2-firmware (AT32F403A Cortex-M4F, zero-wait window {f"0x{window_start:08X}" if window_start else "(hot block start unknown)"}..0x08040000 is tight and spills selftest/K2_HOT code)\n"
        f"Domain: Zero-Wait Window Occupant Eviction Audit\n"
        f"Symbol: {z.name}\n"
        f"Location: {z.source_path}:{z.line}\n"
        f"ZW occupancy: {z.elf_bytes} B @ 0x{z.elf_addr:08X} (<0x08040000)\n"
        f"Class: {z.zw_kind} | Profile heat: {z.heat:.1f}{inl_s}\n"
        f"Placed by: {z.placed_by or 'unknown'}\n\n"
        f"=== C++ SOURCE SLICE ===\n{snippet}\n"
    )


def build_diff_payload(d: DiffTarget, st_layout: dict[str, Any]) -> str:
    return (
        f"Target: open-k2-firmware (AT32F403A Cortex-M4F, zero-wait window <0x08040000)\n"
        f"Domain: Pre-Merge Zero-Wait Crowding Guard\n"
        f"File: {d.path}\n"
        f"Hot file (K2_HOT/zw_hot/selftest): {d.is_hot_file}\n"
        f"Existing zero-wait symbols in file: {d.hot_syms_in_file} ({d.bytes_in_zw} B)\n"
        f"Current selftest room slack: {st_layout.get('room_slack_bytes', '?')} B (unused: {st_layout.get('unused_slack_bytes', '?')} B)\n"
        f"Current selftest bodies in ZW: {st_layout.get('bodies_zw', [])} | cold: {st_layout.get('bodies_cold', [])}\n\n"
        f"=== GIT DIFF ===\n{d.hunks_text}\n"
    )


def build_perf_triage_payload(c: PerfRegressionCase) -> str:
    return (
        f"Target: open-k2-firmware (AT32F403A Cortex-M4F, selftest --match zero-wait window layout)\n"
        f"Domain: Perf-Check Regression Triage\n"
        f"Check: {c.check_name} | Delta: {c.delta_pct:+.1f}%\n"
        f"Report line: {c.cycles_note}\n"
        f"BODY status: {c.body_status}\n"
        f"Touched in recent diff stat: {c.in_hot_diff}\n"
        + (("\n=== DETERMINISTIC VERDICT (from the disassembly of both images; ground truth) ===\n"
            + "\n".join(format_verdict_lines(c.verdict, limit=6)) + "\n") if c.verdict else "")
        + f"\n=== SELFTEST LAYOUT CONTEXT ===\n{c.layout_context}\n"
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


def rank_zw_findings(results: list[dict[str, Any]]) -> list[dict[str, Any]]:
    """Rank <0x08040000 occupants by recoverable zero-wait bytes, low heat, and safety."""
    for r in results:
        ans = r["decision"]["answers"]
        ev_roi = ans.get("zw_eviction_roi", {}).get("value", 0.0)
        safety = ans.get("refactor_safety", {}).get("value", 1.0)
        heat_pen = 1.0 / (1.0 + r["heat"] / 150.0)
        size_mult = max(1.0, r["elf_bytes"] / 1024.0)
        safety_mult = 0.65 + 0.25 * safety
        r["priority_score"] = round(ev_roi * 2.0 * size_mult * heat_pen * safety_mult, 2)
    return sorted(results, key=lambda x: (-x["priority_score"], -x["elf_bytes"]))


def rank_diff_findings(results: list[dict[str, Any]]) -> list[dict[str, Any]]:
    for r in results:
        ans = r["decision"]["answers"]
        r["risk_score"] = round(ans.get("zw_crowding_risk", {}).get("value", 0.0), 2)
    return sorted(results, key=lambda x: (-x["risk_score"], -x["bytes_in_zw"]))


def rank_perf_triage_findings(results: list[dict[str, Any]]) -> list[dict[str, Any]]:
    for r in results:
        ans = r["decision"]["answers"]
        r["urgency_score"] = round(ans.get("urgency", {}).get("value", 0.0), 2)
    return sorted(results, key=lambda x: (-x["urgency_score"], -abs(x["delta_pct"])))


def format_telemetry_section(
    tel: dict[str, Any],
    stack_info: dict[str, Any],
    ram_top: list[RamObject],
    st_layout: dict[str, Any] | None = None,
    layout_alerts: list[str] | None = None,
) -> list[str]:
    """Render deterministic Flash, Hot-Window, RAM, Stack, Selftest Layout, and Performance summary."""
    fl, rm, pf = tel["flash"], tel["ram"], tel["perf"]
    lines = [
        "## 1. Firmware Telemetry & Resource Snapshot",
        "",
        f"- **Flash Image**: `{fl['image_used']:,} B` used / `817,152 B`, **`{fl['image_free']:,} B` free** to `0x080CB000` (`.text = {fl['text_bytes']:,} B`)",
        f"- **Zero-Wait Window (`< 0x08040000`)**: Hot pins `{fl['hot_block_bytes']:,} B` (`{fl['hot_block_headroom_to_zw']:,} B` before `0x08040000`); fill ends at `0x{fl['hot_fill_end']:08X}` (`{fl['zw_overflow_bytes']:,} B` past `0x08040000`)",
        f"- **Static RAM (`96 KB`)**: `.data+.ramfunc = {rm['data_plus_ramfunc_bytes']:,} B`, `OVERLAY = max({rm['overlay_sniff_bytes']:,}, {rm['overlay_trans_bytes']:,}) B`, `.bss = {rm['bss_bytes']:,} B`, `.noinit = {rm['noinit_bytes']:,} B`, free above static = `{rm['free_above_static']:,} B`",
        f"- **Stacks (`PSP` / `MSP`)**: `PSP = {rm['psp_size']:,} B` (worst main path `{rm['main_stack_bytes']:,} B + 104 B`, **`{rm['psp_margin_bytes']:,} B` margin**); `MSP = {rm['msp_size']:,} B` (nested ISRs `{rm['isr_nested_bytes']:,} B`)",
        f"- **Zero-Wait Heat**: `{pf['zw_entries']}` hot entries (`{pf['zw_kept_heat']}` sampled heat in ZW, `{pf['zw_spill_heat']}` spilled across `{pf.get('zw_spill_count', len(pf['zw_spills']))}` entries)",
    ]
    if st_layout and "room_slack_bytes" in st_layout:
        across = st_layout.get("ship_across")
        across_s = f"`{across['name']}` ({across['size']} B @ `0x{across['addr']:08X}`)" if across else "none"
        lines.append(
            f"- **Selftest `--match` Layout**: room `{st_layout['room_slack_bytes']:,} B` (to the crossing function, less {ZW_MATCH_MARGIN} B margin), "
            f"cold bodies need `{st_layout.get('bodies_cold_need_bytes', 0):,} B` (miss `{st_layout.get('room_miss_bytes', 0):,} B`), unused `{st_layout['unused_slack_bytes']:,} B`, "
            f"`bodies_zw={st_layout.get('bodies_zw', [])}`, `bodies_cold={st_layout.get('bodies_cold', [])}`, crossing={across_s}"
        )
    all_alerts = list(tel["alerts"]) + list(layout_alerts or [])
    if all_alerts:
        lines += ["", "### Deterministic Alerts"] + [f"- **{a}**" for a in all_alerts]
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
    zw_results: list[dict[str, Any]] | None = None,
    diff_results: list[dict[str, Any]] | None = None,
    triage_results: list[dict[str, Any]] | None = None,
    st_layout: dict[str, Any] | None = None,
    layout_alerts: list[str] | None = None,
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
    lines += format_telemetry_section(tel, stack_info or {}, ram_objects or [], st_layout=st_layout, layout_alerts=layout_alerts)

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

    if zw_results:
        lines += [
            "## 5. Zero-Wait `<0x08040000` Occupant Eviction Audit (Decision 2)",
            "",
            "| Rank | Priority | ZW Size | Heat | Class | Evict ROI | Safety | Cause | Symbol |",
            "|---:|---:|---:|---:|---|---:|---:|---|---|",
        ]
        for idx, r in enumerate(zw_results, 1):
            ans = r["decision"]["answers"]
            lines.append(
                f"| {idx} | {r['priority_score']:.1f} | {r['elf_bytes']} B | {r['heat']:.1f} | `{r['zw_kind']}` | "
                f"{ans.get('zw_eviction_roi', {}).get('value', 0.0):.2f}/3 | "
                f"{ans.get('refactor_safety', {}).get('value', 0.0):.2f}/2 | "
                f"`{ans.get('primary_zw_bloat_cause', {}).get('value', '-')}` | `{r['name']}` (`{r['source_path']}:{r['line']}`) |"
            )
            _append_noul_flags(lines, ans, 8)
        lines.append("")

    if diff_results:
        lines += [
            "## 6. Diff Zero-Wait Crowding Guard (Decision 2)",
            "",
            "| File | Hot? | ZW Bytes | Risk | Safety | Verdict |",
            "|---|---|---:|---:|---:|---|",
        ]
        for r in diff_results:
            ans = r["decision"]["answers"]
            lines.append(
                f"| `{r['path']}` | {'yes' if r['is_hot_file'] else 'no'} | {r['bytes_in_zw']} B | "
                f"{r['risk_score']:.2f}/3 | {ans.get('refactor_safety', {}).get('value', 0.0):.2f}/2 | "
                f"`{ans.get('diff_zw_verdict', {}).get('value', '-')}` |"
            )
            _append_noul_flags(lines, ans, 5)
        lines.append("")

    if triage_results:
        lines += [
            "## 7. Perf-Check Regression Triage (Decision 2)",
            "",
            "| Check | Delta | Urgency | BODY Placement | Action |",
            "|---|---:|---:|---|---|",
        ]
        for r in triage_results:
            ans = r["decision"]["answers"]
            lines.append(
                f"| `{r['check_name']}` | {r['delta_pct']:+.1f}% | {r['urgency_score']:.2f}/3 | {r['body_status']} | "
                f"`{ans.get('triage_action', {}).get('value', '-')}` |"
            )
            _append_noul_flags(lines, ans, 4)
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


def _hot_src_files(root: Path) -> set[str]:
    """Mirror Makefile HOT_SRC_FILES detection across src/."""
    out: set[str] = set()
    src_dir = root / "src"
    if not src_dir.is_dir():
        return out
    hot_re = re.compile(r"\bK2_HOT(?:_DATA)?\b")
    for p in src_dir.rglob("*.cpp"):
        txt = re.sub(r"//[^\n]*|/\*.*?\*/", "", p.read_text(errors="replace"), flags=re.S)
        if hot_re.search(txt):
            out.add(rel_workspace_path(str(p)))
    return out


def _eval_batch(ex: concurrent.futures.ThreadPoolExecutor, items: list[tuple[Any, str, int]], mk_rec: Any, questions: dict[str, dict[str, Any]], api_key: str, model: str) -> list[Any]:
    futs = [ex.submit(lambda it=it: {**mk_rec(it[0], it[2]), "decision": call_decisions_rest(it[1], api_key=api_key, model=model, questions=questions)}) for it in items]
    return [f.result() for f in futs]


PERF_EMPTY_WARNING = "WARNING: perf log parsed 0 checks: nothing to triage; is it the perf_gate output?"


def make_run_dir(out_dir: Path, label: str, now: datetime.datetime | None = None) -> Path:
    """Create <out>/<YYYYmmdd-HHMMSS>-<label>/ (suffix -N on a collision) so no run overwrites another."""
    stamp = (now or datetime.datetime.now()).strftime("%Y%m%d-%H%M%S")
    base = out_dir / f"{stamp}-{label}"
    run = base
    n = 2
    while run.exists():
        run = out_dir / f"{base.name}-{n}"
        n += 1
    run.mkdir(parents=True)
    return run


def point_latest(out_dir: Path, run_dir: Path) -> None:
    """Make <out>/latest the newest run: a symlink, or latest.txt holding the folder name if symlinks fail."""
    link = out_dir / "latest"
    try:
        if link.is_symlink() or link.is_file():
            link.unlink()
        link.symlink_to(run_dir.name, target_is_directory=True)
    except OSError:
        (out_dir / "latest.txt").write_text(run_dir.name + "\n")


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--tsv", type=Path, help="functions.tsv from tools/size_report.py (defaults to latest in runs/size/)")
    ap.add_argument("--build", default="build", help="build directory containing open_k2.elf and cg/*.ci (default: build)")
    ap.add_argument("--selftest-build", default="build-selftest", help="K2_SELFTEST=1 build dir for ZW layout checks (default: build-selftest)")
    ap.add_argument("--domains", default="all", help="comma-separated subset of flash,ram,perf,zw or 'all' (default: all)")
    ap.add_argument("--top", type=int, default=20, help="flash/stack hotspots to audit (default: 20)")
    ap.add_argument("--ram-top", type=int, default=15, help="static RAM/.rodata objects to audit (default: 15)")
    ap.add_argument("--perf-top", type=int, default=15, help="hot/spilled functions to audit (default: 15)")
    ap.add_argument("--zw-top", type=int, default=12, help="<0x08040000 zero-wait occupants to audit for eviction (default: 12)")
    ap.add_argument("--diff", metavar="REV", help="audit git diff against REV (e.g. HEAD~1 or 'staged') for ZW crowding risk")
    ap.add_argument("--perf-log", metavar="PATH", help="perf-check output file (or '-' for stdin) to triage regressions with layout context")
    ap.add_argument("--perf-base", metavar="DIR", help="baseline selftest build dir (open_k2.elf, e.g. runs/perf-cmp/<version>) to classify each --perf-log check as code, placement or both")
    ap.add_argument("--perf-cur", metavar="DIR", help="current selftest build dir for --perf-base (default: --selftest-build)")
    ap.add_argument("--prev-layout", type=Path, help="previous layout JSON to diff against (default: <out>/last-layout.json if present)")
    ap.add_argument("--save-layout", action="store_true", help="save current ZW/selftest layout snapshot to <out>/last-layout.json")
    ap.add_argument("--fail-on-risk", type=float, default=None, help="exit 3 if any --diff file reaches ZW risk >= threshold (advisory: a model score, not a gate step)")
    ap.add_argument("--min-flash", type=int, default=800, help="minimum flash bytes when stack is small")
    ap.add_argument("--min-frame", type=int, default=128, help="minimum stack frame bytes when flash is small")
    ap.add_argument("--max-lines", type=int, default=200, help="max source lines per function slice")
    ap.add_argument("--model", default=DEFAULT_MODEL, help=f"Decisions model (default: {DEFAULT_MODEL})")
    ap.add_argument("--workers", type=int, default=4, help="parallel API requests (default: 4)")
    ap.add_argument("--dry-run", action="store_true", help="print full telemetry, targets, and cost estimate without calling API")
    ap.add_argument("--allow-stale", action="store_true", help="audit a build older than the sources anyway (the report says so)")
    ap.add_argument("--out", type=Path, help="output directory (default: runs/decision-audit)")
    a = ap.parse_args(argv)

    want = {"flash", "ram", "perf", "zw"} if a.domains == "all" else {d.strip() for d in a.domains.split(",") if d.strip()}
    if a.diff or a.perf_log:
        if a.domains == "all":
            want = set()  # focused diff/perf-triage run unless user explicitly also passed domains
    build_dir = resolve_build_dir(a.build, ROOT)
    st_dir = resolve_build_dir(a.selftest_build, ROOT)
    out_dir = a.out or (ROOT / "runs" / "decision-audit")

    ship, st = describe_build_dir(build_dir, ROOT), describe_build_dir(st_dir, ROOT)
    for note in format_build_note("shipping", ship) + format_build_note("selftest", st):
        print(note, file=sys.stderr if note.startswith("WARNING") else sys.stdout)
    stale = [f"STALE {label} build: {i['stale']}" for label, i in (("shipping", ship), ("selftest", st)) if i.get("stale")]
    tsv = a.tsv or latest_functions_tsv(ROOT, ship["version"] or "")
    if a.tsv and tsv_image(a.tsv) != ship["version"]:
        stale.append(f"STALE size report {a.tsv}: it measured {tsv_image(a.tsv) or 'an unrecorded image'}, the shipping build is {ship['version'] or 'unknown'}")
    if stale and not a.allow_stale:
        print("\n".join(["REFUSED, nothing audited:"] + [f"  {s}" for s in stale] + [
            "Rebuild both images (make gate-quick, or make docker-build and the K2_SELFTEST=1 build), then python3 tools/size_report.py.",
            "--allow-stale audits the old image anyway."]), file=sys.stderr)
        return 5
    elf_path = build_dir / "open_k2.elf"
    secs, elf_syms, mangled_elf = run_host_elf_tools(elf_path)
    zw_entries = parse_zw_hot(ROOT / "tools" / "zw_hot.txt")
    stack_info = collect_stack_info(build_dir, ROOT)
    tel = collect_system_telemetry(secs, elf_syms, mangled_elf, stack_info, zw_entries, ROOT / "tools" / "perf_baseline.json")
    st_layout = collect_selftest_layout(st_dir, secs, elf_syms)

    prev_layout_path = a.prev_layout or (out_dir / "last-layout.json")
    prev_layout = json.loads(prev_layout_path.read_text(errors="replace")) if prev_layout_path.is_file() else {}
    layout_alerts = stale + diff_layouts(prev_layout, st_layout)
    if tsv is None and "flash" in want:
        note = f"No size report of image {ship['version'] or 'unknown'} (python3 tools/size_report.py): flash targets come without inline origins"
        print(f"WARNING: {note}", file=sys.stderr)
        layout_alerts = layout_alerts + [note]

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

    hot_start = next((s["addr"] for s in elf_syms if s["name"] == "__hot_start"), 0)
    zw_cands: list[tuple[ZwOccupant, str, int]] = []
    if "zw" in want:
        for z in collect_zw_occupants(zw_entries, mangled_elf, elf_syms, inlined=inlined)[: a.zw_top]:
            pl = build_zw_payload(z, ROOT, max_lines=a.max_lines, window_start=hot_start)
            zw_cands.append((z, pl, estimate_tokens(pl)))

    diff_cands: list[tuple[DiffTarget, str, int]] = []
    if a.diff:
        for d in collect_diff_zw_targets(a.diff, ROOT, elf_syms, _hot_src_files(ROOT)):
            pl = build_diff_payload(d, st_layout)
            diff_cands.append((d, pl, estimate_tokens(pl)))

    triage_cands: list[tuple[PerfRegressionCase, str, int]] = []
    perf_verdicts: list[dict[str, Any]] = []
    perf_log_empty = False
    if a.perf_log:
        perf_txt = sys.stdin.read() if a.perf_log == "-" else Path(a.perf_log).read_text(errors="replace")
        diff_stat = subprocess.run(["git", "diff", "--stat", "HEAD~5..HEAD"], cwd=ROOT, capture_output=True, text=True).stdout.strip()
        base_img = cur_img = None
        if a.perf_base:
            try:
                base_img = load_image(resolve_build_dir(a.perf_base, ROOT))
                cur_img = load_image(resolve_build_dir(a.perf_cur, ROOT) if a.perf_cur else st_dir)
            except (RuntimeError, OSError) as e:
                print(f"WARNING: code-vs-placement classifier skipped: {e}", file=sys.stderr)
        track_dir = resolve_build_dir("runs/size-track", ROOT)
        for c in parse_perf_log(perf_txt, st_layout, layout_alerts, diff_stat=diff_stat):
            if base_img and cur_img and c.delta_pct:
                c.verdict = build_verdict(base_img, cur_img, c.check_name, track_dir, ROOT)
                perf_verdicts.append({"delta_pct": c.delta_pct, **c.verdict})
            pl = build_perf_triage_payload(c)
            triage_cands.append((c, pl, estimate_tokens(pl)))
        if not triage_cands:
            print(PERF_EMPTY_WARNING, file=sys.stderr)
            layout_alerts = list(layout_alerts) + [PERF_EMPTY_WARNING]
            perf_log_empty = True

    all_lists = (flash_cands, ram_cands, perf_cands, zw_cands, diff_cands, triage_cands)
    total_tok = sum(t for lst in all_lists for _, _, t in lst)
    est_cost = (total_tok / 1_000_000.0) * INPUT_COST_PER_M
    print("\n".join(format_telemetry_section(tel, stack_info, all_ram, st_layout=st_layout, layout_alerts=layout_alerts)))
    print(
        f"Selected targets: flash/stack={len(flash_cands)}, ram/static={len(ram_cands)}, "
        f"perf/hot={len(perf_cands)}, zw/evict={len(zw_cands)}, diff={len(diff_cands)}, triage={len(triage_cands)} "
        f"(~{total_tok:,} input tokens, est. ${est_cost:.5f}, $0 output)"
    )

    if a.save_layout and not a.dry_run:
        out_dir.mkdir(parents=True, exist_ok=True)
        (out_dir / "last-layout.json").write_text(json.dumps(st_layout, indent=2) + "\n")

    if a.perf_base and not a.perf_log:
        print("WARNING: --perf-base needs --perf-log (the checks to classify)", file=sys.stderr)
    if a.dry_run:
        if perf_verdicts:
            print("\n" + "\n".join(format_verdict_section(perf_verdicts)))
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
        if zw_cands:
            print("\nZero-Wait <0x08040000 Eviction candidates:")
            for i, (z, _, tok) in enumerate(zw_cands, 1):
                print(f"  {i:2d}. {z.elf_bytes:5d} B @ 0x{z.elf_addr:08X}  heat={z.heat:6.1f}  {z.zw_kind:11s}  ~{tok:5d} tok  {z.name}")
        if diff_cands:
            print("\nDiff ZW Crowding candidates:")
            for i, (d, _, tok) in enumerate(diff_cands, 1):
                print(f"  {i:2d}. hot={d.is_hot_file}  zw={d.bytes_in_zw:5d} B  ~{tok:5d} tok  {d.path}")
        if triage_cands:
            print("\nPerf Regression Triage candidates:")
            for i, (c, _, tok) in enumerate(triage_cands, 1):
                print(f"  {i:2d}. {c.check_name:14s} {c.delta_pct:+6.1f}%  ~{tok:4d} tok  {c.body_status}")
        if a.save_layout:
            out_dir.mkdir(parents=True, exist_ok=True)
            (out_dir / "last-layout.json").write_text(json.dumps(st_layout, indent=2) + "\n")
            print(f"\nSaved layout snapshot to {out_dir / 'last-layout.json'}")
        return 0

    api_key = os.environ.get("GEMINI_API_KEY") or os.environ.get("GOOGLE_API_KEY")
    if not api_key:
        print("Set GEMINI_API_KEY (or GOOGLE_API_KEY) to run live Gemini Decision 2 calls, or pass --dry-run.", file=sys.stderr)
        return 2

    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, a.workers)) as ex:
        f_res = rank_findings(_eval_batch(ex, flash_cands, lambda h, t: {"name": h.name, "source_path": h.source_path, "line": h.line, "flash_bytes": h.flash_bytes, "stack_bytes": h.stack_bytes, "on_main_chain": h.on_main_chain, "on_isr_chain": h.on_isr_chain, "est_tokens": t}, FLASH_STACK_QUESTIONS, api_key, a.model))
        r_res = rank_ram_findings(_eval_batch(ex, ram_cands, lambda r, t: {"name": r.name, "section": r.section, "addr": r.addr, "size_bytes": r.size_bytes, "source_path": r.source_path, "line": r.line, "exceeds_4kb": r.exceeds_4kb, "est_tokens": t}, RAM_QUESTIONS, api_key, a.model))
        p_res = rank_perf_findings(_eval_batch(ex, perf_cands, lambda p, t: {"name": p.name, "source_path": p.source_path, "line": p.line, "heat": p.heat, "elf_bytes": p.elf_bytes, "elf_addr": p.elf_addr, "spilled_zw": p.spilled_zw, "est_tokens": t}, PERF_QUESTIONS, api_key, a.model))
        z_res = rank_zw_findings(_eval_batch(ex, zw_cands, lambda z, t: {"name": z.name, "source_path": z.source_path, "line": z.line, "elf_bytes": z.elf_bytes, "elf_addr": z.elf_addr, "zw_kind": z.zw_kind, "placed_by": z.placed_by, "heat": z.heat, "est_tokens": t}, ZW_EVICT_QUESTIONS, api_key, a.model))
        d_res = rank_diff_findings(_eval_batch(ex, diff_cands, lambda d, t: {"path": d.path, "is_hot_file": d.is_hot_file, "hot_syms_in_file": d.hot_syms_in_file, "bytes_in_zw": d.bytes_in_zw, "est_tokens": t}, DIFF_ZW_QUESTIONS, api_key, a.model))
        t_res = rank_perf_triage_findings(_eval_batch(ex, triage_cands, lambda c, t: {"check_name": c.check_name, "delta_pct": c.delta_pct, "cycles_note": c.cycles_note, "body_status": c.body_status, "est_tokens": t}, PERF_TRIAGE_QUESTIONS, api_key, a.model))

    label = "+".join(sorted(want) + (["diff"] if a.diff else []) + (["perf-log"] if a.perf_log else [])) or "none"
    run_dir = make_run_dir(out_dir, label)
    md = format_markdown_report(
        f_res, a.model, tel=tel, stack_info=stack_info, ram_objects=all_ram,
        ram_results=r_res, perf_results=p_res, zw_results=z_res, diff_results=d_res, triage_results=t_res,
        st_layout=st_layout, layout_alerts=layout_alerts,
    )
    banner = "".join(f"> **{s}**\n" for s in stale) + ("\n" if stale else "")
    md = f"{banner}Image: `{ship['version'] or 'unknown'}`, HEAD `{ship['head']}`\n\n" + md
    if perf_log_empty:
        md = f"**{PERF_EMPTY_WARNING}**\n\n" + md
    if perf_verdicts:
        md += "\n" + "\n".join(format_verdict_section(perf_verdicts))
    payload_json = {
        "model": a.model, "image": ship["version"], "head": ship["head"], "stale": stale, "telemetry": tel, "selftest_layout": st_layout, "layout_alerts": layout_alerts,
        "flash_stack": f_res, "ram_static": r_res, "perf_hot": p_res, "zw_evict": z_res,
        "diff_zw": d_res, "perf_triage": t_res, "perf_verdicts": perf_verdicts,
    }
    (run_dir / "report.json").write_text(json.dumps(payload_json, indent=2) + "\n")
    (run_dir / "report.md").write_text(md)
    (run_dir / "layout.json").write_text(json.dumps(st_layout, indent=2) + "\n")  # last-layout.json moves only with --save-layout
    if f_res:
        (run_dir / "backlog.json").write_text(json.dumps(f_res, indent=2) + "\n")
        (run_dir / "backlog.md").write_text(banner + format_markdown_report(f_res, a.model))
    point_latest(out_dir, run_dir)
    print("\n" + md)
    print(f"Saved run to {run_dir} (also {out_dir / 'latest'}): report.md, report.json, layout.json")
    if a.fail_on_risk is not None and any(r["risk_score"] >= a.fail_on_risk for r in d_res):
        print(f"FAIL: diff ZW crowding risk exceeded threshold ({a.fail_on_risk})", file=sys.stderr)
        return 3
    if perf_log_empty:
        return 4  # the report is saved, but an empty triage must not look like a clean run
    return 0


if __name__ == "__main__":
    sys.exit(main())
