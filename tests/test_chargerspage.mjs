// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The chargers page (/chargers/): K2Report's index and charger renderers over tests/fixtures/chargers (files as
// tools/charger_export.py writes them; bench-100w carries the firmware version and the cable seen, desk-65w predates them),
// make site staging them through tools/charger_index.py, and in headless Chrome the index and a charger page at 1280 and 420 px
// with no layout fault. The Chrome part skips without Chrome.
import { test, before, after } from "node:test";
import assert from "node:assert/strict";
import { readFileSync, existsSync, mkdtempSync, rmSync, mkdirSync } from "node:fs";
import { spawnSync } from "node:child_process";
import { createRequire } from "node:module";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { findChrome, launch, sleep } from "./support/chrome.mjs";
import { MEASURE } from "./support/measure.mjs";
import { serve } from "../tools/web/shoot_report.mjs";

const root = path.join(path.dirname(fileURLToPath(import.meta.url)), "..");
const require = createRequire(import.meta.url);
const R = require("../tools/web/k2report.js");
const fx = path.join(root, "tests/fixtures/chargers");
const load = (s) => JSON.parse(readFileSync(path.join(fx, s, "card.json"), "utf8"));
const text = (h) => h.replace(/<[^>]+>/g, " ").replace(/\s+/g, " ");

test("an index row is read from the file alone", () => {
  const r = R.chargerRow(load("bench-100w"));
  assert.equal(r.name, "Bench 100W");
  assert.equal(r.fw, "1.4.2-3-abcd1234");
  assert.equal(r.exported, "2026-12-08");
  assert.deepEqual(r.test, R.groupTally(load("bench-100w").card));
  assert.deepEqual(r.spec, load("bench-100w").pdspec.tally);
  assert.equal(R.chargerRow(load("desk-65w")).fw, load("desk-65w").card.fw, "an old card shows its build hash");
});

test("the index lists every charger with a link to its page, and says when there is none", () => {
  const list = [{ slug: "bench-100w", file: load("bench-100w") }, { slug: "desk-65w", file: load("desk-65w") }, { slug: "gone", file: null }];
  for (const n of [false, true]) {
    const h = R.chargersHtml(list, { narrow: n });
    assert.match(h, /href="\?c=bench-100w"/);
    assert.match(h, /href="\?c=desk-65w"/);
    assert.match(text(h), /3 chargers/);
    assert.match(text(h), /did not load/);
  }
  assert.match(text(R.chargersHtml([])), /No charger has been exported yet/);
});

test("a charger page has the offers, the charger test and the PD Spec run, each with its firmware and cable", () => {
  for (const n of [false, true]) {
    const t = text(R.chargerHtml(load("bench-100w"), { narrow: n, raw: "bench-100w/card.json" }));
    for (const w of ["Offers", "Charger test", "PD Spec", "Steps", "Caps rules", "1.4.2-3-abcd1234",
                     "e-marker, 50V 5A, EPR", "Cable id 2B1D:1512, USB 3.2 Gen2", "spoof, Xiaomi, 50V 5A, EPR", "raw JSON"])
      assert.ok(t.includes(w), w + (n ? " (narrow)" : ""));
    assert.doesNotMatch(t, /undefined|NaN/);
  }
  const old = text(R.chargerHtml(load("desk-65w"), {}));
  assert.match(old, /Firmware unknown Cable seen unknown/, "a PD Spec run without the facts says unknown");
  const f = load("desk-65w");
  f.pdspec = null;
  assert.match(text(R.chargerHtml(f, {})), /No PD Spec run was exported/);
});

test("every value from the file is escaped", () => {
  const f = load("bench-100w");
  f.card.name = "<img src=x onerror=alert(1)>";
  f.card.fw = "1.0<b>";
  f.card.cable_seen.speed = "<script>";
  f.exported = "<i>";
  const h = R.chargerHtml(f, { raw: "x/card.json" }) + R.chargersHtml([{ slug: "a", file: f }]);
  assert.doesNotMatch(h, /<img|<script|1\.0<b>|<i>/);
  assert.match(h, /1\.0&lt;b&gt;/);
});

let site = null;
before(() => {
  mkdirSync(path.join(root, "runs"), { recursive: true });
  site = mkdtempSync(path.join(root, "runs", "chargers-test-"));
  const r = spawnSync("make", ["-s", "site", "BUILD_DIR=" + path.join(site, "build"), "SITE_DIR=" + path.join(site, "out"), "CHARGER_DATA=" + fx],
                      { cwd: root, encoding: "utf8" });
  assert.equal(r.status, 0, r.stdout + r.stderr);
});
after(() => { if (site) rmSync(site, { recursive: true, force: true }); });

test("make site stages the page, its scripts and every charger with the slug list", () => {
  const out = path.join(site, "out"), page = readFileSync(path.join(out, "chargers/index.html"), "utf8");
  for (const m of page.matchAll(/(?:src|href)="([^"#:]+)"/g)) assert.ok(existsSync(path.join(out, "chargers", m[1])), m[1] + " is not staged");
  assert.deepEqual(JSON.parse(readFileSync(path.join(out, "chargers/index.json"), "utf8")), { chargers: ["bench-100w", "desk-65w"] });
  assert.deepEqual(JSON.parse(readFileSync(path.join(out, "chargers/desk-65w/card.json"), "utf8")), load("desk-65w"));
  assert.match(page, /connect-src 'self'/, "the page fetches its JSON");
});

const skip = findChrome() ? false : "no chrome";
test("/chargers/ draws the index and a charger page without layout faults", { skip, timeout: 120000 }, async () => {
  const srv = await serve(path.join(site, "out"));
  const ready = 'document.getElementById("c-report").innerHTML.length > 0';
  try {
    for (const w of [1280, 420]) {
      const page = await launch({ width: w, height: 900 });
      try {
        await page.size(w, 900);
        await page.goto(srv.url + "/chargers/");
        await page.until('document.querySelectorAll("#c-report a.r-lnk").length === 2', 8000, "the index at " + w);
        await sleep(150);
        assert.deepEqual(await page.eval(MEASURE), [], "index at " + w);
        await page.eval('document.querySelector("#c-report a.r-lnk").click()');
        await page.until(ready + ' && /PD Spec/.test(document.getElementById("c-report").textContent)', 8000, "bench-100w at " + w);
        await sleep(150);
        assert.equal(await page.eval("document.getElementById('c-name').textContent"), "Bench 100W");
        assert.deepEqual(await page.eval(MEASURE), [], "bench-100w at " + w);
        await page.goto(srv.url + "/chargers/?c=../r");
        await page.until('!document.getElementById("c-problem").hidden', 4000, "a bad slug");
        await page.goto(srv.url + "/chargers/?c=nope");
        await page.until('!document.getElementById("c-problem").hidden', 4000, "an unknown slug");
      } finally { await page.close(); }
    }
  } finally { await srv.close(); }
});
