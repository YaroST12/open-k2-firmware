// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The busy indicator on the dashboard in headless Chrome against the fake K2 (tests/support/fakek2.js, fakepages.js), every reply
// held back by a delay (K2Remote calls wrapped through Link.track, as a slow K2 would hold the queue): the masthead line, the
// section bar with its dimmed data, the pressed ActionCell, the amber stall cleared by the next user action, and the page at 1280
// and 420 px mid-read (screenshots in runs/web-busy/png). Needs Chrome; skips without.
import { test, before, after } from "node:test";
import assert from "node:assert/strict";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { findChrome, launch, startServer, sleep } from "./support/chrome.mjs";
import { baseus, withIndex } from "./support/ctfixture.mjs";

const here = path.dirname(fileURLToPath(import.meta.url));
const png = path.join(here, "../runs/web-busy/png");
const skip = findChrome() ? false : "no chrome";
let srv;

before(async () => { if (!skip) srv = await startServer(); });
after(async () => { if (srv) await srv.close(); });

// Every K2Remote call waits window.__slowMs first; window.__stall names one call that then fails as a timeout.
const SLOW = `(function () {
  var P = K2Proto, R = P.K2Remote.prototype;
  if (window.__slowOn) return;
  window.__slowOn = true; window.__slowMs = 0; window.__stall = "";
  Object.keys(R).forEach(function (k) {
    var f = R[k];
    if (typeof f !== "function" || k === "probe") return;
    R[k] = function () {
      var self = this, a = arguments;
      if (window.__stall === k) { window.__stall = ""; return self.link.track(new Promise(function (r) { setTimeout(r, 300); }).then(function () { throw new P.RemoteTimeout("no response"); })); }
      if (!window.__slowMs) return f.apply(self, a);
      return self.link.track(new Promise(function (r) { setTimeout(r, window.__slowMs); }).then(function () { return f.apply(self, a); }));
    };
  });
})()`;
const cls = (id) => `(document.getElementById(${JSON.stringify(id)}).className || "")`;
const actCls = (act) => `(document.querySelector('.k-act[data-act=${act}]') || {}).className || ""`;
const press = (act) => `document.querySelector('.k-act[data-act=${act}]').click()`;

async function openCharger(page) {
  await page.goto(srv.url + "#charger");
  await page.until('document.querySelectorAll("#chg-offers .k-vc").length > 0', 10000, "the offers grid");
  await page.eval(SLOW);
}

test("a slow read: the masthead line after 250 ms, the section bar over its data, the pressed cell busy; all clear after", { skip }, async () => {
  const page = await launch({ width: 1280, height: 900, dark: true });
  try {
    await openCharger(page);
    await page.eval("__slowMs = 1800");
    await page.eval(press("readoffers"));
    await page.until(`/k-busy/.test(${actCls("readoffers")}) && document.querySelector('.k-act[data-act=readoffers]').disabled`, 400, "the pressed cell disabled at once");
    await page.until(`/k-bz-on/.test(${cls("gbar")})`, 1500, "the masthead line");
    await page.until(`/k-bz-on/.test(${actCls("readoffers")})`, 1500, "the bar inside the pressed cell");
    await page.until(`/k-bz-on/.test(${cls("c-pd")}) && /k-bz-top/.test(${cls("c-pd")})`, 1500, "the offers section bar");
    assert.ok(await page.eval('document.querySelectorAll("#chg-offers .k-vc").length > 0'), "old data stays while it re-reads");
    await page.until('getComputedStyle(document.getElementById("chg-offers")).opacity === "0.72"', 1000, "the data dims slightly");
    assert.match(await page.eval(`document.querySelector('.k-act[data-act=readoffers]').textContent`), /READ OFFERS/, "the label stays");
    await page.shot(path.join(png, "charger-midread-1280.png"), { full: false });
    await page.eval("__slowMs = 0");
    await page.until(`!/k-bz-on/.test(${actCls("readoffers")}) && !/k-bz-on/.test(${cls("c-pd")})`, 6000, "the bars clear");
    await page.until(`!/k-bz-on/.test(${cls("gbar")})`, 3000, "the masthead line clears");
    assert.deepEqual([...page.errors], []);
  } finally { await page.close(); }
});

test("long work shows its elapsed seconds; a stall turns amber and the next user action clears it", { skip }, async () => {
  const page = await launch({ width: 1280, height: 900, dark: true });
  try {
    await openCharger(page);
    await page.eval("__slowMs = 3500");
    await page.eval(press("readoffers"));
    await page.until(`/\\d s$/.test(document.getElementById("c-pd").getAttribute("data-bz") || "")`, 4000, "the elapsed seconds on the section");
    await page.until(`/ \\d s/.test(document.getElementById("k-foot").textContent)`, 2000, "the elapsed seconds in the footer");
    await page.shot(path.join(png, "charger-elapsed-1280.png"), { full: false });
    await page.eval("__slowMs = 0");
    await page.until(`!/k-bz-on/.test(${cls("c-pd")})`, 6000, "clear");
    // Nothing else may answer while the amber is checked: a page poll that succeeds ends the stall (busyEnd), and on a
    // loaded machine one lands inside the check. The stalled call itself still fails after 300 ms.
    await page.eval('__stall = "pdos"; __slowMs = 60000');
    await page.eval(press("readoffers"));
    await page.until(`/k-bz-err/.test(${cls("c-pd")})`, 4000, "amber on the stall");
    assert.equal(await page.eval('document.getElementById("c-pd").getAttribute("data-bz")'), "No answer from the K2");
    await page.until('!/Offers read/.test(document.getElementById("k-foot").textContent) && /answer|time/i.test(document.getElementById("k-foot").textContent)', 2000, "READ OFFERS reports the stall, not a success");
    await page.shot(path.join(png, "charger-stall-1280.png"), { full: false });
    await sleep(700);
    assert.match(await page.eval(cls("c-pd")), /k-bz-err/, "it stays until the user acts");
    await page.eval('document.body.dispatchEvent(new PointerEvent("pointerdown", { bubbles: true }))');
    await page.until(`!/k-bz-err/.test(${cls("c-pd")})`, 2000, "the next user action clears it");
    assert.deepEqual([...page.errors], []);
  } finally { await page.close(); }
});

test("mid-read at 420 px: the bars sit inside their hosts and nothing moves", { skip }, async () => {
  const page = await launch({ width: 420, height: 900, dark: true });
  try {
    await openCharger(page);
    const before = await page.eval('JSON.stringify(document.getElementById("chg-offers").getBoundingClientRect())');
    await page.eval("__slowMs = 1800");
    await page.eval(press("readoffers"));
    await page.until(`/k-bz-on/.test(${cls("c-pd")}) && /k-bz-on/.test(${cls("gbar")})`, 2000, "the bars");
    assert.equal(await page.eval('JSON.stringify(document.getElementById("chg-offers").getBoundingClientRect())'), before, "no layout shift");
    assert.equal(await page.eval("document.documentElement.scrollWidth <= innerWidth"), true, "no horizontal scroll");
    await page.shot(path.join(png, "charger-midread-420.png"), { full: false });
    await page.eval("__slowMs = 0");
    await page.until(`!/k-bz-on/.test(${cls("c-pd")})`, 6000, "clear");
    assert.deepEqual([...page.errors], []);
  } finally { await page.close(); }
});

// The K2's own progress fills the bar: a PD Spec run (item of items, its elapsed seconds) and a charger test (current of total),
// on their card hosts at both widths. A followed run never dims its section; its START cell stays busy while STOP stays live.
for (const width of [1280, 420]) test(`followed runs at ${width} px: the K2's n/m fills the bar, the run is not dimmed`, { skip }, async () => {
  const page = await launch({ width, height: 900, dark: true });
  try {
    await page.goto(srv.url + "#spec");
    await page.until('!document.getElementById("c-spec").hidden', 10000, "the spec card");
    await page.eval('Object.assign(__fake.spec, { state: "running", family: "Fixed steps", item: 3, items: 40, elapsed_s: 12 })');
    await page.until('/k-bz-det/.test(document.getElementById("c-spec").className)', 4000, "the spec bar filled");
    await page.until('/^Fixed steps 3\\/40 \\xb7 1\\d s$/.test(document.getElementById("c-spec").getAttribute("data-bz") || "")', 3000, "the spec text");
    assert.equal(await page.eval('document.getElementById("c-spec").style.getPropertyValue("--k-bz-p")'), "0.075");
    assert.doesNotMatch(await page.eval(cls("c-spec")), /k-bz-dim/, "a run is not a re-read: no dimming");
    await page.until(`/k-bz-on/.test(${actCls("specstart")}) && document.querySelector('.k-act[data-act=specstart]').disabled`, 3000, "START busy while the run goes on");
    assert.equal(await page.eval("document.querySelector('.k-act[data-act=specstop]').disabled"), false, "STOP stays live");
    await page.shot(path.join(png, `spec-run-${width}.png`), { full: false });
    await page.eval('Object.assign(__fake.spec, { state: "finished", stop: "done" })');
    await page.until(`!/k-bz-on/.test(${cls("c-spec")}) && !/k-bz-on/.test(${actCls("specstart")})`, 4000, "the run ends, the bars go");

    await page.eval("location.hash = '#test'");
    await page.until('!document.getElementById("c-ctrun").hidden', 10000, "the charger test card");
    await page.eval("__fake.plan = " + JSON.stringify(withIndex(baseus())));
    await page.eval('document.getElementById("ctr-start").click()');
    await page.eval('document.getElementById("ctr-go").click()');
    await page.until('!document.getElementById("ctr-live").hidden && !!__fake.run', 10000, "the run started");
    await page.eval("__fake.advance(3)");
    await page.until('/k-bz-det/.test(document.getElementById("c-ctrun").className) && /^Scan protocols 3\\/\\d+/.test(document.getElementById("c-ctrun").getAttribute("data-bz") || "")', 6000, "the charger test bar at 3/n");
    assert.doesNotMatch(await page.eval(cls("c-ctrun")), /k-bz-dim/);
    assert.equal(await page.eval('getComputedStyle(document.getElementById("ctr-live")).opacity'), "1", "the live run stays at full strength");
    assert.equal(await page.eval("document.documentElement.scrollWidth <= innerWidth"), true, "no horizontal scroll");
    await page.shot(path.join(png, `ct-run-${width}.png`), { full: false });
    await page.eval("__fake.end('done')");
    await page.until(`!/k-bz-on/.test(${cls("c-ctrun")})`, 6000, "the run ends, the bar goes");
    assert.deepEqual([...page.errors], []);
  } finally { await page.close(); }
});

// The charger survey the K2 runs on its own (GET_STATE bytes 54..56): the Charger page's Info section fills to the K2's
// resolved/planned with "Reading charger n/m" and its seconds; an older 54-byte state shows no bar.
test("the charger survey: Reading charger n/m from the polled state fills the charger section", { skip }, async () => {
  const page = await launch({ width: 1280, height: 900, dark: true });
  try {
    await openCharger(page);
    await page.eval(`K2Proto.K2Remote.prototype.state = async function () {
      var b = new Uint8Array(window.__sv === undefined ? 54 : 57);
      if (window.__sv) { b[54] = 1; b[55] = window.__sv[0]; b[56] = window.__sv[1]; }
      return K2Proto.decodeState(b);
    }`);
    await sleep(1200);
    assert.doesNotMatch(await page.eval(cls("chg-info")), /k-bz-on/, "a 54-byte state: no survey bar");
    await page.eval("__sv = [3, 7]");
    await page.until('/k-bz-det/.test(document.getElementById("chg-info").className)', 3000, "the survey bar");
    await page.until('/^Reading charger 3\\/7 \\xb7 \\d+ s$/.test(document.getElementById("chg-info").getAttribute("data-bz") || "")', 4000, "Reading charger 3/7 with its seconds");
    assert.equal(await page.eval('document.getElementById("chg-info").style.getPropertyValue("--k-bz-p")'), "0.429");
    await page.shot(path.join(png, "charger-survey-1280.png"), { full: false });
    await page.eval("__sv = null");
    await page.until('!/k-bz-on/.test(document.getElementById("chg-info").className)', 3000, "the survey ends, the bar goes");
    assert.deepEqual([...page.errors], []);
  } finally { await page.close(); }
});
