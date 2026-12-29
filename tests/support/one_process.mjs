// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Loaded with --import before test files that share a process (--test-isolation=none, Makefile NODE_BROWSER_TESTS). There node lets
// one file end the whole run with success: process.exit(0) skips the files after it, and an exception outside a test is dropped.
// Both fail the run here.
const { process } = globalThis;
const exit = process.exit;
let fault = "";

process.exit = () => {
  console.error(new Error("process.exit() in a shared test process: the tests after it would not run").stack);
  exit.call(process, 1);
};
for (const event of ["uncaughtException", "unhandledRejection"])
  process.on(event, (e) => {
    fault = event;
    console.error(`${event} in a shared test process: ${e?.stack ?? e}`);
  });
process.on("exit", () => { if (fault && !process.exitCode) process.exitCode = 1; });
