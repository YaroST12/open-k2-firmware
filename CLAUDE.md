# CLAUDE.md

Instructions for Claude Code sessions and their subagents. Claude Code loads this file instead of AGENTS.md, which is written for other agents (Gemini).

## Orientation

- Load the skills `k2-firmware-standards` and `k2-micro-gui` before code or UI work; the k2-dev, k2-qa and k2-qa-hw runbooks hold each role's steps.
- Docs, read on demand (index: `docs/README.md`): `docs/ROADMAP.md` (what is left: decisions, bugs, features; `ROADMAP_CHECKS.md` = built, waiting for a hardware check; `ROADMAP_DONE.md` = finished, one line each), `docs/dev/HANDOFF.md` (build, gate, debug), `docs/hardware/K2.md` (the board), `docs/dev/CODING_STANDARDS.md` (code and commit rules), `docs/ui/UI_SYSTEM.md`, `docs/dev/HW_TEST_PROCEDURES.md`.
- Before changing PD attach, Auto-CRC, Request timing or Hard Reset handling: read the conflict table in `docs/features/CHARGER_QUIRKS.md` ("PD constraints that pull against each other"), keep its guard tests green and rerun its chargers.
- Host tests: `make K2_WERROR=1 host-build/<test>`, then `./host-build/<test>`. Firmware: `make docker-build K2_WERROR=1` (no host ARM toolchain).
- ROADMAP is the shared record: search it before starting work; after work, mark items with the commit hash and add new bugs under `## Current bugs`. Mark an item verified only after seeing it on a real K2, with date, setup and evidence as facts (numbers, log lines); runs/ is local, so never cite its paths in tracked files. Host tests alone leave it `not verified`.

## Roles

- The **coordinator** is the session talking to the user: it briefs workers, reviews, merges worker branches into `main` in the main checkout, gates, flashes and pushes. `main` is the one integration branch: worktrees branch off it, and work reaches it through a gated batch (see Gates and git).
- **Workers** (k2-dev, k2-qa, k2-qa-hw) work on their own branch in `.claude/worktrees/<topic>` and do what their brief says.
- Implementation in `src/ include/ tests/ tools/` goes to k2-dev (user decision). Small fixes (a few lines in one file) the coordinator makes itself on a worktree branch, gated with the next batch (user decision 2026-12-10).
- Workers (k2-dev, k2-qa, k2-qa-hw) run on Sonnet at high effort (user decision 2026-12-19).
- Up to 4 agents at once: a user limit, a backstop rather than a target. Split work by the context each part needs.
- k2-qa / k2-qa-hw check finished work: once per batch, after the gate and flash, before the push, against the batch's ROADMAP Validate steps. Send specific failures back to the worker.

## The K2: one device, shared

- **Check it is free before any command that touches it** (flash, k2_remote, ct_start, smoke): `python3 tools/k2_select.py free --k2 <id>` exits 0 (one K2 plugged in: `k2_select.py free`; on failure it names the holder's pid and command); no K2 tool process runs on that K2 (`ps -C python3 -o pid=,args= | grep -E 'k2_|ct_start|hw_smoke'`: lines with `--k2 <id>` or with no `--k2` count); no agent or other session is mid hardware task (ListAgents, your own agents). The lock covers one command only, so an agent's multi-command run leaves it free between steps. Busy: wait, or ask the user.
- **Two K2s on one PC**: `python3 tools/k2_select.py list [--ping]` shows each (USB port path, app or bootloader, hidraw, tty, serial, fw). Every K2 tool takes `--k2 <serial>` or `K2_DEVICE=<serial>` (children inherit it; `any` = no selection, tests only); with two K2s plugged in and no selector a tool refuses and lists them. Identify a K2 by its USB serial (8 hex digits, also on its K2 page): it stays the same on any port and after a reflash. Use the port path instead (`--k2 3-2.1`) for a K2 in the bootloader, for firmware before 1.4.3-578 (it reports serial 0001 on every K2) and for `tools/web_hw_run.mjs`. Tools resolve the serial to the port once at the start, so do not move a K2 to another port during a run. The lock is per K2 (`flock -n /tmp/k2-device.lock true` still works but reads busy while a tool runs on either K2). Start recorders with `--k2 <id>`, not the env alone. Never flash or run on a K2 that another agent's `--k2` names.
- Once free: flash gated builds (`python3 tools/k2_flasher.py flash --auto-dfu build/open_k2.k2`) and run k2_remote without asking.
- Ask the user first before a factory wipe, a store erase or an inline Hard Reset: the K2 may sit inline with someone's device, and saved cards are the user's data.
- The flasher always keeps its backup: it is the only way back to the stock firmware and the calibration. One exception (user decision 2026-12-21): `--no-backup` to recover a K2 that a failed flash left in the bootloader (the backup step then refuses on the half-erased app), and only when a full backup of that K2 is already on disk.
- Before any hardware run, start `python3 tools/k2_stream.py record --out <run dir>/stream --kinds log,trace,run` (moves to the background). The RAM log keeps ~100 lines and the flash ring has no decoder, so an unrecorded run cannot be debugged later.
- Run outputs go to the main checkout's `runs/` by absolute path: worktrees are removed after merge.

## Gates and git

- `make gate-quick K2_J=6` is the everyday gate, run once per batch by the coordinator (user decision 2026-12-29):
  - A worker is done when its targeted host tests and the ARM build pass and its work is committed. It runs no gate, unless the brief asks for one: risky work (PD timing, attach, Hard Reset, storage formats) gets its own.
  - The coordinator reviews the finished branches, merges them into one batch branch off `main` (`k2/batch-<date>`, a worktree with its submodules) and gates that. When it passes, `main` moves to that commit by fast-forward and is not gated again before the flash or push; docs-only commits on top need no new gate.
  - A failure goes back to the worker whose change caused it. Split the batch only when that is not clear.
  - One gate at a time on this PC. Measurement and soak jobs wait or run at low priority.
- The full `make gate K2_J=6` runs about once per version bump, before the user tags, or when a change needs what only it has (second-compiler sanitizers, build variants).
- Push: coordinator only, a gated `main`, after merging the bot's `charger: publish` commits:
  `git fetch -q origin main && git merge --no-edit origin/main && git push origin main`
- Tags and force-pushes are the user's. Stage with explicit `git add <paths>`; `.claude/` and `.agents/` stay local.
- The tree is public: keep vendor docs, stock-firmware mentions, personal details and home paths out of it. Spec text only in the spec references in `docs/protocols/` (`*_SPEC_REFERENCE.md`), which may quote the public specs (user decision 2026-12-13).
