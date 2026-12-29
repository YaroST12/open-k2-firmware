// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The results page (/r/) and the shared report files as the site serves them: the dashboard's embedded copies match their sources
// (tools/web/sync_proto.py), k2.html stays one self-contained file, make site stages every file /r/ links, and in headless Chrome
// /r/ draws a golden link at 1280 and 420 px with no layout fault, saves it to the browser history, and the dashboard on the same
// origin lists it (one history for both pages). The Chrome part skips without Chrome.
import { test, before, after } from "node:test";
import assert from "node:assert/strict";
import { readFileSync, existsSync, mkdtempSync, rmSync, mkdirSync, cpSync } from "node:fs";
import { spawnSync } from "node:child_process";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { findChrome, launch, sleep } from "./support/chrome.mjs";
import { MEASURE } from "./support/measure.mjs";
import { full } from "./support/tier.mjs";
import { serve, goldenLinks } from "../tools/web/shoot_report.mjs";

const root = path.join(path.dirname(fileURLToPath(import.meta.url)), "..");
const web = path.join(root, "tools/web");
const html = readFileSync(path.join(web, "k2.html"), "utf8");

test("every embed in k2.html matches its source file", () => {
  const py = readFileSync(path.join(web, "sync_proto.py"), "utf8");
  const embeds = [...py.matchAll(/\("(script|style)", "([\w-]+)", "([^"]+)"\)/g)];
  assert.ok(embeds.length >= 13);
  for (const [, tag, id, name] of embeds) {
    const at = html.indexOf("<" + tag + ' id="' + id + '">\n');
    assert.ok(at >= 0, id);
    const body = html.slice(at + tag.length + id.length + 9, html.indexOf("</" + tag + ">", at));
    assert.equal(body, readFileSync(path.join(web, name), "utf8"), id + " drifted: run make web-sync");
  }
});

test("k2.html loads nothing from outside itself", () => {
  assert.doesNotMatch(html, /<script[^>]+src=/);
  assert.doesNotMatch(html, /<link[^>]+stylesheet[^>]+href="(?!https:)/);   // only the web font comes from outside
});

let site = null;
before(() => {
  mkdirSync(path.join(root, "runs"), { recursive: true });
  site = mkdtempSync(path.join(root, "runs", "site-test-"));
  const r = spawnSync("make", ["-s", "site", "BUILD_DIR=" + path.join(site, "build"), "SITE_DIR=" + path.join(site, "out")], { cwd: root, encoding: "utf8" });
  assert.equal(r.status, 0, r.stdout + r.stderr);
});
after(() => { if (site) rmSync(site, { recursive: true, force: true }); });

test("make site stages every script and stylesheet /r/ links", () => {
  const out = path.join(site, "out"), page = readFileSync(path.join(out, "r/index.html"), "utf8");
  const refs = [...page.matchAll(/(?:src|href)="([^"#:]+)"/g)].map((m) => m[1]);
  assert.ok(refs.includes("../k2report.js") && refs.includes("../k2report.css") && refs.includes("../k2history.js"));
  for (const r of refs) assert.ok(existsSync(path.join(out, "r", r)), r + " is not staged");
  assert.ok(existsSync(path.join(out, "k2.html")));
});

const skip = findChrome() ? false : "no chrome";
test("/r/ draws golden links without layout faults and shares one history with the dashboard", { skip, timeout: 120000 }, async () => {
  const srv = await serve(path.join(site, "out")), L = goldenLinks();
  try {
    for (const w of [1280, 420]) {
      const page = await launch({ width: w, height: 900 });
      try {
        await page.size(w, 900);
        for (const key of ["fh22_full", "pdspec_v3", "pdspec_v7", "emk_rows4", "pdcaps_epr"]) {
          await page.goto(srv.url + "/r/" + L[key].slice(L[key].indexOf("#")));   // after the first: a hash change, the old report still drawn
          const text = L[key].slice(L[key].indexOf("#") + 1);
          await page.until('(function(){var e=document.getElementById("r-report");return !!e&&!e.hidden&&e.innerHTML.length>0&&document.getElementById("r-text").value===' + JSON.stringify(text) + '})()', 6000, key);
          await sleep(200);
          assert.deepEqual(await page.eval(MEASURE), [], key + " at " + w);
          assert.equal(await page.eval('document.getElementById("r-text").value'), text, key + " share text");
        }
        await page.until('document.querySelectorAll("[data-item]").length >= 3', 4000, "the history list");
        assert.deepEqual(await page.eval(MEASURE), [], "history at " + w);
        if (w === 1280) {
          await page.goto(srv.url + "/k2.html");
          await page.until('typeof K2History !== "undefined"', 6000, "the dashboard");
          const n = await page.eval("new K2History.Store().list().then(function (a) { return a.length; })");
          assert.ok(n >= 4, "the dashboard sees " + n + " saved readings");
        }
      } finally { await page.close(); }
    }
  } finally { await srv.close(); }
});

// The wide layout between a phone and a full window (700 to 1023 px): the offers, ranges, rule, transition, pass, step, compare
// and history column sets keep their text on screen and apart. The full-tier reports (a K2B text, the dashboard, /chargers/) are
// put into the page from the shared renderers over the fixtures.
test("report tables neither clip nor overlap between 700 and 1023 px", { skip, timeout: 120000 }, async () => {
  const require = (await import("node:module")).createRequire(import.meta.url);
  const R = require("../tools/web/k2report.js"), P = require("../tools/web/k2proto.js");
  const blob = (n) => P.decodePdSpecBlob(Uint8Array.from(readFileSync(path.join(root, "tests/fixtures/pdspec", n + ".hex"), "utf8").replace(/\s+/g, "").match(/../g), (h) => parseInt(h, 16)));
  const A = blob("psc3_fh22_140w");
  const full = { spec: R.specReportHtml(A, { tier: "full" }), compare: R.compareHtml(A, blob("psc2_gold"), {}) };
  for (const s of ["baseus-140w", "bench-100w"])
    full[s] = R.chargerHtml(JSON.parse(readFileSync(path.join(root, "tests/fixtures/chargers", s, "charger.json"), "utf8")), {});
  const srv = await serve(path.join(site, "out")), L = goldenLinks();
  try {
    for (const w of full ? [700, 860, 1023] : [700, 1023]) {
      const page = await launch({ width: w, height: 900 });
      try {
        await page.size(w, 900);
        for (const key of ["fh22_full", "pdspec_v7", "pdcaps_epr", "identity"]) {
          const text = L[key].slice(L[key].indexOf("#") + 1);
          await page.goto(srv.url + "/r/#" + text);
          await page.until('(function(){var e=document.getElementById("r-report");return !!e&&!e.hidden&&e.innerHTML.length>0&&document.getElementById("r-text").value===' + JSON.stringify(text) + '})()', 6000, key);
          await sleep(200);
          assert.deepEqual(await page.eval(MEASURE), [], key + " at " + w);
        }
        for (const [name, body] of Object.entries(full)) {
          await page.eval("(function(){var e=document.getElementById('r-report');e.innerHTML=" + JSON.stringify(body) + ";e.querySelectorAll('details').forEach(function(d){d.open=true})})()");
          assert.deepEqual(await page.eval(MEASURE), [], name + " at " + w);
        }
      } finally { await page.close(); }
    }
  } finally { await srv.close(); }
});

// A K2B text (the whole PD Spec blob, from the dashboard's Share) draws in full, and focusing a check keeps the full tier.
test("/r/ keeps a K2B text in full when a check is focused", { skip, timeout: 60000 }, async () => {
  const hex = readFileSync(path.join(root, "tests/fixtures/pdspec/psc2_gold.hex"), "utf8").replace(/\s+/g, "");
  const bytes = Uint8Array.from(hex.match(/../g).map((h) => parseInt(h, 16)));
  const R = (await import("node:module")).createRequire(import.meta.url)("../tools/web/k2report.js");
  const srv = await serve(path.join(site, "out")), page = await launch({ width: 1280, height: 900 });
  try {
    await page.goto(srv.url + "/r/#" + R.blobText(bytes));
    await page.until('(function(){var e=document.getElementById("r-report");return !!e&&!e.hidden&&/Transitions/.test(e.textContent)})()', 6000, "full tier");
    await page.eval('document.querySelector("#r-report [data-ck]").click()');
    await sleep(200);
    assert.match(await page.eval('document.getElementById("r-report").textContent'), /Transitions/, "still full after the click");
  } finally { await page.close(); await srv.close(); }
});

// A version 7 PD Spec link: the matrix at the top; a click on a cell (and Enter on a focused one) opens its check at that column, at
// 1280 and 420 px with no layout fault.
test("/r/ draws the PD Spec matrix and opens a cell", { skip, timeout: 90000 }, async () => {
  const srv = await serve(path.join(site, "out")), L = goldenLinks();
  try {
    for (const w of [1280, 420]) {
      const page = await launch({ width: w, height: 900 });
      try {
        await page.size(w, 900);
        await page.goto(srv.url + "/r/" + L.pdspec_v7.slice(L.pdspec_v7.indexOf("#")));
        await page.until('(function(){var e=document.getElementById("r-report");return !!e&&!e.hidden&&/Result matrix/.test(e.textContent)})()', 6000, "the matrix");
        assert.ok(await page.eval('document.querySelectorAll("#r-report [data-mx]").length') > 60);
        await page.eval('document.querySelector(\'#r-report [data-mx="fall_time:0"]\').click()');
        await page.until('!!document.querySelector("#r-report .r-mx-foc")', 3000, "the focused cell");
        const open = await page.eval('document.querySelector("#r-report .r-foc").textContent');
        assert.match(open, /PDO 1 Fixed/);
        assert.match(open, /Worst/);
        assert.match(open, /Limit/);
        assert.deepEqual(await page.eval(MEASURE), [], "matrix opened at " + w);
        await page.eval('(function(){var c=document.querySelector(\'#r-report [data-mx="accept_time:4"]\');c.focus();c.dispatchEvent(new KeyboardEvent("keydown",{key:"Enter",bubbles:true}));})()');
        await page.until('!!document.querySelector(\'#r-report .r-mx-foc[data-mx="accept_time:4"]\')', 3000, "Enter opens a cell");
        assert.match(await page.eval('document.querySelector("#r-report .r-foc").textContent'), /PDO 5 PPS/);
        // the compare of the v7 run and a v3 one (no matrix) from the history
        await page.goto(srv.url + "/r/" + L.pdspec_v3.slice(L.pdspec_v3.indexOf("#")));
        await page.until('document.querySelectorAll("#r-history [data-pick]").length >= 2', 6000, "two saved runs");
        for (const i of [0, 1]) await page.eval('document.querySelectorAll("#r-history [data-pick]")[' + i + '].click()');   // each click redraws the list
        await page.until('!!document.querySelector(\'#r-history [data-act="h-compare"]\')', 3000, "compare button");
        await page.eval('document.querySelector(\'#r-history [data-act="h-compare"]\').click()');
        await page.until('/Run A/i.test(document.getElementById("r-report").textContent)', 3000, "the compare");
        const cmp = await page.eval('document.getElementById("r-report").textContent');
        assert.match(cmp, /Result matrix|has no matrix/);
        assert.deepEqual(await page.eval(MEASURE), [], "compare at " + w);
      } finally { await page.close(); }
    }
  } finally { await srv.close(); }
});

// A history row's title stays on one line at both widths: "PD Spec, PD not heard" (a run whose charger's revision was not
// read) is the longest the page writes itself. A long name the user typed may still wrap.
test("/r/ history keeps the page's own run titles on one line", { skip, timeout: 60000 }, async () => {
  const srv = await serve(path.join(site, "out")), L = goldenLinks();
  try {
    for (const w of [1280, 1200, 1024, 420]) {
      const page = await launch({ width: w, height: 900 });
      try {
        await page.size(w, 900);
        await page.goto(srv.url + "/r/" + L.pdspec_v1.slice(L.pdspec_v1.indexOf("#")));
        await page.until('!!document.querySelector("#r-history button[data-open]")', 6000, "a saved run");
        const rows = await page.eval('[...document.querySelectorAll("#r-history button[data-open]")].map(function(b){return {bw:b.offsetWidth,bh:b.offsetHeight,fs:getComputedStyle(b).fontSize,ws:getComputedStyle(b).whiteSpace,t:b.textContent,lines:Math.round(b.offsetHeight/(parseFloat(getComputedStyle(b).fontSize)*1.25)),w:b.parentElement.clientWidth,cols:getComputedStyle(b.parentElement.parentElement).gridTemplateColumns}})');
        assert.ok(rows.some((r) => r.t === "PD Spec, PD not heard"), JSON.stringify(rows));
        assert.deepEqual(rows.filter((r) => r.lines > 1), [], "at " + w);
        assert.deepEqual(await page.eval(MEASURE), [], "history at " + w);
      } finally { await page.close(); }
    }
  } finally { await srv.close(); }
});

// A shared file that fails to load leaves the page saying so, never a blank page: k2proto.js removed from the staged site.
test("/r/ says the tables did not load when a shared file is missing", { skip, timeout: 60000 }, async () => {
  const out = path.join(site, "out"), broken = path.join(site, "broken");
  cpSync(out, broken, { recursive: true });
  rmSync(path.join(broken, "k2proto.js"));
  const srv = await serve(broken), L = goldenLinks();
  try {
    for (const w of [1280, 420]) {
      const page = await launch({ width: w, height: 900 });
      try {
        await page.goto(srv.url + "/r/" + L.fh22_full.slice(L.fh22_full.indexOf("#")));
        await page.until('(function(){var e=document.getElementById("r-load");return !!e&&!e.hidden&&getComputedStyle(e).visibility!=="hidden"&&e.offsetHeight>0})()', 6000, "the message at " + w);
        assert.match(await page.eval('document.getElementById("r-load").textContent'), /did not load/);
        assert.equal(await page.eval('document.getElementById("r-report").innerHTML.length'), 0, "no report drawn");
      } finally { await page.close(); }
    }
  } finally { await srv.close(); }
});

test("/r/ hides the load message once the files are in", { skip, timeout: 60000 }, async () => {
  const srv = await serve(path.join(site, "out")), L = goldenLinks(), page = await launch({ width: 1280, height: 900 });
  try {
    await page.goto(srv.url + "/r/" + L.fh22_full.slice(L.fh22_full.indexOf("#")));
    await page.until('!!document.getElementById("r-report").innerHTML.length', 6000, "the report");
    await sleep(2300);   // past the CSS delay that shows the message when no script runs at all
    assert.equal(await page.eval('document.getElementById("r-load").offsetHeight'), 0);
  } finally { await page.close(); await srv.close(); }
});
