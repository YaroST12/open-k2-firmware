// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// tools/web/k2multi.html in headless Chrome against fake K2s: they reconnect by themselves, a request above 5 V asks
// first, a change on one port shows its timing, device text stays text, and 380 px has no sideways scroll. Skips without
// Chrome.
import { test } from "node:test";
import assert from "node:assert/strict";
import { findChrome } from "./support/chrome.mjs";
import { click, openPage } from "./support/multipage.mjs";

const skip = findChrome() ? false : "no chrome";
const K2S = [{ port: 1, plugged: true }, { port: 2, minor: 4, version: "1.5<img src=x onerror=p()>" }, { port: 3, minor: 5 }];
const slot = (page, n) => page.eval(`(function () { var s = document.querySelector('[data-slot="${n}"]'), q = function (c) { var e = s.querySelector(c); return e && !e.closest("[hidden]") ? e.textContent : null; };
  return { state: q(".state"), contract: q(".contract"), offered: q(".offered"), info: q(".info"), msg: q(".msg"), confirm: q(".confirm .q"),
           detach: !!s.querySelector('[data-act="detach"]') && !s.querySelector('[data-act="detach"]').closest("[hidden]") }; })()`);

test("three K2s: reconnect, request with a question, a change with its timing, 380 px", { skip, timeout: 120000 }, async () => {
  const { page, close } = await openPage({ k2s: K2S, names: ["C1", "C2", "A"] }, { width: 1280, height: 900 });
  try {
    await page.until("window.__k2multi.rig.slots.every(function (s) { return s.unit; })", 20000, "the allowed K2s connect by themselves");
    await page.until('document.querySelector(\'[data-slot="1"] .offered\').textContent === "best 100 W"', 20000, "offers of port 1");
    await page.until('document.querySelector(\'[data-slot="3"] .state\').textContent === "no charger"', 20000, "state of port 3");
    let ids = [];
    for (let n = 1; n <= 3; n++) ids.push((await slot(page, n)).info);
    // slots follow the connection order: find the one with the unplugged K2s and the plugged one
    const port1 = ids.findIndex((t) => t.includes("hardware 17.3")) + 1 || 1;
    await page.until(`document.querySelector('[data-slot="${port1}"] [data-req="5"]')`, 20000, "a 20 V offer");
    await click(page, port1, '[data-req="5"]');
    assert.match((await slot(page, port1)).confirm, /Request 20 V on /);
    assert.equal((await slot(page, port1)).contract, "5 V 3 A", "nothing is sent before the answer");
    await click(page, port1, '[data-act="yes"]');
    await page.until(`document.querySelector('[data-slot="${port1}"] .contract').textContent === "20 V 5 A"`, 20000, "20 V");
    await page.until("window.__k2multi.rig.changes().every(function (c) { return !c.open; })", 20000, "the request's change settles");
    const other = [1, 2, 3].find((n) => n !== port1);
    await click(page, other, '[data-act="attach"]');
    await page.until('document.getElementById("changes").textContent.indexOf("new list, contract changed") >= 0', 20000, "the other port's change");
    const text = await page.eval('document.getElementById("changes").textContent');
    assert.match(text, /attaches/);
    assert.match(text, /ms± \d+ ms/);
    await page.until('!document.getElementById("sharebox").hidden', 20000, "the sharing table");
    assert.equal(await page.eval("!document.querySelector('.slot img') && document.getElementById('slots').textContent.indexOf('<img src=x') >= 0"), true, "device text is text");
    assert.equal(await page.eval('document.querySelectorAll("#lanes svg.lane").length'), 3);
    await page.send("Emulation.setDeviceMetricsOverride", { width: 380, height: 800, deviceScaleFactor: 1, mobile: true });
    await page.until("window.innerWidth === 380", 5000, "380 px");
    assert.equal(await page.eval("document.documentElement.scrollWidth <= window.innerWidth"), true, "no sideways scroll at 380 px");
    assert.deepEqual(page.errors, []);
  } finally { await close(); }
});

test("older firmware: no Detach button", { skip, timeout: 60000 }, async () => {
  const { page, close } = await openPage({ k2s: [{ port: 1, plugged: true, features: { detach: false } }] }, { width: 1280, height: 900 });
  try {
    await page.until('document.querySelector(\'[data-slot="1"] .contract\').textContent === "5 V 3 A"', 20000, "connected");
    assert.equal((await slot(page, 1)).detach, false);
  } finally { await close(); }
});

const pick = (page, n, value) => page.eval(`(function () { var e = document.querySelector('[data-slot="${n}"] .pick'); e.value = "${value}"; e.dispatchEvent(new Event("change", { bubbles: true })); })()`);
const cable = (page, n) => page.eval(`(function () { var s = document.querySelector('[data-slot="${n}"]'), q = function (c) { var e = s.querySelector(c); return e && !e.closest("[hidden]") ? e.textContent : null; };
  var e = s.querySelector(".pick"); return { choice: e.closest("[hidden]") ? null : e.value, note: q(".cnote"), ask: q(".cq"), offers: q(".offers"), stored: localStorage.getItem("k2multi.cables") }; })()`);

test("the cable: the 3 A line, a choice that asks, the 5 A and EPR offers, a 28 V request", { skip, timeout: 90000 }, async () => {
  const { page, close } = await openPage({ k2s: [{ port: 1, plugged: true }], world: { needCable: true } }, { width: 1280, height: 900 });
  try {
    await page.until('document.querySelector(\'[data-slot="1"] .offered\').textContent === "best 60 W"', 20000, "3 A offers");
    let c = await cable(page, 1);
    assert.equal(c.choice, "none");
    assert.equal(c.note, "No 5 A cable seen: the charger stays at 3 A. Choose a cable to present one.");
    await pick(page, 1, "1");
    c = await cable(page, 1);
    assert.match(c.ask, /^Present EPR 50V 5A on .*\? The port re-attaches: power drops for a moment\.$/);
    await click(page, 1, '[data-act="cno"]');
    assert.equal((await cable(page, 1)).choice, "none", "Cancel keeps the port as it is");
    await pick(page, 1, "1");
    await click(page, 1, '[data-act="cyes"]');
    await page.until('document.querySelector(\'[data-slot="1"] [data-req="8"]\')', 20000, "the 28 V offer");
    await page.until('document.querySelector(\'[data-slot="1"] .cnote\').textContent === "The charger read this cable."', 20000, "the cable line");
    c = await cable(page, 1);
    assert.equal(c.choice, "1");
    assert.equal(c.stored, "[1,null,null]");
    await click(page, 1, '[data-req="8"]');
    await click(page, 1, '[data-act="yes"]');
    await page.until('document.querySelector(\'[data-slot="1"] .contract\').textContent === "28 V 5 A"', 20000, "28 V");
    await page.send("Emulation.setDeviceMetricsOverride", { width: 380, height: 800, deviceScaleFactor: 1, mobile: true });
    await page.until("window.innerWidth === 380", 5000, "380 px");
    assert.equal(await page.eval("document.documentElement.scrollWidth <= window.innerWidth"), true);
    assert.deepEqual(page.errors, []);
  } finally { await close(); }
});

test("older firmware: no cable choice, and the line says why", { skip, timeout: 60000 }, async () => {
  const { page, close } = await openPage({ k2s: [{ port: 1, plugged: true, features: { cable: false } }], world: { needCable: true } }, { width: 1280, height: 900 });
  try {
    await page.until('document.querySelector(\'[data-slot="1"] .offered\').textContent === "best 60 W"', 20000, "connected");
    const c = await cable(page, 1);
    assert.equal(c.choice, null);
    assert.equal(c.note, "No 5 A cable seen: the charger stays at 3 A. To present a cable, update the K2 firmware.");
    assert.deepEqual(page.errors, []);
  } finally { await close(); }
});
