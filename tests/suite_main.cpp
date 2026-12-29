// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Runs the members of a test suite, each in a forked child: it starts from the state a fresh process has, cannot leak into the
// next one, and a crash names it.
#include "suite_main.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <span>
#include <sys/wait.h>
#include <unistd.h>

int suite_main(const char *suite, const SuiteTest *tests, int count, int argc, char **argv) {
    const std::span<const SuiteTest> all(tests, count);
    const auto wanted = [&](const char *name) {
        bool hit = argc < 2;
        for (int i = 1; i < argc; i++) hit = hit || std::strcmp(name, argv[i]) == 0;
        return hit;
    };
    int ran = 0, failed = 0;
    for (const SuiteTest &t : all) {
        if (!wanted(t.name)) continue;
        std::fflush(nullptr);
        const pid_t pid = fork();
        if (pid == 0) std::exit(t.run(1, argv));
        int st = 0;
        if (pid < 0 || waitpid(pid, &st, 0) != pid) { std::printf("FAIL %s: did not run\n", t.name); failed++; }
        else if (WIFSIGNALED(st)) { std::printf("FAIL %s: killed by %s\n", t.name, strsignal(WTERMSIG(st))); failed++; }
        else if (WEXITSTATUS(st) != 0) { std::printf("FAIL %s: exit %d\n", t.name, WEXITSTATUS(st)); failed++; }
        ran++;
    }
    if (argc > 1 && ran != argc - 1) { std::printf("FAIL %s: %d of the %d named tests are members\n", suite, ran, argc - 1); failed++; }
    std::printf("%s: %d tests, %d failed%s\n", suite, ran, failed, std::getenv("K2_TEST_QUICK") ? " (narrow)" : "");
    return failed ? 1 : 0;
}
