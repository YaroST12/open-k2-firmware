// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// tests/support/one_process.mjs: a file that shares its process with others cannot end the run with success.
import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import path from "node:path";
import { test } from "node:test";
import { fileURLToPath } from "node:url";

const root = path.join(path.dirname(fileURLToPath(import.meta.url)), "..");
const flags = readFileSync(path.join(root, "Makefile"), "utf8").match(/node (.*) \$\(NODE_BROWSER_TESTS\)/)[1].split(" ");   // as make runs them
const T = 'import { test } from "node:test";\n';

function run(...files) {
  const dir = mkdtempSync(path.join(tmpdir(), "k2-one-"));
  try {
    const names = files.map((text, i) => { const f = path.join(dir, `test_${i}.mjs`); writeFileSync(f, T + text); return f; });
    const env = { ...globalThis.process.env };
    delete env.NODE_TEST_CONTEXT;   // set for this file by the outer run: the inner one would report to it
    const r = spawnSync(globalThis.process.execPath, [...flags, ...names], { cwd: root, env, encoding: "utf8", timeout: 60000 });
    return { rc: r.status, out: r.stdout + r.stderr };
  } finally { rmSync(dir, { recursive: true }); }
}

test("passing files pass, a failing one fails", () => {
  assert.equal(run('test("a", () => {});', 'test("b", () => {});').rc, 0);
  assert.equal(run('test("a", () => {});', 'test("b", () => { throw new Error("no"); });').rc, 1);
});

test("process.exit(0) in a test or at import fails the run and names the call", () => {
  for (const text of ['test("a", () => { process.exit(0); });', "process.exit(0);"]) {
    const r = run(text, 'test("b", () => { throw new Error("never seen"); });');
    assert.equal(r.rc, 1, text);
    assert.match(r.out, /process\.exit\(\) in a shared test process[^]*test_0\.mjs/);
  }
});

test("an exception or a rejection outside any test fails the run", () => {
  for (const [text, word] of [['setTimeout(() => { throw new Error("late"); }, 5);', "late"], ['setTimeout(() => { Promise.reject(new Error("lost")); }, 5);', "lost"]]) {
    const r = run(text + '\ntest("a", async () => { await new Promise((r) => setTimeout(r, 60)); });', 'test("b", () => {});');
    assert.equal(r.rc, 1, text + r.out);
    assert.match(r.out, new RegExp(word));
  }
});
