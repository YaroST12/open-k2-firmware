// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// K2_TEST_FULL=1 (make gate) runs everything. Without it (make gate-quick, make test) a test may take fewer widths (full), and the
// ones listed in tests/test_gate_runs_tests.py FULL_ONLY are skipped: { skip: skip || fullOnly }.
export const full = !!globalThis.process.env.K2_TEST_FULL;
export const fullOnly = full ? false : "full gate only (K2_TEST_FULL=1)";
