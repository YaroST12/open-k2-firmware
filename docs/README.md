# Documentation index

Index of the user and developer documentation. The project overview, build, flash and recovery steps are in the root
[`README.md`](../README.md).

## Using the K2

| Document | What it covers |
|---|---|
| [`USER_GUIDE.md`](USER_GUIDE.md) | Getting started and a reference of every page, tool and setting |
| [`QR_SHARE.md`](features/QR_SHARE.md) | The QR frame format, the record schemas and the report-card format versions |
| [`EMARKER_JSON.md`](features/EMARKER_JSON.md) | The saved-cable JSON format |
| [`site/r/`](site/r/) | Source of the charger-test results page that a report-card QR code opens |

## How the firmware works

| Document | What it covers |
|---|---|
| [`ARCHITECTURE.md`](architecture/ARCHITECTURE.md) | Code layout, boot, flash map, USB modes, drivers, the PD engine, data flows |
| [`UI_DESIGN.md`](ui/UI_DESIGN.md) | Screen design: geometry, palette, components, navigation, per-page layout |
| [`K2_PORTS_SPEC.md`](hardware/PORTS.md) | What each of the K2's two USB-C ports can do, with the evidence |
| [`SOURCE_SINK_DETECTION.md`](protocols/SOURCE_SINK_DETECTION.md) | How the firmware tells what is connected to each port |
| [`CONNECTION_MATRIX.md`](features/CONNECTION_MATRIX.md) | Every way to hook up the K2 (power, partners, cables, orientation), what it must do, and the evidence per row |
| [`CHARGER_TEST_FLOW.md`](features/CHARGER_TEST_FLOW.md) | The charger test: units, sessions, order |
| [`DEBUG_STREAMING.md`](architecture/DEBUG_STREAMING.md) | The sources the device holds and the live stream that records a hardware run |
| [`PROTOCOL_LAB.md`](dev/PROTOCOL_LAB.md) | The CDC debug-shell commands that drive every charging protocol by hand |

## Charging protocols and chargers

| Document | What it covers |
|---|---|
| [`FASTCHARGE_PROTOCOLS.md`](protocols/FASTCHARGE_PROTOCOLS.md) | The D+/D- and UFCS protocols as the firmware speaks them, with captures |
| [`CHARGING_PROTOCOL_MAP.md`](protocols/CHARGING_PROTOCOL_MAP.md) | Fast-charge families by owner, transport and power tier |
| [`CHARGER_QUIRKS.md`](features/CHARGER_QUIRKS.md) | Evidence log of charger behaviour patterns and what the firmware does about each |
| [`captures/`](captures/) | Raw captures referenced by the quirks log |

## Project

| Document | What it covers |
|---|---|
| [`ROADMAP.md`](ROADMAP.md) | Status of every feature and what is verified on hardware |
| [`HW_TEST_PROCEDURES.md`](dev/HW_TEST_PROCEDURES.md) | Step-by-step on-device test procedures, with a results log |
| [`MATH_SELFTEST.md`](dev/MATH_SELFTEST.md) | On-device `selftest` shell command, 7 DWT cycle-timed kernels, and A/B benchmark workflow |
| [`CODING_STANDARDS.md`](dev/CODING_STANDARDS.md) | Rules for code and commits |
| [`TESTING.md`](dev/TESTING.md) | The host world replay: running it, making a scenario from a recording, the timing model and the reboot world |

## Mock-ups and images

| Path | What it holds |
|---|---|
| [`guide/img/`](guide/img/) | Screenshots used by the user guide |

## Agent material

[`research/`](research/) holds dated studies and plans written for coding agents.
