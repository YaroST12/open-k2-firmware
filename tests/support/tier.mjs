// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// A test runs everything. K2_TEST_QUICK=1, which only make gate-quick sets, takes fewer widths (full) and skips the tests listed in
// tests/test_gate_runs_tests.py FULL_ONLY: { skip: skip || fullOnly }. A narrowed run says so once.
import { after } from "node:test";

export const full = !globalThis.process.env.K2_TEST_QUICK;
export const fullOnly = full ? false : "narrow run (K2_TEST_QUICK=1)";
if (!full) after(() => console.log("narrow run (K2_TEST_QUICK=1): fewer widths, some tests skipped"));
