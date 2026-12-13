// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The two-part link (docs/features/QR_SHARE.md "Two-part link"): a record past one code comes as two links. The page's reader
// (docs/site/r/card.js splitPart / joinParts, tools/web/k2report.js shareText) against the firmware's goldens
// (tests/fixtures/qrlink_parts.tsv, written by tests/test_qrshare_link.cpp) and what the Python twin decodes from them
// (tests/fixtures/qrlink_parts_decoded.json, tests/test_qrlink.py): both orders, mixed runs refused, one-code links unchanged.
// Then /r/ in headless Chrome as a phone camera uses it: each part opened in a tab of its own (skips without Chrome).
import { test, before, after } from "node:test";
import assert from "node:assert/strict";
import { readFileSync, mkdtempSync, rmSync, mkdirSync } from "node:fs";
import { spawnSync } from "node:child_process";
import { createRequire } from "node:module";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { findChrome, launch, sleep } from "./support/chrome.mjs";
import { serve } from "../tools/web/shoot_report.mjs";

const here = path.dirname(fileURLToPath(import.meta.url)), root = path.join(here, "..");
const require = createRequire(import.meta.url);
const K2Card = require("../docs/site/r/card.js");
globalThis.K2Card = K2Card;
const K2Records = require("../docs/site/r/records.js");
const K2Report = require("../tools/web/k2report.js");

const tsv = (name) => readFileSync(path.join(here, "fixtures", name), "utf8").split("\n").filter((l) => l && l[0] !== "#").map((l) => l.split("\t"));
const parts = Object.fromEntries(tsv("qrlink_parts.tsv").map(([name, packed, hex, p1, p2]) => [name, { packed: packed === "1", hex, parts: [p1, p2] }]));
const ones = tsv("qrlink.tsv").map((r) => r[3]);
const pinned = JSON.parse(readFileSync(path.join(here, "fixtures/qrlink_parts_decoded.json"), "utf8"));
const plain = (x) => JSON.parse(JSON.stringify(x));
const frag = (l) => l.slice(l.indexOf("#") + 1);
const hexOf = (b) => Buffer.from(b).toString("hex");

test("the goldens: two parts each, joined in either order to the record the firmware carried", () => {
  assert.deepEqual(Object.keys(parts), ["pdspec_wide", "pdspec_future"]);
  for (const [name, g] of Object.entries(parts)) {
    for (const order of [g.parts, [...g.parts].reverse()]) {
      const ps = order.map(K2Card.splitPart);
      assert.deepEqual(ps.map((p) => [p.index, p.count, p.kind]), order === g.parts ? [[1, 2, "pdspec"], [2, 2, "pdspec"]] : [[2, 2, "pdspec"], [1, 2, "pdspec"]], name);
      const t = K2Card.joinParts(ps);
      assert.match(t, g.packed ? /^1S\./ : /^1s\./, name);
      assert.equal(hexOf(K2Card.base64urlDecode(t.slice(3))), g.hex, name);
      const r = K2Records.read(t);
      assert.equal(r.kind, pinned[name].kind, name);
      assert.equal(Number(r.version), pinned[name].version, name);
      assert.deepEqual(plain(r.data), pinned[name].data, name + ": what tools/k2_qr.py reads");
    }
  }
});

test("parts of two runs, a part twice, a damaged part and a missing part are refused", () => {
  const w = parts.pdspec_wide.parts.map(K2Card.splitPart), f = parts.pdspec_future.parts.map(K2Card.splitPart);
  assert.throws(() => K2Card.joinParts([w[0], f[1]]), (e) => e.code === "part-mixed");
  assert.throws(() => K2Card.joinParts([f[0], f[0]]), (e) => e.code === "part-twice");
  assert.throws(() => K2Card.joinParts([f[0]]), (e) => e.code === "part-missing" && e.missing.join() === "2");
  const bad = { ...f[1], slice: Uint8Array.from(f[1].slice, (b, i) => (i ? b : b ^ 1)) };
  assert.throws(() => K2Card.joinParts([f[0], bad]), (e) => e.code === "part-mixed");
  // one part alone, read as a link, says what to do
  assert.throws(() => K2Card.splitLink(parts.pdspec_future.parts[0]), (e) => e.code === "part-missing" && /part 1 of 2/.test(e.message));
  assert.throws(() => K2Card.splitPart("1s32.AAAAAAAA"), /part 3 of 2/);
});

test("the share text of a part is its fragment, of a whole set the record's text; one-code links read as before", () => {
  const [p1, p2] = parts.pdspec_future.parts, w1 = parts.pdspec_wide.parts[0];
  assert.equal(K2Report.shareText(p1), frag(p1));
  assert.equal(K2Report.shareText(p2 + "\r\n" + frag(p1) + "\n"), K2Card.joinParts([p1, p2].map(K2Card.splitPart)));   // the dashboard's paste box too
  assert.equal(K2Report.readEntry(K2Report.shareText(p2 + "\n" + p1)).kind, "pdspec");
  assert.equal(K2Report.shareText(w1 + "\n" + p2), frag(w1) + "\n" + frag(p2));   // two runs: left for the page to refuse
  for (const l of ones) {
    assert.equal(K2Card.splitPart(l), null, l.slice(0, 60));
    assert.equal(K2Report.partText(frag(l)), null);
    assert.equal(K2Report.shareText(l), frag(l));
  }
});

// ---- the page, two tabs ------------------------------------------------------------------------------------------------------
const skip = findChrome() ? false : "no chrome";
let site = null;
before(() => {
  if (skip) return;
  mkdirSync(path.join(root, "runs"), { recursive: true });
  site = mkdtempSync(path.join(root, "runs", "site-parts-"));
  const r = spawnSync("make", ["-s", "site", "BUILD_DIR=" + path.join(site, "build"), "SITE_DIR=" + path.join(site, "out")], { cwd: root, encoding: "utf8" });
  assert.equal(r.status, 0, r.stdout + r.stderr);
});
after(() => { if (site) rmSync(site, { recursive: true, force: true }); });

const shots = process.env.K2_SHOTS || "";   // a directory: the screens of the flow as PNGs
const drawn = '(function(){var e=document.getElementById("r-report");return !!e&&!e.hidden&&e.innerHTML.length>0})()';
const waiting = '!document.getElementById("r-wait").hidden';

test("/r/: each part in its own tab, in either order; the first tab completes when the second part comes in", { skip, timeout: 180000 }, async () => {
  const srv = await serve(path.join(site, "out"));
  try {
    for (const [first, second] of [[0, 1], [1, 0]]) {
      const g = parts.pdspec_future, whole = K2Card.joinParts(g.parts.map(K2Card.splitPart));
      const a = await launch({ width: 420, height: 900, mobile: true });
      try {
        await a.goto(srv.url + "/r/" + g.parts[first].slice(g.parts[first].indexOf("#")));
        await a.until(waiting, 8000, "tab 1 waits for the other code");
        const say = await a.eval('document.getElementById("r-wait").textContent');
        assert.match(say, new RegExp("Part " + (first + 1) + " of 2"));
        assert.match(say, new RegExp("to show part " + (second + 1) + ", then scan it"));
        assert.equal(await a.eval('document.getElementById("r-report").hidden'), true);
        assert.equal(await a.eval('document.getElementById("r-problem").hidden'), true);
        if (shots && first === 0) await a.shot(path.join(shots, "r_part1_wait.png"));
        // nothing goes in the history for a lone part
        assert.equal(await a.eval("new K2History.Store().list().then(function (l) { return l.length; })"), 0);

        const b = await a.tab();   // the phone camera: a new tab, no opener, the same site
        try {
          await b.goto(srv.url + "/r/" + g.parts[second].slice(g.parts[second].indexOf("#")));
          await b.until(drawn, 8000, "tab 2 draws the whole run");
          assert.equal(await b.eval('document.getElementById("r-text").value'), whole);
          assert.equal(await b.eval("location.hash.slice(1)"), whole, "the address holds the whole record: a reload shows it");
          assert.equal(await b.eval('document.getElementById("r-wait").hidden'), true);
          assert.match(await b.eval("document.title"), /^PD Spec/);
          if (shots && first === 0) await b.shot(path.join(shots, "r_part2_done.png"));
          await a.until(drawn, 8000, "tab 1 completes from the stored part");
          assert.equal(await a.eval('document.getElementById("r-text").value'), whole);
          await b.until("new K2History.Store().list().then(function (l) { return l.length === 1 && l[0].kind === \"pdspec\"; })", 8000, "one history entry");
          assert.deepEqual(b.errors, []);
        } finally { await b.close(); }
        assert.deepEqual(a.errors, []);
      } finally { await a.close(); }
    }
  } finally { await srv.close(); }
});

test("/r/: a part of another run waits apart and never joins; two parts pasted together open at once", { skip, timeout: 120000 }, async () => {
  const srv = await serve(path.join(site, "out"));
  try {
    const a = await launch({ width: 1280, height: 900 });
    try {
      const w = parts.pdspec_wide.parts, f = parts.pdspec_future.parts;
      await a.goto(srv.url + "/r/" + w[0].slice(w[0].indexOf("#")));
      await a.until(waiting, 8000, "part 1 of the first run waits");
      const b = await a.tab();
      try {
        await b.goto(srv.url + "/r/" + f[1].slice(f[1].indexOf("#")));
        await b.until(waiting, 8000, "part 2 of another run waits too");
        await sleep(300);
        assert.equal(await a.eval(waiting), true, "the first tab is still waiting");
        assert.equal(await b.eval('document.getElementById("r-report").hidden'), true);
        // both kept apart, keyed by their own run
        const keys = await b.eval('Object.keys(localStorage).filter(function (k) { return k.indexOf("k2-parts:") === 0; }).length');
        assert.equal(keys, 2);
        // the paste box takes both links of one run, one per line
        await b.eval(`(function(){document.getElementById("r-paste").value=${JSON.stringify(f[1] + "\n" + f[0])};document.getElementById("r-show").click();})()`);
        await b.until(drawn, 8000, "the pasted pair draws");
        assert.equal(await b.eval('document.getElementById("r-text").value'), K2Card.joinParts(f.map(K2Card.splitPart)));
        // a pasted pair of two runs is refused in words
        await b.eval(`(function(){document.getElementById("r-paste").value=${JSON.stringify(w[0] + "\n" + f[1])};document.getElementById("r-show").click();})()`);
        await b.until('!document.getElementById("r-problem").hidden', 8000, "the mixed pair is refused");
        assert.match(await b.eval('document.getElementById("r-problem").textContent'), /two different runs/);
        assert.deepEqual(b.errors, []);
      } finally { await b.close(); }
    } finally { await a.close(); }
  } finally { await srv.close(); }
});
