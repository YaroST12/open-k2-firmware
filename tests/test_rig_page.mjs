// SPDX-License-Identifier: GPL-3.0-or-later
// The rig page as "k2_rig.py balance" writes it (a simulated charger, no other input), in headless Chrome: the sliders by
// keyboard and by tap, the playback, and no sideways scroll on a phone.
import { after, before, test } from "node:test";
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { mkdtempSync, rmSync } from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { findChrome, launch } from "./support/chrome.mjs";

const here = path.dirname(fileURLToPath(import.meta.url));
const skip = findChrome() ? false : "no chrome";
let dir, page;

before(async () => {
  if (skip) return;
  dir = mkdtempSync(path.join(os.tmpdir(), "rig-page-"));
  execFileSync("python3", ["-c", "import sys; from pathlib import Path; from test_k2_rig_balance import run; run('hardreset', Path(sys.argv[1]), n=3)",
    path.join(dir, "run")], { cwd: here, stdio: "ignore" });
  page = await launch({ width: 380, height: 800, mobile: true });
  await page.goto("file://" + path.join(dir, "run", "view.html"));
  await page.until("!document.getElementById('main').hidden", 5000, "the packed data");
});
after(async () => { if (page) await page.close(); if (dir) rmSync(dir, { recursive: true, force: true }); });

const text = (sel) => page.eval("document.querySelector(" + JSON.stringify(sel) + ").textContent");
const idle = () => page.until("document.querySelector('[data-sim=skip]').disabled");
async function key(k, code) {
  for (const type of ["keyDown", "keyUp"]) await page.send("Input.dispatchKeyEvent", { type, key: k, code: k, windowsVirtualKeyCode: code });
}

test("arrow keys move a port through its stops; a tap on a stop attaches and asks", { skip }, async () => {
  await page.eval("document.querySelector('[data-slide=A]').focus()");
  await key("ArrowRight", 39);
  await idle();
  assert.match(await text("#simsay"), /^A plugged in and got 100 W\./);
  await key("ArrowRight", 39);
  await idle();
  assert.match(await text("[data-port=A] .pnow"), /100 Wholds 20 V 5 A/);
  await page.eval("document.querySelector('[data-stop=\"B:1\"]').click()");
  assert.equal(await page.eval("document.querySelector('[data-sim=skip]').disabled"), false, "it plays in real time");
  await page.until("/no power/.test(document.querySelector('[data-port=A] .pnow').textContent)", 5000, "the dark time");
  await idle();
  assert.match(await text("#simsay"), /^B plugged in: A got a Hard Reset after 0\.30 s, had no power for 0\.77 s and now has 50 W; B got 50 W\./);
  assert.match(await text("[data-port=A] .pnow"), /Hard Reset, no power 0\.77 s/);
});

test("the diagram comes first; the K2s are folded below it, and the packed rows are all there", { skip }, async () => {
  assert.equal(await page.eval("document.querySelectorAll('#head .ucard').length"), 0);
  assert.deepEqual(await page.eval("[document.querySelectorAll('#bunits .ucard').length, document.getElementById('bunits').open]"), [3, false]);
  assert.match(await page.eval("document.getElementById('rig-jsonl').textContent.slice(0, 3)"), /^gz:/);
  assert.match(await text("#count"), /^\d{3,} rows /);
});

test("skip, undo and start over", { skip }, async () => {
  await page.eval("document.querySelector('[data-stop=\"C:2\"]').click(); document.querySelector('[data-sim=skip]').click()");
  await idle();
  assert.match(await text("#simsay"), /^C asked for its best offer/);
  assert.equal(await page.eval("document.querySelector('[data-slide=C]').value"), "2");
  await page.eval("document.querySelector('[data-sim=undo]').click()");
  assert.equal(await page.eval("document.querySelector('[data-slide=C]').value"), "1");
  await page.eval("document.querySelector('[data-sim=reset]').click()");
  assert.match(await text("#simsay"), /Every port is free/);
  assert.match(await text(".btext"), /^0 W offered/);
});

test("a step's link zooms the timeline to it, and nothing is wider than the phone", { skip }, async () => {
  await page.eval("document.querySelector('[data-stop=\"A:1\"]').click()");
  await idle();
  const all = await text("#count");
  await page.eval("document.querySelector('#simsay .zn').click()");
  assert.notEqual(await text("#count"), all);
  assert.equal(await page.eval("document.documentElement.scrollWidth"), 380);
  assert.deepEqual(page.errors, []);
});
