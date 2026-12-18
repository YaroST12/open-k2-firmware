// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The dashboard's Charger test page in a real browser against a fake K2 (tests/support/fakek2.js): the ResultGrid shows
// labelled cells from rows the page reads itself, paced and once, the results card does not repeat it, Cancel works,
// and the phone menu fits. Needs Chrome (K2_CHROME, ~/.local/bin/google-chrome, or one on PATH); skips without.
import { test, before, after } from "node:test";
import assert from "node:assert/strict";
import { findChrome, launch, startServer, sleep } from "./support/chrome.mjs";
import { S, baseus, withIndex } from "./support/ctfixture.mjs";

const skip = findChrome() ? false : "no chrome";
const PLAN = withIndex(baseus());
let srv, page;

before(async () => {
  if (skip) return;
  srv = await startServer();
  page = await launch({ width: 360, height: 800, mobile: true });
  await page.goto(srv.url + "#test");
  await page.until('!document.getElementById("c-ctrun").hidden', 10000, "the Charger test run card");
  await page.eval("__fake.plan = " + JSON.stringify(PLAN));
});
after(async () => {
  if (page) await page.close();
  if (srv) await srv.close();
});

const $ = (id) => `document.getElementById(${JSON.stringify(id)})`;
const text = (id) => page.eval(`${$(id)}.textContent`);

test("the phone menu lists the whole ring inside the screen, and the page does not scroll sideways", { skip }, async () => {
  await page.eval("location.hash = '#menu'");
  await page.until('document.getElementById("shell").getAttribute("data-route") === "menu"', 3000, "the menu route");
  const m = await page.eval(`(function () {
    var rows = Array.prototype.slice.call(document.querySelectorAll("#rail a")), W = document.documentElement.clientWidth;
    return { n: rows.length, page: document.documentElement.scrollWidth - W,
             cut: rows.filter(function (a) { var r = a.getBoundingClientRect(); return r.width === 0 || r.left < 0 || r.right > W; }).length };
  })()`);
  assert.ok(m.n >= 12, "the rail rows: " + m.n);
  assert.ok(m.page <= 0, "page is " + m.page + " px wider than the screen");
  assert.equal(m.cut, 0, "rows outside the screen");
  await page.eval("location.hash = '#test'");
  await page.until('!document.getElementById("c-ctrun").hidden', 4000, "back on the test page");
});

test("a run: every row is read once, the grid has labelled cells, nothing says 'not read yet'", { skip }, async () => {
  await page.eval(`${$("ctr-start")}.click()`);
  await page.eval(`${$("ctr-go")}.click()`);
  await page.until(`!${$("ctr-live")}.hidden && __fake.rowReads.length >= ${PLAN.length}`, 10000, "all rows read");
  await page.until(`${$("ctr-grid")}.querySelectorAll(".k-vc").length > 0`, 4000, "the grid");
  const reads = await page.eval("__fake.rowReads");
  assert.deepEqual([...reads].sort((a, b) => a - b), PLAN.map((_, i) => i), "each row read exactly once at the start");
  const g = await page.eval(`(function () {
    var cells = Array.prototype.slice.call(${$("ctr-grid")}.querySelectorAll(".k-vc"));
    return { labels: cells.map(function (c) { return c.textContent.trim(); }),
             dots: ${$("ctr-grid")}.querySelectorAll(".k-dot").length,
             rows: ${$("ctr-grid")}.querySelectorAll(".k-rg-row").length,
             grids: document.querySelectorAll(".k-rg").length,
             body: document.body.innerText };
  })()`);
  assert.ok(g.labels.length >= 10 && g.labels.every((t) => t.length > 0), "every cell carries its label: " + g.labels.join("|"));
  assert.ok(g.labels.includes("5V") && g.labels.includes("20V"), g.labels.join("|"));
  assert.ok(!/not read yet/i.test(g.body), "'not read yet' text is gone");
  assert.equal(g.dots, 1, "exactly one running dot");
  assert.equal(g.grids, 1, "one place shows the grid");
  assert.ok(await text("ctr-gridhead") === "", "no reading banner once the plan is read");
});

test("progress re-reads only the rows that can still change", { skip }, async () => {
  await page.eval("__fake.advance(2)");
  await page.until('__fake.rowReads.length > ' + PLAN.length, 8000, "rows re-read");
  await sleep(2600);   // two more ticks: nothing else may be read
  const n = await page.eval("__fake.rowReads.length");
  const extra = n - PLAN.length;
  assert.ok(extra >= 1 && extra <= 3, "re-read " + extra + " rows after 2 steps; only rows up to the current step may be read");
  const done = await page.eval(`${$("ctr-grid")}.querySelectorAll(".k-pass").length`);
  assert.equal(done, 2, "the two finished steps show as pass cells");
  assert.equal(await page.eval(`${$("ctr-grid")}.querySelectorAll(".k-dot").length`), 1, "the dot moved to the step under test");
});

test("a finished run: one summary, the grid stays, the results card points at it, a cell click shows the evidence", { skip }, async () => {
  await page.eval("__fake.end('done')");
  await page.until(`${$("ctr-headline")}.textContent.indexOf("complete") >= 0 && ${$("ctr-summary")}.textContent.indexOf("pass") >= 0`,
                   12000, "the done headline and summary");
  const d = await page.eval(`(function () {
    var cells = ${$("ctr-grid")}.querySelectorAll(".k-vc");
    return { dots: ${$("ctr-grid")}.querySelectorAll(".k-dot").length, pass: ${$("ctr-grid")}.querySelectorAll(".k-pass").length,
             partial: ${$("ctr-grid")}.querySelectorAll(".k-partial").length, grids: document.querySelectorAll(".k-rg").length,
             details: ${$("ct-results")}.textContent, runline: !!document.getElementById("ct-runline"),
             cardText: ${$("c-chargertest")}.textContent,
             shown: !${$("ctr-gridbox")}.hidden, summary: ${$("ctr-summary")}.textContent };
  })()`);
  assert.equal(d.dots, 0, "no running dot after the end");
  assert.ok(d.pass >= 6 && d.partial >= 1, "pass " + d.pass + " partial " + d.partial);   // 5 PD levels + a PPS range; the other PPS range has a failed point
  assert.equal(d.grids, 1, "one grid: the results card points at the run view's, it does not repeat it");
  assert.ok(d.shown);
  assert.equal(d.runline, false, "no run line on the card");
  assert.equal(d.details, "", "the card shows no results text of its own when the run view's grid shows the run");
  assert.doesNotMatch(d.cardText, /PASS means|grid above shows/, "no help text or defer-note on the card: " + d.cardText.slice(0, 120));
  assert.match(d.summary, /pass/);
  assert.doesNotMatch(d.summary, /Run #|complete/, "the summary does not repeat the headline");
  assert.equal(await page.eval(`${$("ct-publish")}.disabled`), false, "the results card offers Publish");
  if (process.env.K2_CT_SHOT) {
    await page.eval(`${$("ct-json")}.closest("details").open = true; ${$("ct-json")}.scrollIntoView({ block: "end" })`);
    await page.shot(process.env.K2_CT_SHOT);
    await page.eval(`${$("ct-json")}.closest("details").open = false`);
  }
  // Clicking a cell shows the step's evidence under the grid; the pick survives the poll ticks; a second click closes it
  await page.eval(`document.querySelector('#ctr-grid .k-vc[data-steps]').click()`);
  const ev = await page.eval(`(function () {
    var p = ${$("ctr-pick")};
    return { boxes: p.querySelectorAll(".ct-ev").length, text: p.textContent, sel: ${$("ctr-grid")}.querySelectorAll(".k-vc-sel").length };
  })()`);
  assert.equal(ev.boxes, 1, "one evidence box for the picked cell");
  assert.equal(ev.sel, 1, "the picked cell is marked");
  assert.match(ev.text, /Measured/, "the evidence carries the numbers: " + ev.text);
  assert.doesNotMatch(ev.text, /(^|\W)none(\W|$)/, "no empty-reason word: " + ev.text);
  await sleep(1300);   // poll ticks redraw the grid: the mark and the panel stay
  assert.equal(await page.eval(`${$("ctr-grid")}.querySelectorAll(".k-vc-sel").length`), 1, "the mark survives poll ticks");
  assert.equal(await page.eval(`${$("ctr-pick")}.querySelectorAll(".ct-ev").length`), 1, "the evidence survives poll ticks");
  await page.eval(`document.querySelector('#ctr-grid .k-vc-sel').click()`);
  assert.equal(await page.eval(`${$("ctr-pick")}.querySelectorAll(".ct-ev").length`), 0, "the second click closes the panel");
});

test("Cancel stops the run through the K2 and the page lands on a stopped result", { skip }, async () => {
  const before = await page.eval("__fake.run.id");
  await page.eval(`${$("ctr-again")}.click()`);
  await page.eval(`${$("ctr-start")}.click()`);
  await page.eval(`${$("ctr-go")}.click()`);
  await page.until(`__fake.run.id > ${before} && !${$("ctr-cancel")}.hidden && __fake.rowReads.length >= ${PLAN.length}`, 10000, "second run live");
  await page.eval(`document.querySelector('#ctr-grid .k-vc[data-steps]').click()`);
  assert.equal(await page.eval(`!document.getElementById('rd-curves').hidden`), true, "clicking a grid chip opens the single graph inspector");
  // the grid is redrawn on every step: the mark comes back, and a click on the picked chip still closes it
  await page.eval("__fake.advance(1)");
  await page.until(`document.querySelectorAll('#ctr-grid .k-vc-sel').length === 1 && !document.getElementById('rd-curves').hidden`, 6000, "the mark after a redraw");
  await page.eval(`document.querySelector('#ctr-grid .k-vc-sel').click()`);
  assert.equal(await page.eval(`document.getElementById('rd-curves').hidden`), true, "the picked chip closes the inspector");
  assert.equal(await page.eval(`document.querySelectorAll('#ctr-grid .k-vc-sel').length`), 0);
  await page.eval(`document.querySelector('#ctr-grid .k-vc[data-steps]').click()`);
  assert.equal(await page.eval(`!document.getElementById('rd-curves').hidden`), true, "open again");
  await page.eval(`document.querySelector('#rd-curves [data-curve-close]').click()`);
  assert.equal(await page.eval(`document.getElementById('rd-curves').hidden`), true, "Close hides the graph inspector");
  await page.eval("__fake.advance(3)");
  await page.eval(`${$("ctr-cancel")}.click()`);
  await page.until("__fake.cancels === 1", 4000, "cancel reached the K2");
  await page.until(`${$("ctr-headline")}.textContent.indexOf("stopped") >= 0 && ${$("ctr-summary")}.textContent.indexOf("pass") >= 0`,
                   12000, "the stopped headline and summary");
  const s = await page.eval(`(function () {
    return { dots: ${$("ctr-grid")}.querySelectorAll(".k-dot").length, stopped: ${$("ctr-grid")}.querySelectorAll(".k-stopped, .k-none").length,
             pass: ${$("ctr-grid")}.querySelectorAll(".k-pass").length };
  })()`);
  assert.equal(s.dots, 0);
  assert.ok(s.pass >= 3 && s.stopped >= 1, "pass " + s.pass + " unfinished " + s.stopped);
  assert.deepEqual(page.errors, [], "no page errors");
});

test("a deep sweep row reads as the K2's Running view: the row's range, Sweep n% and the setpoint out", { skip }, async () => {
  const before = await page.eval("__fake.run.id");
  const PPS21 = 3248759140;   // PPS 3.3-21V 5A
  const plan = withIndex([S("pd3x-fixed", 5000, "pass", { pos: 1, pdo: 167874860 }), S("pps", 3300, "pass", { pos: 7, pdo: PPS21, sweep: true }),
                          S("pps", 5000, "pass", { pos: 7, pdo: PPS21, sweep: true }),
                          S("scp", 4500, "pass", { sweep: true, detail: 71, pdo: 12000 * 65536 + 4500, ma: 3000 })]);
  await page.eval("__fake.plan = " + JSON.stringify(plan));
  await page.eval(`${$("ctr-again")}.click()`);
  await page.eval(`${$("ctr-start")}.click()`);
  await page.eval(`${$("ctr-go")}.click()`);
  await page.until(`__fake.run.id > ${before} && !${$("ctr-cancel")}.hidden`, 10000, "the sweep run live");
  await page.eval("__fake.advance(2)");   // the upper part of the PPS sweep (5 V up) is the row under test
  await page.eval('__fake.now = { interlude: "row", name: null, spec_point: null, sweep: { pct: 42, set_mv: 7400 } }');
  await page.until(`/Sweep 42%/.test(${$("ctr-now")}.textContent)`, 6000, "the sweep phase");
  const now = await text("ctr-now");
  assert.match(now, /StepPPS 5-21V/, "the K2's step label for the part from 5 V up, never its first point: " + now);
  assert.match(now, /PhaseSweep 42% · req 7\.40 V/, now);
  assert.doesNotMatch(now, /pps 5\.00 V/);
  await page.eval("__fake.now = { interlude: 'row', name: null, spec_point: null, sweep: null }");   // older firmware: no point in the record
  await page.until(`!/42%/.test(${$("ctr-now")}.textContent)`, 6000, "the word alone");
  assert.match(await text("ctr-now"), /PhaseSweepK2/);
  await page.eval("__fake.now = null; __fake.run.progress = 1; __fake.run.rev++");   // the low part (3.3-4.9 V)
  await page.until(`/StepPPS 3\.3-4\.9V/.test(${$("ctr-now")}.textContent)`, 6000, "the low part's label");
  await page.eval('__fake.now = { interlude: "row", name: null, spec_point: null, sweep: { pct: 70, set_mv: 9800 } }; __fake.run.progress = 3; __fake.run.rev++');
  await page.until(`/StepSCP 4\.5-12V/.test(${$("ctr-now")}.textContent)`, 6000, "the SCP sweep's label");   // the SCP sweep: one row, no split
  await page.until(`/PhaseSweep 70% · req 9\.80 V/.test(${$("ctr-now")}.textContent)`, 6000, "the SCP sweep's phase");
  await page.eval("__fake.now = null; __fake.run.progress = 0; __fake.run.rev++");   // a plain row: no phase line, the step as before
  await page.until(`/Steppd3x-fixed 5\.00 V/.test(${$("ctr-now")}.textContent)`, 6000, "a plain row");
  assert.doesNotMatch(await text("ctr-now"), /Phase/);
  await page.eval("__fake.end('done')");
  await page.until(`${$("ctr-headline")}.textContent.indexOf("complete") >= 0`, 12000, "the run ends");
  assert.deepEqual(page.errors, [], "no page errors");
});

test("Then run PD Spec: follows spec_after, Deep only, START writes it, and a chained PD Spec takes the page to PD Spec", { skip }, async () => {
  await page.eval(`(function () {
    var P = K2Proto, R = P.K2Remote.prototype, F = __fake;
    F.settings = [1, 0, 0, 0, 2, 0, 0, 0, 1, 0, 1, 2, 0, 100, 60, 300, 0];   // test_level Medium, spec_after Off
    F.setLog = [];
    var reply = function () { var b = [F.settings.length, 8, 1]; F.settings.forEach(function (v) { b.push(v & 255, v >> 8); }); return P.decodeSettings(Uint8Array.from(b)); };
    R.settings = async function () { return reply(); };
    R.settingsSet = async function (key, v) { var by = P.settingsSetBytes(key, v); F.setLog.push(key + "=" + v); F.settings[by[1]] = v; return reply(); };
  })()`);
  await page.eval("document.getElementById('connect').click(); document.getElementById('connect').click()");   // reconnect: the settings are read
  await page.until(`!${$("ctr-spec-row")}.hidden`, 10000, "the Then run PD Spec row");
  if (await page.eval(`!${$("ctr-setup")}.hidden`) === false) await page.eval(`${$("ctr-again")}.click()`);
  await page.eval(`document.querySelector('#ctr-depth [data-seg="ctdepth:0"]').click()`);   // Medium: dim, Deep only
  assert.equal(await page.eval(`${$("ctr-spec")}.disabled`), true);
  assert.equal(await page.eval(`${$("ctr-spec")}.checked`), false, "follows the K2's spec_after (Off)");
  assert.match(await text("ctr-spec-note"), /^Deep only$/);
  await page.eval(`document.querySelector('#ctr-depth [data-seg="ctdepth:2"]').click()`);
  assert.equal(await page.eval(`${$("ctr-spec")}.disabled`), false);
  assert.match(await text("ctr-spec-note"), /PD Spec runs on the same charger/);
  await page.eval(`(function () { var c = ${$("ctr-spec")}; c.checked = true; c.dispatchEvent(new Event("change", { bubbles: true })); })()`);
  await page.eval(`${$("ctr-start")}.click()`);
  assert.match(await text("ctr-plan"), /Then PD Spec\s*on/);
  await page.eval("__fake.runLevel = 'deep'; __fake.spec = Object.assign(__fake.spec, { state: 'idle', chained: false, chain: 'pending' })");
  await page.eval(`${$("ctr-go")}.click()`);
  await page.until("__fake.run && __fake.run.state === 'baseline'", 6000, "the run started");
  assert.ok((await page.eval("__fake.setLog")).indexOf("spec_after=1") >= 0, "START wrote spec_after");
  await page.eval("__fake.end('done')");
  await page.until(`${$("ctr-headline")}.textContent.indexOf("complete") >= 0`, 12000, "the run ends");
  // the card is being stored, then the START waits for the charger: the page keeps following (no fixed give-up)
  await new Promise(r => setTimeout(r, 2500));
  assert.notEqual(await page.eval("location.hash"), "#spec", "pending: still on the charger test");
  await page.eval("__fake.spec = Object.assign(__fake.spec, { state: 'waiting', chained: true, chain: 'started' })");
  await new Promise(r => setTimeout(r, 2500));
  assert.notEqual(await page.eval("location.hash"), "#spec", "waiting for the charger: still on the charger test");
  assert.doesNotMatch(await text("ctr-summary"), /Then PD Spec:/, "no give-up line while it follows");
  await page.eval("__fake.spec = Object.assign(__fake.spec, { state: 'running', family: 'Fixed', item: 1, items: 5 })");
  await page.until("location.hash === '#spec'", 15000, "the page follows the chained PD Spec");
  assert.match(await text("ctr-summary"), /PD Spec runs on the same charger/);
  // the chained run ends: the charger test summary takes its verdict, with the link
  await page.eval("__fake.spec = Object.assign(__fake.spec, { state: 'finished', stop: 'done', fails: 2, passes: 20 })");
  await page.until(`/PD Spec: Finished. 2 checks failed/.test(${$("ctr-summary")}.textContent)`, 10000, "the summary shows the PD Spec verdict");
  assert.equal(await page.eval(`${$("ctr-summary")}.querySelector('a[href="#spec"]') !== null`), true);
  await page.eval("__fake.runLevel = ''; __fake.spec = Object.assign(__fake.spec, { state: 'idle', chained: false, chain: 'none' }); location.hash = '#test'");
});

test("Then run PD Spec: a chain the K2 cancels (the list changed) is said in the summary, the page stays", { skip }, async () => {
  await page.until(`!${$("ctr-again")}.hidden || !${$("ctr-setup")}.hidden`, 10000, "the charger test page");
  if (await page.eval(`!${$("ctr-setup")}.hidden`) === false) await page.eval(`${$("ctr-again")}.click()`);
  await page.eval(`document.querySelector('#ctr-depth [data-seg="ctdepth:2"]').click()`);
  await page.eval(`(function () { var c = ${$("ctr-spec")}; c.checked = true; c.dispatchEvent(new Event("change", { bubbles: true })); })()`);
  await page.eval(`${$("ctr-start")}.click()`);
  await page.eval("__fake.runLevel = 'deep'; __fake.spec = Object.assign(__fake.spec, { state: 'idle', chained: false, chain: 'pending' })");
  await page.eval(`${$("ctr-go")}.click()`);
  await page.until("__fake.run && __fake.run.state === 'baseline'", 6000, "the run started");
  await page.eval("__fake.end('done')");
  await page.until(`${$("ctr-headline")}.textContent.indexOf("complete") >= 0`, 12000, "the run ends");
  await page.eval("__fake.spec = Object.assign(__fake.spec, { chain: 'cancelled' })");
  await page.until(`/Then PD Spec: cancelled/.test(${$("ctr-summary")}.textContent)`, 8000, "the summary says the chain was cancelled");
  assert.notEqual(await page.eval("location.hash"), "#spec");
  await page.eval("__fake.runLevel = ''; __fake.spec = Object.assign(__fake.spec, { chain: 'none' })");
});

test("Depth and Presets: PD only selects PD units, Deep updates test_level, and Start confirms both", { skip }, async () => {
  await page.eval(`${$("ctr-again")}.click()`);
  assert.equal(await page.eval("document.getElementById('ctr-presets')"), null, "one control for the preset");
  await page.eval(`(function () { var s = ${$("ctr-tests")}; s.value = "pd"; s.dispatchEvent(new Event("change", { bubbles: true })); })()`);
  const checked = await page.eval(`Array.from(${$("ctr-units")}.querySelectorAll("input:checked")).map(x => x.value)`);
  assert.deepEqual(checked, ["pd", "pd-low"]);
  assert.equal(await page.eval(`${$("ctr-tests")}.value`), "pd");
  await page.eval(`document.querySelector('#ctr-depth [data-seg="ctdepth:2"]').click()`);
  assert.match(await page.eval(`${$("ctr-depth-note")}.textContent`), /Sweeps/);
  await page.eval(`${$("ctr-start")}.click()`);
  const plan = await page.eval(`${$("ctr-plan")}.textContent`);
  assert.match(plan, /Deep/);
  assert.match(plan, /PD only/);
  await page.eval(`${$("ctr-back")}.click()`);
});
