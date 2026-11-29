// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The dashboard's layout check in headless Chrome against a fake K2: every route at 1280 and 420 px, connected and not connected.
// Ported from the lab's measure(): no horizontal scroll, nothing outside the screen, no ellipsis, no wrapped one-line cell, no
// two text boxes on top of each other, no "undefined"/"NaN" in the text. Needs Chrome; skips without.
import { test, before, after } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { findChrome, launch, startServer, sleep } from "./support/chrome.mjs";

const here = path.dirname(fileURLToPath(import.meta.url));
const kit = readFileSync(path.join(here, "../tools/web/k2kit.js"), "utf8");
const ROUTES = kit.match(/var ROUTES = \[([^\]]*)\]/)[1].match(/"(\w+)"/g).map((s) => s.slice(1, -1));
const NW = ["Battery", "Twins", "PD Limit", "PD Stress", "Loop probe"];
const skip = findChrome() ? false : "no chrome";
// Runs inside the page (serialised with toString), so it uses nothing from this module.
function measure(atEnd) {
  var W = innerWidth, out = [];
  function vis(e) { var r = e.getBoundingClientRect(); if (!r.width || !r.height) return false;
    for (var p = e; p && p !== document.body; p = p.parentElement) { var cs = getComputedStyle(p); if (cs.display === "none" || cs.visibility === "hidden" || p.hidden) return false;
      if (p.tagName === "DETAILS" && !p.open && e.tagName !== "SUMMARY" && !e.closest("summary")) return false; }
    return true; }
  function clipRoot(e) { for (var p = e.parentElement; p && p !== document.body; p = p.parentElement) { var cs = getComputedStyle(p); if (cs.overflowX !== "visible" || cs.overflowY !== "visible") return p; } return null; }
  function inClip(e, r) { var c = clipRoot(e); while (c) { var b = c.getBoundingClientRect();
      if (r.right < b.left + 1 || r.left > b.right - 1 || r.bottom < b.top + 1 || r.top > b.bottom - 1) return false; c = clipRoot(c); } return true; }
  function label(e) { return (e.id ? "#" + e.id : e.tagName.toLowerCase() + (typeof e.className === "string" && e.className ? "." + e.className.split(" ")[0] : "")); }
  var root = document.querySelector(".k-app") || document.body, all = Array.prototype.slice.call(root.querySelectorAll("*")), boxes = [];
  if (document.documentElement.scrollWidth > W + 1) out.push({ k: "page-hscroll", d: document.documentElement.scrollWidth - W });
  all.forEach(function (e) {
    if (!vis(e)) return;
    var own = Array.prototype.filter.call(e.childNodes, function (n) { return n.nodeType === 3 && n.nodeValue.trim(); });
    var r = e.getBoundingClientRect(), t = e.textContent.trim().slice(0, 28);
    if (inClip(e, r) && (r.right > W + 1 || r.left < -1)) out.push({ k: "outside-screen", t: label(e) + " " + t, d: Math.round(Math.max(r.right - W, -r.left)) });
    if (!own.length) return;
    var cs = getComputedStyle(e);
    if (cs.textOverflow === "ellipsis") out.push({ k: "ellipsis", t: label(e) + " " + t });
    if (cs.display !== "inline" && cs.overflowX === "visible" && e.scrollWidth > e.clientWidth + 1 && !e.closest("pre,canvas,.k-scroll")) out.push({ k: "overflow-x", t: label(e) + " " + t, d: e.scrollWidth - e.clientWidth });
    var rg = document.createRange(); rg.selectNodeContents(e);
    var rects = Array.prototype.filter.call(rg.getClientRects(), function (q) { return q.width > 0 && q.height > 0; });
    if (!rects.length) return;
    // two rects on separate lines: one starts below the other's bottom (mixed type sizes on one line still overlap vertically)
    var lines2 = rects.some(function (q) { return rects.some(function (p) { return q.top >= p.bottom - 1; }); });
    // one-line cells: strip, rail, masthead, buttons, pills, tails, units never wrap
    if (lines2 && e.closest(".k-strip,.k-rail,.k-mast,button,.k-act,.k-pill,.k-btn,.k-rl-row,.k-vc,.k-kv-v,.k-kv-l,.k-kv-k,.k-cell,.k-idb,.k-slice,.k-it,.k-cnt-c,.k-hint,.k-lvl,.k-shd,.k-trow-l,.k-vals,.k-hero,.k-pbr-h,.k-chip")) out.push({ k: "wrapped", t: label(e) + " " + t });
    var b = rg.getBoundingClientRect();
    if (inClip(e, b)) boxes.push({ e: e, b: b });
  });
  for (var i = 0; i < boxes.length; i++) for (var j = i + 1; j < boxes.length; j++) {
    var a = boxes[i], c = boxes[j];
    if (a.e.contains(c.e) || c.e.contains(a.e)) continue;
    if (!atEnd && (a.e.closest(".k-pagefoot") || c.e.closest(".k-pagefoot"))) continue;   // rows scroll under the sticky footer; the end pass checks they come out
    var ia = a.b.height * .2, ic = c.b.height * .2;   // a text box is the em box: the ink sits inside it, so lines may share the padding
    var w = Math.min(a.b.right, c.b.right) - Math.max(a.b.left, c.b.left), h = Math.min(a.b.bottom - ia, c.b.bottom - ic) - Math.max(a.b.top + ia, c.b.top + ic);
    if (w > 1 && h > 1) out.push({ k: "overlap", t: label(a.e) + " " + a.e.textContent.trim().slice(0, 16) + " | " + label(c.e) + " " + c.e.textContent.trim().slice(0, 16) });
  }
  var txt = root.innerText || ""; var bad = txt.match(/undefined|NaN|\[object|\bnull\b/g);
  if (bad) out.push({ k: "bad-text", t: bad.slice(0, 4).join(",") });
  return out;
}
const MEASURE = "(" + measure.toString() + ")(false)";
// The same at the end of the scroll, footer included: nothing may stay under the sticky footer.
const MEASURE_END = "(function(){var c=document.querySelector('.k-content');if(c)c.scrollTop=c.scrollHeight;return (" + measure.toString() + ")(true).filter(function(x){return x.k===\"overlap\"&&/k-foot/.test(x.t);});})()";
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
    if (seeded) { await page.eval("__fake.seed(); document.getElementById('connect').click(); document.getElementById('connect').click()"); await sleep(2500); }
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

for (const width of [1280, 420]) for (const [connected, seeded] of [[true, false], [false, false], [true, true]])
  test("layout: every route at " + width + " px, " + (connected ? "connected" : "not connected") + (seeded ? ", worst-case values" : "") + ", no overflow or overlap", { skip }, async () => {
    const { viol } = await sweep(width, connected, seeded);
    assert.deepEqual(viol.slice(0, 25), [], viol.length + " violations");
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
    await page.until("/Anker 737 Prime 300W/.test(" + t("b-home") + ") && /5A e-marked/.test(" + t("b-home") + ") && /36V 6A 216W/.test(" + t("b-home") + ")", 8000, "Home: source, cable, sink");
    assert.match(await page.eval(t("b-home")), /100% of the 36V 6A contract/);
    await page.eval("location.hash = '#link'");
    await page.until("document.querySelectorAll('#b-link .k-slice').length === 3 && /216W max/.test(" + t("b-link") + ")", 8000, "Link slices");
    await page.eval("location.hash = '#charger'");
    await page.until("/Anker Innovations Limited/.test(" + t("chg-info") + ") && /291A:2000/i.test(" + t("chg-info") + ")", 8000, "Charger identity");
    assert.match(await page.eval(t("chg-info")), /8 PDO, PPS, AVS, EPR/);
    await page.eval("location.hash = '#tools'");
    await page.until("document.querySelectorAll('#b-tools .k-it').length === 11", 4000, "the tool list");
    await page.eval("document.querySelector('[data-item=\"tool:cards\"]').dispatchEvent(new MouseEvent('mouseover', { bubbles: true }))");
    await page.until("/Charger results/.test(document.querySelector('#b-tools .k-stk:last-child').textContent) && document.querySelectorAll('#b-tools .k-cnt-c').length === 3", 4000, "the cards tally");
    await page.eval("location.hash = '#settings'");
    await page.until("/dim 5 min/.test(" + t("b-settings") + ") && /phone/.test(" + t("b-settings") + ")", 8000, "settings tails");
    await page.eval("document.querySelector('[data-seg=\"bright:50\"]').click()");
    await page.until("document.querySelector('[data-seg=\"bright:50\"]').getAttribute('aria-pressed') === 'true' && /Brightness 50%/.test(" + t("k-foot") + ")", 4000, "a brightness write");
    await page.eval("location.hash = '#k2'");
    await page.until("document.querySelectorAll('#k2-bars .k-pbr').length === 3 && /Q6.03/.test(" + t("k2-info") + ")", 8000, "K2 memory bars and hardware");
    assert.deepEqual([...page.errors], []);
  } finally { await page.close(); }
});
