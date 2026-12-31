// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The dashboard's layout check in headless Chrome against a fake K2: every route at 1280, 960 and 420 px, connected and not connected.
// Ported from the lab's measure(): no horizontal scroll, nothing outside the screen, no ellipsis, no wrapped one-line cell, no
// two text boxes on top of each other, no "undefined"/"NaN" in the text. Needs Chrome; skips without.
import { describe, test, before, after } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { findChrome, launch, startServer, sleep } from "./support/chrome.mjs";
import { DASH_MEASURE as MEASURE, DASH_MEASURE_END as MEASURE_END } from "./support/measure.mjs";
import { full } from "./support/tier.mjs";

const here = path.dirname(fileURLToPath(import.meta.url));
const kit = readFileSync(path.join(here, "../tools/web/k2kit.js"), "utf8");
const ROUTES = kit.match(/var ROUTES = \[([^\]]*)\]/)[1].match(/"(\w+)"/g).map((s) => s.slice(1, -1));
const NW = ["PD Stress", "Loop probe"];
const skip = findChrome() ? false : "no chrome";
let srv;

before(async () => { if (!skip) srv = await startServer(); });
after(async () => { if (srv) await srv.close(); });

async function sweep(width, connected, seeded) {
  const page = await launch({ width, height: width < 700 ? 860 : 800, mobile: width < 700 });
  const viol = [], notes = [];
  try {
    await page.goto(srv.url + "#home");
    await page.until('window.__fake && document.querySelectorAll("#rail a").length > 8', 10000, "the rail");
    await page.until('document.getElementById("status").textContent !== "not connected"', 10000, "the fake link");
    await sleep(500);
    if (seeded) {   // the seeded replies are read on the new connection: wait for them, a fixed sleep let a loaded run sweep the old values
      await page.eval("__fake.seed(); document.getElementById('connect').click(); document.getElementById('connect').click()");
      // 216.0: the seeded state poll; the source name: the card list and match reads of the new connection
      await page.until('document.getElementById("b-home").textContent.indexOf("216.0") >= 0 && /Anker 737 Prime 300W/.test(document.getElementById("hm-right").textContent)', 8000, "the seeded values");
    }
    if (!connected) {
      await page.eval('document.getElementById("connect").click()');
      await page.until('document.getElementById("connect").textContent === "Connect"', 4000, "disconnected");
    }
    const stops = ROUTES.filter((r) => r !== "nw" && (r !== "menu" || width < 700)).map((r) => r).concat(NW.map((a) => "nw:" + a));
    for (const r of stops) {
      await page.eval("location.hash = " + JSON.stringify("#" + r));
      await page.until("document.getElementById('main').getAttribute('data-route') === " + JSON.stringify(r.split(":")[0]), 3000, "route " + r);
      await sleep(350);
      const v = await page.eval(MEASURE);
      if (seeded && (r === "settings" || r === "tools")) {   // every detail pane: each settings row picked, each tool hovered
        const items = await page.eval("JSON.stringify([...document.querySelectorAll('[data-item^=\"set:\"],[data-item^=\"tool:\"]')].map(function (e) { return e.getAttribute('data-item'); }))");
        for (const it of JSON.parse(items)) {
          await page.eval("(function(){var e=document.querySelector('[data-item=\"" + it + "\"]');e.dispatchEvent(new MouseEvent(" + (it.startsWith("set:") ? "'click'" : "'mouseover'") + ",{bubbles:true}));})()");
          await sleep(120);
          for (const x of await page.eval(MEASURE)) viol.push(r + "@" + width + "/seed/" + it + " " + x.k + " " + (x.t || "") + (x.d ? " by " + x.d : ""));
        }
      }
      if (connected && r === "twins") {   // the Details pane of the first twin
        await page.until('document.querySelector("#tw-list .k-rl-row")', 4000, "twin list");
        await page.eval('document.querySelector("#tw-list .k-rl-row").click()');
        await page.until('document.querySelector("#tw-det .k-kv")', 4000, "twin details");
        await sleep(300);
        for (const x of await page.eval(MEASURE)) viol.push(r + "@" + width + (seeded ? "/seed" : "") + "/details " + x.k + " " + (x.t || "") + (x.d ? " by " + x.d : ""));
      }
      const ve = await page.eval(MEASURE_END);
      await page.eval("(function(){var c=document.querySelector('.k-content');if(c)c.scrollTop=0;})()");
      for (const x of v.concat(ve)) viol.push(r + "@" + width + (connected ? "" : "/off") + (seeded ? "/seed" : "") + " " + x.k + " " + (x.t || "") + (x.d ? " by " + x.d : ""));
      const sy = await page.eval("(function(){var c=document.querySelector('.k-content');return c?c.scrollHeight-c.clientHeight:0;})()");
      if (sy > 1) notes.push(r + "@" + width + " scrolls y by " + sy);
    }
    assert.deepEqual([...page.errors], [], "page errors");
  } finally { await page.close(); }
  return { viol, notes };
}

// Each sweep drives its own page and mostly waits for it, so three run at a time. The quick gate takes the worst-case values at the two
// outer widths, the plain ones at the middle one and the unconnected pages on a phone.
const QUICK = ["1280 seeded", "420 seeded", "960 connected", "420 off"];
describe("layout", { concurrency: 3 }, () => {
  for (const width of [1280, 960, 420]) for (const [connected, seeded] of [[true, false], [false, false], [true, true]])
    if (full || QUICK.includes(width + (seeded ? " seeded" : connected ? " connected" : " off")))
    test("layout: every route at " + width + " px, " + (connected ? "connected" : "not connected") + (seeded ? ", worst-case values" : "") + ", no overflow or overlap", { skip }, async () => {
      const { viol } = await sweep(width, connected, seeded);
      assert.deepEqual(viol.slice(0, 25), [], viol.length + " violations");
    });
});

// The lab's page bodies fill from the replies: worst-case values reach every body, and a reply-less field reads a dim word.
test("page bodies: the seeded replies reach Home, Link, Charger, Tools, Settings and K2", { skip }, async () => {
  const page = await launch({ width: 1280, height: 800 });
  try {
    await page.goto(srv.url + "#home");
    await page.until('window.__fake && document.querySelectorAll("#rail a").length > 8', 10000, "the rail");
    await page.until('document.getElementById("status").textContent !== "not connected"', 10000, "the fake link");
    await page.eval("__fake.seed(); document.getElementById('connect').click(); document.getElementById('connect').click()");
    const t = (id) => "document.getElementById(" + JSON.stringify(id) + ").textContent";
    await page.until(t("b-home") + ".indexOf('216.0') >= 0 && document.querySelectorAll('#b-home .k-it').length === 8", 8000, "Home: power and 8 offers");
    const kvv = (box, key) => "(function(){var r=[...document.querySelectorAll('#" + box + " .k-kv-row')].filter(function(x){return x.querySelector('.k-kv-k').textContent===" + JSON.stringify(key) + ";})[0];return r?r.querySelector('.k-kv-v').textContent:'';})()";
    await page.until(kvv("hm-right", "Source") + " === 'Anker 737 Prime 300W' && " + kvv("hm-right", "Cable") + " === '5A e-marked' && " + kvv("hm-right", "Sink") + " === '36V 6A 216W'", 8000, "Home: source, cable, sink");
    // controls are not rebuilt by the poll: a click between press and release lands on the same node
    await page.eval("window.__seg = document.querySelector('#hm-win [data-seg]')");
    await sleep(1500);
    assert.equal(await page.eval("window.__seg.isConnected"), true, "the window picker survives the poll");
    // the wrap check flags a forced wrap (the sweep's predicate is live)
    const forced = await page.eval("(function(){var d=document.createElement('div');d.className='k-hint';d.style.cssText='white-space:normal;width:60px';d.textContent='one two three four';document.getElementById('hm-right').appendChild(d);var v=" + MEASURE + ";d.remove();return v.filter(function(x){return x.k==='wrapped';}).length;})()");
    assert.ok(forced >= 1, "a forced wrap is reported");
    assert.match(await page.eval(t("b-home")), /100% of the 36V 6A contract/);
    await page.eval("location.hash = '#link'");
    await page.until("document.querySelectorAll('#b-link .k-slice').length === 3 && /216W max/.test(" + t("b-link") + ")", 8000, "Link slices");
    await page.eval("window.__sl = document.getElementById('lk-snk')"); await sleep(1500);
    assert.equal(await page.eval("window.__sl.isConnected && window.__sl === document.getElementById('lk-snk')"), true, "the Sink slice link survives the poll");
    await page.eval("location.hash = '#charger'");
    await page.until("/Anker Innovations Limited/.test(" + t("chg-info") + ") && /291A:2000/i.test(" + t("chg-info") + ")", 8000, "Charger identity");
    assert.match(await page.eval(t("chg-info")), /8 PDO\s*PPS\s*AVS\s*EPR/);
    await page.eval("location.hash = '#tools'");
    await page.until("document.querySelectorAll('#b-tools .k-it').length === 13", 4000, "the tool list");   // Resistance went in 1.4, the Cable library came in
    const toolsBefore = await page.eval("Array.from(document.querySelectorAll('#b-tools [data-item^=\"tool:\"]')).map(el => ({ h: el.offsetHeight, top: Math.round(el.getBoundingClientRect().top) }))");
    await page.eval("document.querySelector('[data-item=\"tool:cards\"]').dispatchEvent(new MouseEvent('mouseover', { bubbles: true }))");
    await page.until("/Charger library/.test(document.querySelector('#b-tools .k-stk:last-child').textContent) && document.querySelectorAll('#b-tools .k-cnt-c').length === 3", 4000, "the cards tally");
    const toolsAfter = await page.eval("Array.from(document.querySelectorAll('#b-tools [data-item^=\"tool:\"]')).map(el => ({ h: el.offsetHeight, top: Math.round(el.getBoundingClientRect().top) }))");
    assert.deepEqual(toolsAfter, toolsBefore, "hovering a tool row must not fan out or shift rows");
    await page.eval("location.hash = '#settings'");
    await page.until("/dim 5 min/.test(" + t("b-settings") + ") && /Phone/.test(" + t("b-settings") + ") && /HID, replug/.test(" + t("set-list") + ")", 8000, "settings tails");
    await page.eval("document.querySelector('[data-seg=\"bright:50\"]').click()");
    await page.until("document.querySelector('[data-seg=\"bright:50\"]').getAttribute('aria-pressed') === 'true' && /Brightness 50%/.test(" + t("k-foot") + ")", 4000, "a brightness write");
    // every K2 row is on the list; a pick writes the saved setting through SETTINGS
    for (const k of ["usb_link", "autorotate", "rotate_buttons", "smoothing", "wake_port", "test_level", "legacy_units", "sweep_resolution", "long_back", "home_boxes", "display", "state", "boot"])
      assert.equal(await page.eval("!!document.querySelector('[data-item=\"set:" + k + "\"]')"), true, "row " + k);
    // Screenshot (2026-12-05) and Then PD Spec (2026-12-19) are retired: no row, whatever the K2 answers
    assert.equal(await page.eval("!!document.querySelector('[data-item=\"set:screenshot\"]')"), false, "no Screenshot row");
    assert.equal(await page.eval("!!document.querySelector('[data-item=\"set:spec_after\"]')"), false, "no Then PD Spec row");
    await page.eval("document.querySelector('[data-item=\"set:test_level\"]').click()");
    await page.until("!!document.querySelector('[data-item=\"pick:sw:test_level:2\"]')", 4000, "the Test level picker");
    await page.eval("document.querySelector('[data-item=\"pick:sw:test_level:2\"]').click()");
    await page.until("/Test level Deep saved/.test(" + t("k-foot") + ")", 4000, "a Test level write");
    // USB Link: a mode that drops the page's HID link arms first (NEED_CONFIRM), the second press saves with confirm
    await page.eval("document.querySelector('[data-item=\"set:usb_link\"]').click()");
    await page.until("!!document.querySelector('[data-item=\"pick:sw:usb_link:8\"]')", 4000, "the USB Link picker");
    await page.eval("document.querySelector('[data-item=\"pick:sw:usb_link:8\"]').click()");
    await page.until("/Press again to save/.test(" + t("set-det") + ")", 4000, "the USB Link warning");
    assert.equal(await page.eval("__fake.settings[0]"), 1, "the first press stores nothing");
    await page.eval("document.querySelector('[data-item=\"pick:sw:usb_link:8\"]').click()");
    await page.until("__fake.settings[0] === 8 && /Replug to apply/.test(" + t("k-foot") + ")", 4000, "the confirmed USB Link write");
    assert.deepEqual(await page.eval("__fake.sent.filter(function(s){return s.key==='usb_link';}).map(function(s){return s.confirm;})"), [false, true]);
    await page.eval("document.querySelector('[data-item=\"set:boot\"]').click()");
    await page.until("/489244e0-dirty/.test(" + t("set-det") + ")", 4000, "Boot info");
    // Reset & re-read: two presses on the Charger action list, confirm sent
    await page.eval("location.hash = '#charger'");
    await page.until("!!document.querySelector('#chg-acts [data-act=\"resetlink\"]')", 4000, "the Reset & re-read cell");
    await page.eval("document.querySelector('#chg-acts [data-act=\"resetlink\"]').click()");
    assert.equal(await page.eval("__fake.sent.filter(function(s){return s.call==='linkReset';}).length"), 0, "the first press only arms");
    await page.eval("document.querySelector('#chg-acts [data-act=\"resetlink\"]').click()");
    await page.until("__fake.sent.some(function(s){return s.call==='linkReset' && s.confirm;}) && /Resetting the link/.test(" + t("k-foot") + ")", 4000, "Reset & re-read");
    await page.eval("location.hash = '#k2'");
    await page.until("document.querySelectorAll('#k2-bars .k-pbr').length === 3 && /Q6.03/.test(" + t("k2-info") + ")", 8000, "K2 memory bars and hardware");
    assert.deepEqual([...page.errors], []);
  } finally { await page.close(); }
});
