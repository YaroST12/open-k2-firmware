// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The dashboard's Terminal page in a real browser against a fake K2 (tests/support/fakek2.js) at phone width: a command runs
// and prints, Up recalls it, Tab completes, watch repeats until Stop, Ctrl-L clears. Needs Chrome; skips without.
import { test, before, after } from "node:test";
import assert from "node:assert/strict";
import { findChrome, launch, startServer, sleep } from "./support/chrome.mjs";

const skip = findChrome() ? false : "no chrome";
let srv, page;

before(async () => {
  if (skip) return;
  srv = await startServer();
  page = await launch({ width: 360, height: 800, mobile: true });
  await page.goto(srv.url + "#terminal");
  await page.until('document.getElementById("c-term").offsetHeight > 0', 10000, "the Terminal card");
  await page.until("window.__fake && __fake.connected !== false", 10000, "the fake link");
  await sleep(500);
});
after(async () => {
  if (page) await page.close();
  if (srv) await srv.close();
});

const out = () => page.eval('document.getElementById("term-out").textContent');
const type = (line) => page.eval('(function(){var i=document.getElementById("term-in");i.value=' + JSON.stringify(line) +
  ';document.getElementById("term-form").requestSubmit();})()');
const key = (k, ctrl) => page.eval('(function(){var i=document.getElementById("term-in");i.dispatchEvent(new KeyboardEvent("keydown",{key:' +
  JSON.stringify(k) + ',ctrlKey:' + !!ctrl + ',bubbles:true,cancelable:true}));return i.value;})()');

test("a read prints its decoded fields; help lists the table", { skip }, async () => {
  await type("state");
  await page.until('/page_name:/.test(document.getElementById("term-out").textContent)', 6000, "state output");
  await type("help");
  assert.match(await out(), /watch\s+repeat a read/);
});

test("Up recalls, Tab completes, Ctrl-L clears", { skip }, async () => {
  assert.equal(await key("ArrowUp"), "help");
  assert.equal(await key("ArrowUp"), "state");
  assert.equal(await key("ArrowDown"), "help");
  await page.eval('document.getElementById("term-in").value = "memo"');
  assert.equal(await key("Tab"), "memory ");
  await key("l", true);
  assert.equal((await out()).trim(), "");
});

test("watch repeats until Stop; the page fits a phone", { skip }, async () => {
  await type("watch 0.3 state");
  await page.until('(document.getElementById("term-out").textContent.match(/^-- /mg) || []).length >= 2', 6000, "two watch ticks");
  await page.eval('document.getElementById("term-stop").click()');
  const n = (await out()).match(/^-- /mg).length;
  await sleep(800);
  assert.equal((await out()).match(/^-- /mg).length, n, "no tick after Stop");
  assert.ok(await page.eval("document.documentElement.scrollWidth <= 360"), "no sideways scroll at 360 px");
  if (process.env.K2_SHOTS) await page.shot(process.env.K2_SHOTS + "/term-360.png");
});
