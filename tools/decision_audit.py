#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Triage flash and stack hotspots with Gemini Decision 2 (Decisions API).

Combines the heaviest firmware functions from ``tools/size_report.py`` (``functions.tsv``)
with stack-frame / call-chain data from ``tools/stack_depth.py`` (``build/cg``), extracts
each candidate's source slice, and evaluates structured ``noul`` / ``choice`` / ``score``
questions via ``gemini-decision-2`` to produce a ranked byte-savings backlog.

Usage:
    python3 tools/decision_audit.py --dry-run --top 25
    GEMINI_API_KEY=... python3 tools/decision_audit.py --top 25
    GEMINI_API_KEY=... python3 tools/decision_audit.py --tsv runs/size/.../functions.tsv --top 30
"""
from __future__ import annotations

import argparse
import concurrent.futures
import dataclasses
import json
import os
import re
import sys
import urllib.error
import urllib.request
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_MODEL = "gemini-decision-2"
DECISIONS_URL = "https://generativelanguage.googleapis.com/v1beta/decisions"
INPUT_COST_PER_M = 0.10

sys.path.insert(0, str(Path(__file__).resolve().parent))
import stack_depth  # noqa: E402

SOURCE_PREFIXES = ("src/", "include/k2/")
CLONE_RE = re.compile(r"\s*\[clone [^\]]*\]")

QUESTIONS: dict[str, dict[str, Any]] = {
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


@dataclasses.dataclass
class Hotspot:
    name: str
    flash_bytes: int
    stack_bytes: int
    source_path: str
    line: int
    on_main_chain: bool = False
    on_isr_chain: bool = False
    inlined_from: list[tuple[str, int]] = dataclasses.field(default_factory=list)
    score: float = 0.0
    snippet: str = ""


def normalize_sym(name: str) -> str:
    """Normalize demangled symbol name so functions.tsv and stack_depth entries match."""
    s = CLONE_RE.sub("", name).strip()
    s = s.replace("(anonymous namespace)::", "")
    s = re.sub(r"std::span<([^>]*?), 4294967295u>", r"span<\1>", s)
    return s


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


def collect_stack_info(build_dir: str = "build", root: Path = ROOT) -> tuple[dict[str, int], set[str], set[str]]:
    """Collect per-function stack frame sizes and worst-chain membership from build/cg."""
    cg_dir = root / build_dir / "cg"
    files = stack_depth.ci_files([str(cg_dir)], str(root / build_dir))
    if not files:
        return {}, set(), set()
    g = stack_depth.Graph(*stack_depth.load_text(p.read_text(errors="replace") for p in files), resolve=True)
    tiers, _, _ = stack_depth.source_tiers()
    res = stack_depth.analyze(g, stack_depth.MAIN_ROOT, None, tiers)

    frames: dict[str, int] = {}
    for raw, fbytes in g.frame.items():
        if not fbytes:
            continue
        key = normalize_sym(g.dm.get(raw, raw))
        if fbytes > frames.get(key, 0):
            frames[key] = fbytes

    main_chain = {normalize_sym(g.dm.get(n, n)) for n in res["main"][1]}
    isr_chain: set[str] = set()
    for _, (_, ch) in res["isr"].items():
        isr_chain.update(normalize_sym(g.dm.get(n, n)) for n in ch)
    return frames, main_chain, isr_chain


def extract_function_slice(
    file_path: Path, start_line: int, max_lines: int = 200, context_before: int = 6
) -> str:
    """Extract a function body starting near start_line using brace depth tracking."""
    if not file_path.is_file() or start_line <= 0:
        return ""
    lines = file_path.read_text(errors="replace").splitlines()
    idx0 = max(0, start_line - 1 - context_before)
    idx_start = max(0, start_line - 1)
    if idx_start >= len(lines):
        return ""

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


def merge_hotspots(
    flash_spots: list[Hotspot],
    frames: dict[str, int],
    main_chain: set[str],
    isr_chain: set[str],
    inlined: dict[str, list[tuple[str, int]]] | None = None,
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
        if h.flash_bytes < min_flash and h.stack_bytes < min_frame:
            continue
        chain_bonus = 1.35 if (h.on_main_chain or h.on_isr_chain) else 1.0
        h.score = (h.flash_bytes + h.stack_bytes * 8.0) * chain_bonus
        merged.append(h)
    merged.sort(key=lambda x: (-x.score, -x.flash_bytes, x.name))
    return merged


def build_input_payload(h: Hotspot, root: Path = ROOT, max_lines: int = 200) -> str:
    """Format the shared prompt input for one hotspot."""
    snippet = h.snippet or extract_function_slice(root / h.source_path, h.line, max_lines=max_lines)
    flags = []
    if h.on_main_chain:
        flags.append("ON_WORST_MAIN_STACK_CHAIN")
    if h.on_isr_chain:
        flags.append("ON_ISR_STACK_CHAIN")
    flag_s = ", ".join(flags) if flags else "none"
    inlined_s = (
        "\nLTO inlined from other files: " + ", ".join(f"{f} ({b} B)" for f, b in h.inlined_from)
        if h.inlined_from
        else ""
    )
    return (
        f"Target: open-k2-firmware (AT32F403A Cortex-M4F, bare-metal C++23, no heap, -Os)\n"
        f"Symbol: {h.name}\n"
        f"Location: {h.source_path}:{h.line}\n"
        f"Flash bytes: {h.flash_bytes} B\n"
        f"Stack frame: {h.stack_bytes} B\n"
        f"Stack chain flags: {flag_s}{inlined_s}\n\n"
        f"=== C++ SOURCE SLICE ===\n{snippet}\n"
    )


def estimate_tokens(text: str) -> int:
    """Rough 4 chars/token estimate for cost preview."""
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
    questions: dict[str, dict[str, Any]] = QUESTIONS,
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
    """Rank audited hotspots by expected byte/stack ROI weighted by size and safety."""
    for r in results:
        ans = r["decision"]["answers"]
        flash_roi = ans.get("flash_roi", {}).get("value", 0.0)
        stack_roi = ans.get("stack_ram_roi", {}).get("value", 0.0)
        safety = ans.get("refactor_safety", {}).get("value", 1.0)
        # Priority combines expected ROM+RAM ROI, actual symbol size, and safety multiplier.
        size_factor = (r["flash_bytes"] / 1000.0) + (r["stack_bytes"] / 128.0)
        safety_mult = 0.65 + 0.25 * safety
        r["priority_score"] = round((flash_roi * 1.4 + stack_roi * 1.1) * max(1.0, size_factor) * safety_mult, 2)
    return sorted(results, key=lambda x: (-x["priority_score"], -x["flash_bytes"]))


def format_markdown_report(results: list[dict[str, Any]], model: str) -> str:
    """Format ranked findings as a concise Markdown optimization backlog."""
    lines = [
        f"# Gemini Decision 2 Optimization Backlog (`{model}`)",
        "",
        "| Rank | Priority | Flash | Stack | Flash ROI | Stack ROI | Safety | Primary Driver | Symbol |",
        "|---:|---:|---:|---:|---:|---:|---:|---|---|",
    ]
    for idx, r in enumerate(results, 1):
        ans = r["decision"]["answers"]
        f_roi = ans.get("flash_roi", {}).get("value", 0.0)
        s_roi = ans.get("stack_ram_roi", {}).get("value", 0.0)
        safe = ans.get("refactor_safety", {}).get("value", 0.0)
        driver = ans.get("primary_driver", {}).get("value", "-")
        chain = " [chain]" if (r["on_main_chain"] or r["on_isr_chain"]) else ""
        lines.append(
            f"| {idx} | {r['priority_score']:.1f} | {r['flash_bytes']} B | {r['stack_bytes']} B{chain} | "
            f"{f_roi:.2f}/3 | {s_roi:.2f}/3 | {safe:.2f}/2 | `{driver}` | `{r['name']}` (`{r['source_path']}:{r['line']}`) |"
        )
        flagged = [
            f"{k}={v['value']:.2f}"
            for k, v in ans.items()
            if v.get("type") == "noul" and float(v.get("value", 0.0)) >= 0.60
        ]
        if flagged:
            lines.append(f"| | | | | | | | Flags: {', '.join(flagged)} | |")
    return "\n".join(lines) + "\n"


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--tsv", type=Path, help="functions.tsv from tools/size_report.py (defaults to latest in runs/size/)")
    ap.add_argument("--build", default="build", help="build directory containing cg/*.ci (default: build)")
    ap.add_argument("--top", type=int, default=20, help="number of top merged hotspots to audit (default: 20)")
    ap.add_argument("--min-flash", type=int, default=800, help="minimum flash bytes when stack is small")
    ap.add_argument("--min-frame", type=int, default=128, help="minimum stack frame bytes when flash is small")
    ap.add_argument("--max-lines", type=int, default=200, help="max source lines per function slice")
    ap.add_argument("--model", default=DEFAULT_MODEL, help=f"Decisions model (default: {DEFAULT_MODEL})")
    ap.add_argument("--workers", type=int, default=4, help="parallel API requests (default: 4)")
    ap.add_argument("--dry-run", action="store_true", help="prepare slices and print token/cost estimate without calling API")
    ap.add_argument("--out", type=Path, help="output directory (default: runs/decision-audit)")
    a = ap.parse_args(argv)

    tsv = a.tsv or latest_functions_tsv(ROOT)
    if tsv is None or not tsv.is_file():
        print("No functions.tsv found; run `python3 tools/size_report.py --no-inline` first.", file=sys.stderr)
        return 2

    spots = parse_functions_tsv(tsv)
    inlined = parse_inline_tsv(tsv.parent / "inline.tsv")
    frames, main_ch, isr_ch = collect_stack_info(a.build, ROOT)
    candidates = merge_hotspots(
        spots, frames, main_ch, isr_ch, inlined=inlined, min_flash=a.min_flash, min_frame=a.min_frame
    )[: a.top]

    prepared: list[tuple[Hotspot, str, int]] = []
    for h in candidates:
        payload = build_input_payload(h, ROOT, max_lines=a.max_lines)
        prepared.append((h, payload, estimate_tokens(payload)))

    total_tokens = sum(tok for _, _, tok in prepared)
    est_cost = (total_tokens / 1_000_000.0) * INPUT_COST_PER_M
    print(f"Source TSV: {tsv}")
    print(f"Stack data: {len(frames)} framed functions ({len(main_ch)} on worst main chain)")
    print(f"Selected {len(prepared)} hotspots (~{total_tokens:,} input tokens, est. ${est_cost:.5f}, $0 output)")

    if a.dry_run:
        print("\nTop candidates (dry-run):")
        for i, (h, _, tok) in enumerate(prepared, 1):
            ch = " [CHAIN]" if (h.on_main_chain or h.on_isr_chain) else ""
            print(f"  {i:2d}. {h.flash_bytes:5d} B flash  {h.stack_bytes:4d} B stack{ch:8s}  ~{tok:5d} tok  {h.source_path}:{h.line}  {h.name}")
        return 0

    api_key = os.environ.get("GEMINI_API_KEY") or os.environ.get("GOOGLE_API_KEY")
    if not api_key:
        print("Set GEMINI_API_KEY (or GOOGLE_API_KEY) to run live Gemini Decision 2 calls, or pass --dry-run.", file=sys.stderr)
        return 2

    def eval_one(item: tuple[Hotspot, str, int]) -> dict[str, Any]:
        h, payload, tok = item
        dec = call_decisions_rest(payload, api_key=api_key, model=a.model)
        return {
            "name": h.name,
            "source_path": h.source_path,
            "line": h.line,
            "flash_bytes": h.flash_bytes,
            "stack_bytes": h.stack_bytes,
            "on_main_chain": h.on_main_chain,
            "on_isr_chain": h.on_isr_chain,
            "est_tokens": tok,
            "decision": dec,
        }

    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, a.workers)) as ex:
        results = list(ex.map(eval_one, prepared))

    ranked = rank_findings(results)
    out_dir = a.out or (ROOT / "runs" / "decision-audit")
    out_dir.mkdir(parents=True, exist_ok=True)
    md = format_markdown_report(ranked, a.model)
    (out_dir / "backlog.json").write_text(json.dumps(ranked, indent=2) + "\n")
    (out_dir / "backlog.md").write_text(md)
    print("\n" + md)
    print(f"Saved report to {out_dir / 'backlog.md'} and {out_dir / 'backlog.json'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
