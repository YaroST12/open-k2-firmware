// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The power guard card on the dashboard's K2 page, in headless Chrome against a fake K2 (tests/support/fakepages.js F.guard,
// which answers bytes): what a press sends, when it asks to confirm, that OFF is never disabled, the trip and its samples.
// Set K2_SHOTS=<dir> to save the card at 1280 and 380 px. Needs Chrome; skips without.
import { test, before, after } from "node:test";
import assert from "node:assert/strict";
import path from "node:path";
import { findChrome, launch, startServer } from "./support/chrome.mjs";

const skip = findChrome() ? false : "no chrome";
let srv, page;

before(async () => {
  if (skip) return;
  srv = await startServer();
  page = await launch({ width: 1280, height: 1000 });
  await page.goto(srv.url + "#k2");
  await page.until('document.querySelector("#gd-sup .k-kv")', 10000, "the supply state");
});
after(async () => {
  if (page) await page.close();
  if (srv) await srv.close();
});

const text = (id) => page.eval("document.getElementById(" + JSON.stringify(id) + ").innerText");
const ops = () => page.eval("JSON.parse(JSON.stringify(__fake.guard.ops))");
const clear = () => page.eval("__fake.guard.ops.length = 0");
const press = (act) => page.eval("document.querySelector('.k-act[data-act=" + act + "]').click()");
const button = (act) => page.eval("(function (b) { return { text: b.innerText, off: b.disabled }; })(document.querySelector('.k-act[data-act=" + act + "]'))");
const type = (id, v) => page.eval("(function (e) { e.value = " + JSON.stringify(v) + "; e.dispatchEvent(new Event('input', { bubbles: true })); })(document.getElementById(" + JSON.stringify(id) + "))");
const until = (expr, what) => page.until(expr, 6000, what);
const has = (id, s, what) => until("document.getElementById(" + JSON.stringify(id) + ").innerText.includes(" + JSON.stringify(s) + ")", what || s);

test("power guard: at 5 V ON is one press without confirm; the state follows", { skip }, async () => {
  await clear();
  assert.match(await text("gd-sup"), /off/);
  assert.equal((await button("supon")).text, "ON 5 V");
  await press("supon");
  await has("gd-sup", "constant voltage");
  assert.deepEqual(await ops(), [[6, 0, 5000 & 255, 5000 >> 8, 1000 & 255, 1000 >> 8]]);
  await press("supoff");
  await has("gd-sup", "switched off");
});

test("power guard: above 5 V ON asks once; lowering while on does not", { skip }, async () => {
  await clear();
  await type("gd-v", "9");
  await press("supon");
  await until("document.querySelector('.k-act[data-act=supon]').innerText === 'CONFIRM 9 V?'", "the armed label");
  assert.deepEqual(await ops(), [], "the first press sends nothing");
  await press("supon");
  await has("gd-sup", "9.00 V");
  assert.deepEqual(await ops(), [[6, 1, 9000 & 255, 9000 >> 8, 1000 & 255, 1000 >> 8]]);
  await clear();
  await type("gd-v", "6");
  assert.equal((await button("supon")).text, "SET 6 V");
  await press("supon");
  await has("gd-sup", "6.00 V");
  assert.deepEqual(await ops(), [[6, 0, 6000 & 255, 6000 >> 8, 1000 & 255, 1000 >> 8]]);
  await type("gd-v", "12");
  await press("supon");
  await until("document.querySelector('.k-act[data-act=supon]').innerText === 'CONFIRM 12 V?'", "armed again");
  await type("gd-v", "15");
  assert.equal((await button("supon")).text, "SET 15 V", "an edit drops the arm");
});

test("power guard: OFF is never disabled, and goes out while another action runs", { skip }, async () => {
  await clear();
  await page.eval("__fake.guard.slow[1] = 1500");
  await type("gd-ov", "20");
  await press("fusearm");
  await until("document.querySelector('.k-act[data-act=supon]').disabled", "another action blocks ON");
  assert.equal((await button("supoff")).off, false);
  await press("supoff");
  await until("__fake.guard.ops.some(function (o) { return o[0] === 7; })", "OFF sent");
  await has("gd-fuse", "armed");
  await page.eval("__fake.guard.slow = {}");
  await has("gd-sup", "switched off");
  await press("fuseoff");
  await has("gd-fuse", "off");
});

test("power guard: the fuse sends the typed rules; a trip shows why and the samples around it", { skip }, async () => {
  await clear();
  await type("gd-ov", "9.5");
  await type("gd-uv", "");
  await type("gd-oc", "3");
  await type("gd-op", "30");
  await type("gd-delay", "250");
  await press("fusearm");
  await has("gd-fuse", "over 9.50 V, over 3.000 A for 250 ms, over 30 W for 250 ms");
  const o = (await ops())[0], u = (at) => o[at] | o[at + 1] << 8;
  assert.equal(o.length, 18);
  assert.deepEqual([o[1], o[2], o[3], o[4]], [0, 0, 150, 0], "no confirm, alarm only behind a device, no retries");
  assert.deepEqual([u(6), u(8), u(10), u(12), u(14), u(16)], [9500, 0, 3000, 300, 250, 500]);
  assert.equal((await button("fusereset")).off, true, "nothing to reset");
  // the K2 records on for a few samples after the trip: the first read can come before they are all in
  await page.eval("Object.assign(__fake.guard.fuse, { state: 2, why: 1, trip_mv: 9710, trip_ma: 12 }); __fake.guard.trace = " +
    "Array.from({ length: 5 }, function (_, i) { return [9000 + 100 * i, 120]; })");
  await has("gd-fuse", "over-voltage at 9.71 V 0.012 A");
  await has("gd-trace", "+80 ms", "the samples so far");
  await page.eval("__fake.guard.trace = Array.from({ length: 10 }, function (_, i) { return [9000 + 100 * i, 120]; })");
  await has("gd-trace", "+180 ms", "the whole trace, read in two chunks");
  assert.match(await text("gd-trace"), /9\.20 V 0\.120 A\s+TRIP/);
  assert.match(await text("gd-head"), /fuse tripped/i);
  let reads = await page.eval("__fake.guard.reads");
  await until("__fake.guard.reads >= " + (reads + 6), "two more polls");   // two reads that agree end the reading
  const traces = await page.eval("__fake.guard.traces");
  reads = await page.eval("__fake.guard.reads");
  await until("__fake.guard.reads >= " + (reads + 6), "another two polls");
  assert.equal(await page.eval("__fake.guard.traces"), traces, "the samples of a trip are read until they stop coming, then kept");
  await press("fusereset");
  await until("document.getElementById('gd-trace').innerText === ''", "samples gone");
});

test("power guard: the charge limit sends its stops; a refusal reads in the footer", { skip }, async () => {
  await clear();
  assert.equal((await button("chgarm")).off, true, "nothing to stop at yet");
  await type("gd-wh", "10");
  await type("gd-min", "60");
  await type("gd-tail", "0.12");
  await press("chgarm");
  await has("gd-chg", "10 Wh or 1:00:00 or under 0.120 A");
  const o = (await ops())[0];
  assert.deepEqual([o[0], o[1], o.length], [4, 0, 22]);
  await press("chgoff");
  await has("gd-chg", "stopped by user");
  await page.eval("__fake.guard.refuse[4] = 6");
  await press("chgarm");
  await has("k-foot", "Charge limit refused: a device is inline");
  await page.eval("__fake.guard.refuse = {}");
});

test("power guard: STOP ends the inline resets still to come; a reset link never reads as output off", { skip }, async () => {
  await clear();
  await page.eval("Object.assign(__fake.guard.lim, { on: 0, why: 3 }); __fake.guard.head = { owner: 3, cut: 5, resets: 1 }");
  await until("!document.querySelector('.k-act[data-act=chgoff]').disabled", "STOP stays live during the pause");
  await press("chgoff");
  await until("__fake.guard.ops.some(function (o) { return o[0] === 5; })", "limit-off sent");
  await page.eval("__fake.guard.head = { owner: 3, cut: 6, resets: 1 }");
  await has("gd-chg", "the link was reset, the current stopped");
  await page.eval("__fake.guard.head = { owner: 0, cut: 0, resets: 0 }");
  await until("document.querySelector('.k-act[data-act=chgoff]').disabled", "nothing left to stop");
});

test("power guard: the card at 1280 and 380 px, nothing spills or wraps a button", { skip }, async () => {
  await type("gd-v", "9");
  await page.eval("__fake.guard.sup.state = 0");
  await press("supon");
  await press("supon");
  await page.eval("Object.assign(__fake.guard.fuse, { state: 2, why: 4, ov: 9500, oc: 3000, trip_mv: 9010, trip_ma: 3420, over: 120 }); __fake.guard.trace = " +
    "[[9012, 2100], [9008, 2900], [9010, 3420], [8990, 3500], [5020, 0]]");
  await has("gd-trace", "TRIP");
  for (const width of [1280, 380]) {
    await page.size(width, 900);
    await page.eval("document.getElementById('c-guard').scrollIntoView()");
    const bad = await page.eval(`(function () {
      var card = document.getElementById("c-guard"), r = card.getBoundingClientRect(), out = [];
      card.querySelectorAll("*").forEach(function (e) {
        var b = e.getBoundingClientRect();
        if (b.width && (b.right > r.right + 1 || b.left < r.left - 1)) out.push("spills " + (e.id || e.className));
        if (e.matches(".k-act") && b.height > 40) out.push("wraps " + e.innerText);
      });
      if (document.documentElement.scrollWidth > document.documentElement.clientWidth) out.push("page scrolls sideways");
      return out;
    })()`);
    assert.deepEqual(bad, [], width + " px");
    if (process.env.K2_SHOTS) {
      await page.shot(path.join(process.env.K2_SHOTS, "guard-" + width + ".png"), { width, selector: "#c-guard", minHeight: 1700 });
    }
  }
});

test("power guard: a firmware without it says so and offers nothing", { skip }, async () => {
  await page.eval("__fake.guard.gone = true");
  await has("gd-note", "no power guard");
  assert.equal(await page.eval("document.getElementById('gd-cols').hidden"), true);
});
