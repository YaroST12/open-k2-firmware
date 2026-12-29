// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// "Find the power split" on tools/web/k2multi.html in headless Chrome with fake K2s on one simulated charger: from the button to
// the choice of levels, Stop half way, a K2 lost half way, and the shell runner (tools/web_hw_run.mjs) through its bridge. The
// clock runs fast. Skips without Chrome.
import { test } from "node:test";
import assert from "node:assert/strict";
import { existsSync, mkdtempSync, readFileSync, rmSync } from "node:fs";
import os from "node:os";
import path from "node:path";
import { findChrome } from "./support/chrome.mjs";
import { openPage } from "./support/multipage.mjs";
import { fullOnly } from "./support/tier.mjs";
import { args, run } from "../tools/web_hw_run.mjs";

const skip = findChrome() ? false : "no chrome";
const K2S = [{ port: 1, plugged: true }, { port: 2, minor: 4, plugged: true }];
const text = (page, sel) => page.eval(`(function () { var e = document.querySelector('${sel}'); return e && !e.closest("[hidden]") ? e.textContent : null; })()`);
const port = (page, id) => page.eval(`(function () { var b = document.querySelector('[data-port="${id}"]'), q = function (c) { var e = b.querySelector(c); return e ? e.textContent.trim() : null; };
  return { big: q(".big"), small: q(".small"), was: q(".was"), level: q(".lvl"), now: q(".now span") }; })()`);
const level = (page, id, k) => page.eval(`(function () { var e = document.querySelector('[data-port="${id}"] input[type=range]'); e.value = ${k}; e.dispatchEvent(new Event("input", { bubbles: true })); })()`);
const click = (page, sel) => page.eval(`document.querySelector('${sel}').click()`);
const open = (o = {}) => openPage({ k2s: K2S, names: ["C1", "C2"], world: { charger: "baseus" }, speed: 6, ...o }, { width: 1280, height: 900 });
const ready = (page) => page.until('!document.getElementById("find").disabled', 20000, "the K2s to connect");
const done = (page, ms = 120000) => page.until("window.__k2multi.split.run && !window.__k2multi.split.busy() && ['done', 'stopped', 'failed'].indexOf(window.__k2multi.split.run.state) >= 0", ms, "the end of the measurement");
const atRest = (page) => page.eval("window.__fake.k2s.filter(function (k) { return !k.unplugged; }).map(function (k) { return [k.detached, k.mv]; })");

test("the whole flow: one button, the split, the choices", { skip, timeout: 240000 }, async () => {
  const { page, close } = await open();
  try {
    await ready(page);
    assert.match(await text(page, "#consent"), /^The outputs go up to their highest level, 28 V if the charger has it\. The result shows after about 2 min, and finer checks take about 2 min more\.$/);
    await click(page, "#find");
    await page.until('/^Trying C1 at 28 V, then C2\\.$/.test(document.getElementById("head").textContent)', 60000, "the first pair");
    assert.match(await text(page, "#lead"), /left\.$/);
    assert.ok(await text(page, "#stop"));
    await page.until('window.__k2multi.split.busy() && document.querySelector("#budget b").textContent === "140 W"', 60000, "the live budget");
    // the manual controls wait
    assert.equal(await page.eval("document.querySelector('[data-slot=\"1\"] [data-act=\"attach\"]').disabled"), true);
    await click(page, '[data-slot="1"] [data-act="drop"]');
    assert.match(await page.eval("document.querySelector('[data-slot=\"1\"] .msg').textContent"), /A measurement is running/);
    assert.equal(await text(page, "#budget .sub"), "", "what is offered, in one fill");
    // the result shows while the finer checks go on, and keeps the user's choices
    await page.until("window.__k2multi.split.run.fine && !!window.__k2multi.split.shown", 60000, "the first result");
    assert.match(await text(page, "#fine"), /^Still checking what happens after a device goes back to a lower level, /);
    assert.ok(await text(page, "#stop"));
    assert.equal(await text(page, "#again"), null);
    assert.equal((await port(page, 1)).big, "120 W");
    await level(page, 1, 3);
    assert.equal((await port(page, 1)).big, "100 W");
    await page.eval('(function () { var e = document.getElementById("cname"); e.value = "Desk"; e.dispatchEvent(new Event("input", { bubbles: true })); document.querySelector("[data-port=\\"1\\"] input[type=range]").focus(); })()');
    await done(page);
    assert.equal(await page.eval("document.activeElement.type"), "range", "the slider keeps the focus");
    assert.equal((await port(page, 1)).big, "100 W", "the choice stays");
    assert.equal(await page.eval('document.getElementById("cname").value'), "Desk");
    assert.equal(await page.eval('JSON.parse(localStorage.getItem("k2multi.splits"))[0].charger'), "Desk");
    assert.equal(await text(page, "#fine"), null);
    await level(page, 1, 4);
    assert.equal(await text(page, "#head"), "140 W for two ports. The highest level the first device asked for decides the split.");
    assert.equal(await page.eval('document.querySelectorAll("#facts li").length'), 3);
    assert.deepEqual(await atRest(page), [[false, 5000], [false, 5000]]);
    let a = await port(page, 1), b = await port(page, 2);
    assert.deepEqual([a.big, a.small, a.level], ["120 W", "28 V 4.28 A", "28 V, up to 140 W"]);
    assert.deepEqual([b.big, b.level], ["20 W", "28 V, up to 140 W"]);
    const less = () => page.eval('Array.from(document.querySelectorAll(".less")).map(function (e) { return !e.hidden; })');
    assert.deepEqual(await less(), [true, true], "120 of 140 W and 20 of 140 W");
    assert.doesNotMatch(a.now + b.now, /drawn/, "the K2s draw nothing");
    await level(page, 1, 3);
    [a, b] = [await port(page, 1), await port(page, 2)];
    assert.deepEqual([a.big, b.big], ["100 W", "40 W"]);
    assert.deepEqual([a.was, b.was], ["▼ offer was 120 W", "▲ offer was 20 W"]);
    await level(page, 1, 2);
    [a, b] = [await port(page, 1), await port(page, 2)];
    assert.deepEqual([a.big, a.small, b.big], ["27 W", "9 V 3 A of 70 W offered", "70 W"]);
    assert.deepEqual(await less(), [false, true], "9 V 3 A is all it wants");
    assert.equal(await text(page, "#order span"), "C1 was plugged in first and asked for 9 V.");
    await click(page, "#order button");
    [a, b] = [await port(page, 1), await port(page, 2)];
    assert.equal(b.big, "120 W", "C2 came first and wants 28 V");
    await level(page, 2, 0);
    assert.equal(await text(page, "#order"), null, "one device: no order");
    assert.deepEqual([(await port(page, 2)).big, (await port(page, 1)).small], ["0 W", "9 V 3 A of 100 W offered"]);
    // a new name goes everywhere
    await page.eval('(function () { var e = document.querySelector("[data-port=\\"1\\"] .pname"); e.value = "Left"; e.dispatchEvent(new Event("input", { bubbles: true })); })()');
    await page.until("document.querySelector('[data-slot=\"1\"] .name').value === 'Left'", 5000, "the name in Details");
    // a real change shows beside the choice
    await click(page, '[data-slot="1"] [data-act="detach"]');
    await page.until('document.querySelector("[data-port=\\"1\\"] .now span").textContent === "Now: Off the charger."', 30000, "the live line");
    // the keyboard moves the slider
    await page.eval("document.querySelector('[data-port=\"2\"] input[type=range]').focus()");
    for (const type of ["keyDown", "keyUp"]) await page.send("Input.dispatchKeyEvent", { type, key: "ArrowRight", code: "ArrowRight", windowsVirtualKeyCode: 39 });
    await page.until('document.querySelector("[data-port=\\"2\\"] .lvl").textContent.indexOf("5 V") === 0', 5000, "one stop up by key");
    for (const width of [1280, 380]) {
      await page.size(width, 800);
      await page.until("window.innerWidth === " + width, 5000, "the width");
      assert.equal(await page.eval("document.documentElement.scrollWidth <= window.innerWidth"), true, "no sideways scroll at " + width);
    }
    // kept in the browser, until it is cleared
    assert.equal(await page.eval('JSON.parse(localStorage.getItem("k2multi.splits")).length'), 1);
    await click(page, "#forget");
    assert.equal(await page.eval('localStorage.getItem("k2multi.splits")'), "[]");
    assert.equal(await text(page, "#head"), "How does this charger share its power?");
    assert.deepEqual(page.errors, []);
  } finally { await close(); }
});

test("a kept result opens with the page; Stop half way keeps what was learnt", { skip, timeout: 240000 }, async () => {
  const { page, close } = await open();
  try {
    await ready(page);
    await click(page, "#find");
    await page.until("Object.keys(window.__k2multi.split.run.done).length >= 3 && window.__fake.k2s.some(function (k) { return k.mv > 20000; })", 60000, "a raised port");
    await click(page, "#stop");
    await done(page, 30000);
    assert.equal(await page.eval("window.__k2multi.split.run.state"), "stopped");
    assert.deepEqual(await atRest(page), [[false, 5000], [false, 5000]]);
    assert.equal(await text(page, "#top"), "Stopped. The ports are back at 5 V.");
    assert.match(await text(page, "#lead"), /Only part of it was measured\.$/);
    assert.equal((await port(page, 1)).big, "120 W");
    await level(page, 1, 1);
    assert.equal((await port(page, 1)).big, "Not measured");
    await page.eval("location.reload()");
    await page.until('document.getElementById("lead") && /Only part of it/.test(document.getElementById("lead").textContent)', 20000, "the kept result after a reload");
    assert.deepEqual(page.errors, []);
  } finally { await close(); }
});

test("a K2 lost half way: the run ends, says so, and the other port is at 5 V", { skip, timeout: 120000 }, async () => {
  const { page, close } = await open();
  try {
    await ready(page);
    await click(page, "#find");
    await page.until("window.__fake.k2s.some(function (k) { return k.mv > 20000; })", 60000, "a raised port");
    await page.eval("(function () { var f = window.__fake, k = f.k2s.filter(function (x) { return x.mv <= 20000; })[0]; k.reboot(); f.hid.fire('disconnect', k); })()");
    await done(page, 30000);
    assert.equal(await page.eval("window.__k2multi.split.run.state"), "failed");
    assert.match(await text(page, "#top"), /is gone\. Connect it again/);
    assert.deepEqual(await atRest(page), [[false, 5000]]);
    assert.deepEqual(page.errors, []);
  } finally { await close(); }
});

test("one K2: the button waits and says why", { skip, timeout: 60000 }, async () => {
  const { page, close } = await open({ k2s: K2S.slice(0, 1) });
  try {
    await page.until("!!window.__k2multi.rig.slots[0].unit", 20000, "one K2");
    await page.until('/Connect two or three K2s/.test(document.getElementById("consent").textContent)', 5000, "the reason");
    assert.equal(await page.eval('document.getElementById("find").disabled'), true);
  } finally { await close(); }
});

test("the shell runner: the page over the K2 bridge, its files and its exit code", { skip: skip || fullOnly, timeout: 240000 }, async () => {
  const out = mkdtempSync(path.join(os.tmpdir(), "k2-hw-run-"));
  try {
    const said = [], r = await run(args(["--k2", "1-1.2", "--k2", "1-1.3", "--names", "C1,C2", "--fake", "even", "--speed", "6", "--out", out]), (s) => said.push(s));
    assert.equal(r.code, 0, said.join("\n"));
    assert.ok(said.includes("every port is at 5 V"));
    const res = JSON.parse(readFileSync(path.join(out, "result.json"), "utf8"));
    assert.equal(res.model.rule.kind, "even");
    assert.deepEqual(res.names, ["C1", "C2"]);
    for (const f of ["session.json", "result-1280.png", "result-380-dark.png"]) assert.ok(existsSync(path.join(out, f)), f);
  } finally { rmSync(out, { recursive: true, force: true }); }
  assert.throws(() => args(["--k2", "1-1.2", "--out", "x"]), /two or three/);
  assert.throws(() => args(["--k2", "1-1.2", "--k2", "1-1.2", "--out", "x"]), /different/);
});
