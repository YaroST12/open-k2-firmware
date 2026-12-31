# Documentation index

Updated 2026-12-13: prose pass.

Find the doc for a job here. The root [`README.md`](../README.md) holds the project overview and the build, flash and
recovery steps. Where a doc and the code disagree, the code is right. Docs point to numbers that live in the code
(pins, geometry, colours, opcodes) and do not copy them.

Naming: a reference doc takes its theme as its name and holds facts. Dates go inside it (a status line, "measured on",
a short changelog line in its header). Dated names (handoffs, working notes) belong only in [`handoff/`](handoff/).
The gate step "doc links" (`tools/check_doc_links.py`) fails a dated name anywhere else under `docs/`, except in the
data folders.

## Hardware

| Document | Read it when |
|---|---|
| [`hardware/K2.md`](hardware/K2.md) | You need a fact about the board: MCU, clocks, flash and the zero-wait window, SRAM, option bytes, bootloader and reset, pins, FUSB302, INA, ADC, LCD, keys, power, USB |
| [`hardware/PORTS.md`](hardware/PORTS.md) | You need what each USB-C port can do (CC, Rd/Ra, spoof, the top-port tricks), with the evidence |

## Architecture

| Document | Read it when |
|---|---|
| [`architecture/ARCHITECTURE.md`](architecture/ARCHITECTURE.md) | You change code: layout, boot, module map, the PD driver model, the loop guard, the UI model, the charger runner |
| [`architecture/STORAGE.md`](architecture/STORAGE.md) | You touch flash: the flash map, the guard, the store and its volume budget, ring logs, report cards |
| [`architecture/REMOTE.md`](architecture/REMOTE.md) | You touch the USB link: HID/CDC paths, the remote protocol rules, screenshots, DFU, k2_remote, the dashboard |
| [`architecture/DEBUG_STREAMING.md`](architecture/DEBUG_STREAMING.md) | You record or debug a hardware run: every source the device holds and the live stream |

## Features

| Document | Read it when |
|---|---|
| [`features/CHARGER_TEST_FLOW.md`](features/CHARGER_TEST_FLOW.md) | You work on the charger test: units, sessions, order, verdicts |
| [`features/CHARGER_QUIRKS.md`](features/CHARGER_QUIRKS.md) | You meet odd charger behaviour (the pattern catalogue with evidence and what the firmware does), or change PD attach, Auto-CRC, Request timing or Hard Reset handling (the conflict table) |
| [`features/CONNECTION_MATRIX.md`](features/CONNECTION_MATRIX.md) | You check a hookup (power, partners, cables, orientation): what the K2 must do, evidence per row |
| [`features/PD_SPEC_CHECK.md`](features/PD_SPEC_CHECK.md) | You work on Tools > PD Spec: the checks, keys and results |
| [`features/PD_SPEC_RULES.md`](features/PD_SPEC_RULES.md) | You add or change a PD Spec rule |
| [`features/DEVICE_TWIN.md`](features/DEVICE_TWIN.md) | You work on device twins (learning and replaying a partner) |
| [`features/BATTERY_RECORDER.md`](features/BATTERY_RECORDER.md) | You work on the battery efficiency recorder |
| [`features/LOOP_PROBE.md`](features/LOOP_PROBE.md) | You work on the loop probe tool |
| [`features/QR_SHARE.md`](features/QR_SHARE.md) | You read or write a QR record: frame format, schemas, card format versions |
| [`features/EMARKER_JSON.md`](features/EMARKER_JSON.md) | You read or write a saved cable |

## Protocols

| Document | Read it when |
|---|---|
| [`protocols/FASTCHARGE_PROTOCOLS.md`](protocols/FASTCHARGE_PROTOCOLS.md) | You work on D+/D- or UFCS: what the firmware sends, with captures |
| [`protocols/CHARGING_PROTOCOL_MAP.md`](protocols/CHARGING_PROTOCOL_MAP.md) | You need which fast-charge family uses which transport and power tier |
| [`protocols/SOURCE_SINK_DETECTION.md`](protocols/SOURCE_SINK_DETECTION.md) | You work on what-is-attached detection per port |
| [`protocols/PD_SINK_REPLIES.md`](protocols/PD_SINK_REPLIES.md) | You change how the K2 answers as a PD sink |
| [`protocols/PD_EMARKER_SPEC_REFERENCE.md`](protocols/PD_EMARKER_SPEC_REFERENCE.md) | You need an e-marker / cable VDO field or limit, quoted from the public PD and Type-C specs with section numbers |
| [`protocols/PD_PPS_AVS_SPEC_REFERENCE.md`](protocols/PD_PPS_AVS_SPEC_REFERENCE.md) | You need a PPS / AVS voltage, timing or status limit, quoted from the PD spec |
| [`protocols/PD_TYPEC_BC12_SPEC_REFERENCE.md`](protocols/PD_TYPEC_BC12_SPEC_REFERENCE.md) | You need a Type-C attach / detach or BC1.2 timing or level, quoted from the specs |
| [`protocols/UFCS_SPEC_REFERENCE.md`](protocols/UFCS_SPEC_REFERENCE.md) | You need a UFCS frame, timing or limit, quoted from the T/TAF standards |

## UI

| Document | Read it when |
|---|---|
| [`ui/UI_SYSTEM.md`](ui/UI_SYSTEM.md) | You build or review a screen: grid, type, colour, every kit component, every page against its render |
| [`ui/UI_DESIGN.md`](ui/UI_DESIGN.md) | You need why a screen is the way it is: rotation, drawing cost, Home decisions, charger-test screens, keys, copy rules |
| [`ui/render_mockups.py`](ui/render_mockups.py) | You regenerate the 12 x 12 icons (gen_icons.py reads its masks) or look at the v2 mockups |

## Development

| Document | Read it when |
|---|---|
| [`dev/HANDOFF.md`](dev/HANDOFF.md) | You start: first contact with a K2, build, gate, flash, debug tools, headless dashboard QA |
| [`dev/CODING_STANDARDS.md`](dev/CODING_STANDARDS.md) | You write code or a commit message |
| [`dev/TESTING.md`](dev/TESTING.md) | You run a gate, add a host test, or extend the host world replay |
| [`dev/HW_TEST_PROCEDURES.md`](dev/HW_TEST_PROCEDURES.md) | You test on the device: safety rules, setup, one procedure per protocol or feature |
| [`dev/PROTOCOL_LAB.md`](dev/PROTOCOL_LAB.md) | You drive a protocol by hand from the CDC shell |
| [`dev/MATH_SELFTEST.md`](dev/MATH_SELFTEST.md) | You benchmark the on-device math kernels |

## Project status

| Document | Read it when |
|---|---|
| [`ROADMAP.md`](ROADMAP.md) | You pick or finish work: decisions, open bugs, features to build, ideas |
| [`ROADMAP_CHECKS.md`](ROADMAP_CHECKS.md) | You have a K2 and a charger, cable or phone on the desk: what is built but not yet seen on hardware, by setup |
| [`ROADMAP_DONE.md`](ROADMAP_DONE.md) | You look for finished work (one line each, with its commit and date) |
| [`research/`](research/) | You need the background of a decision: studies, each with a status line |
| [`dev/OPTIMIZATION.md`](dev/OPTIMIZATION.md) | You make the image smaller or the firmware faster: every technique with its measured gain, the rejected flags, traps, what is left |
| [`handoff/`](handoff/) | You hand work over or keep working notes (dated names allowed here only) |

## For users and the web

| Path | What it holds |
|---|---|
| [`USER_GUIDE.md`](USER_GUIDE.md) | Getting started and every page, tool and setting |
| [`guide/`](guide/) | Screenshots the user guide uses |
| [`site/`](site/) | GitHub Pages sources: the charger pages (`site/chargers/`) and the report-card results page (`site/r/`) |
| [`charger-tests/`](charger-tests/) | Published charger-test runs, one folder per charger (see its README) |
| [`captures/`](captures/) | Raw captures the quirks log cites |
| [`img/`](img/) | Images the docs use |
