# AGENTS.md

## Context Control (High Priority)

Overrides built-in parallel pre-reading and whole-file reading defaults. Keep working context lean and preserve prompt cache.

- **Narrow search, focused reading (no blanket pre-reading)**: To locate code, first use `rg -l` / `rg -n` to pin down exact files and line numbers, then read only the files to be modified or their direct call chain. No speculative batch parallel `read_file` calls (`<= 3` uncertain files read in parallel per turn), and never bulk-read a directory or `docs/research/` up front.
- **Read large files in sections**: For files over 200 lines, never call `read_file` without `StartLine` and `EndLine`. First locate target lines with `rg -n`, then read only the needed range (`<= 200` lines per read). Only read top-of-file includes/declarations when edits require them.
- **Limit `run_command` output**:
  - Scope searches to relevant trees (`src/ include/ tests/ tools/`) and skip noisy paths (`third_party/`, `build*/`, `host-build*/`, `runs/`, e.g. `-g '!third_party/**'`).
  - When running `rg`, `find`, `git diff`, `git log`, or `ls`, default to `-l`, `--stat`, `-m 20`, or `| head -n 60` so output stays under the 10 KB truncation limit and never triggers a follow-up read of background logs.
  - Filter verbose build/test output (e.g. `| tail -n 40` or error/summary lines) instead of dumping full logs.
- **Use subagents selectively (protect prompt cache)**: Subagents start with a cold context and duplicate reads between main and subagent sessions. Prefer narrow `rg` + sectioned `read_file` in the main session for routine lookups, localized bugs, and small edits; reserve subagents/swarms for genuinely broad multi-module investigations or parallel isolated worktree implementations.

## K2 Skills & Agent Roles (`.agents/skills/`)

- **Always load before coding/UI work**: `.agents/skills/k2-firmware-standards/SKILL.md` (firmware rules, budgets, gate) and `.agents/skills/k2-micro-gui/SKILL.md` (208x240 twin-rail kit — never reinvent UI elements).
- **Role runbooks**: load `k2-dev` (implementation), `k2-qa` (read-only UI QA), or `k2-qa-hw` (hardware verification; always assert `Rd` via `pd attach` / `charger-test start` before reporting a cold USB-C charger as missing).

## Project Orientation (Read on Demand)

Open only the doc section relevant to the current task:

- **Before changing PD attach, Auto-CRC, Request timing or Hard Reset handling**: read the conflict table in `docs/features/CHARGER_QUIRKS.md` ("PD constraints that pull against each other"), keep its guard tests green and rerun its chargers. A fix for one charger there has broken another.
- Feature status, known bugs, and next-up priorities: `docs/ROADMAP.md` (what is left to do), `docs/ROADMAP_CHECKS.md` (built, waiting for a hardware check), `docs/ROADMAP_DONE.md` (finished, one line each). Search with `rg -n docs/ROADMAP*.md`
- Doc index: `docs/README.md`
- Build, gate and debug: `docs/dev/HANDOFF.md`
- The board (MCU, memory, pins, ports): `docs/hardware/K2.md`
- Coding standards: `docs/dev/CODING_STANDARDS.md`
- Commit message format: `docs/dev/CODING_STANDARDS.md` rule 6b
- UI layout & design spec: `docs/ui/UI_DESIGN.md`
- Hardware test procedures: `docs/dev/HW_TEST_PROCEDURES.md`

## Roadmap Tracking (`docs/ROADMAP.md`)

Every agent working on this repository must reference and maintain `docs/ROADMAP.md`:

- **Before starting work**: Search `docs/ROADMAP*.md` (`rg -n`) for existing entries so work aligns with prior specs, root-cause notes, and priorities.
- **After completing work or finding bugs**: Update `docs/ROADMAP.md` with your progress — mark completed/partial items with the commit hash and add newly discovered bugs or follow-ups under `## Current bugs`. When only a hardware check is left, move the entry to `docs/ROADMAP_CHECKS.md` with its steps; when it is finished, reduce it to one line in `docs/ROADMAP_DONE.md`.
- **Hardware verification honesty**: Only mark an item `verified` / move it to `docs/ROADMAP_DONE.md` (with date, hardware setup, and evidence) after observing it on a real K2, with the evidence as facts (numbers, log lines); `runs/` is local, so never cite its paths in tracked files. Passing host tests alone stays `not verified`.

## Critical Workflow & Hardware Guardrails

- **Host tests**: `make K2_WERROR=1 host-build/<test_name>` and run `./host-build/<test_name>` (e.g. `test_pd_link`, `test_ui_connection_page`).
- **Firmware build & gate**: `make docker-build K2_WERROR=1` (no host ARM toolchain); `make gate-quick` is the everyday gate, `make gate` the full one, about once per version bump.
- **Physical K2 hardware (strict)**:
  - **Always ask the user first** before flashing, rebooting, or running `tools/k2_remote.py`, `tools/k2_flasher.py`, or `make smoke` against a connected K2 — the device may be in active use.
  - **Never pass `--no-backup`** to `tools/k2_flasher.py`, except to recover a K2 that a failed flash left in the bootloader, when a full backup of that K2 is already on disk.
- **Public tree**: keep vendor docs, stock-firmware mentions, personal details and home paths out of it. Spec text only in the spec references in `docs/protocols/` (`*_SPEC_REFERENCE.md`), which may quote the public specs. Name docs by theme; dated names only in `docs/handoff/`.
- **Git hygiene**: Never `git push`, create tags, or stage `.claude/` / `.agents/`. Always use explicit `git add <paths>`.