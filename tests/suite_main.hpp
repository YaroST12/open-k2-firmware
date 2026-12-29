// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The main() of a test suite (tools/test_suites.py). Arguments pick members: suite_app test_fs test_packstore.
#pragma once

struct SuiteTest {
    const char *name;
    int (*run)(int argc, char **argv);
};

int suite_main(const char *suite, const SuiteTest *tests, int count, int argc, char **argv);
