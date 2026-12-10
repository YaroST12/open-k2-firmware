// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The dashboard's Charger library page (tools/web/k2.html #c-cards, tools/web/k2dash.js) in headless Chrome against the fake K2
// (tests/support/fakepages.js + fakedash.js): a PD charger's card with its saved PD Spec run, the legacy group, and no repaint while
// nothing on the K2 changes (user 2026-12-10: the library visibly refreshed every few seconds). Skips without Chrome.
import { test, before, after } from "node:test";
import assert from "node:assert/strict";
import { readFileSync, mkdirSync } from "node:fs";
import { createRequire } from "node:module";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { findChrome, launch, startServer, sleep } from "./support/chrome.mjs";

const here = path.dirname(fileURLToPath(import.meta.url));
const require = createRequire(import.meta.url);
globalThis.K2Card = require("../docs/site/r/card.js");
const steps = JSON.parse(readFileSync(path.join(here, "fixtures/card_steps_golden.json"), "utf8"));
const links = Object.fromEntries(readFileSync(path.join(here, "fixtures/qrlink.tsv"), "utf8").split("\n").filter((l) => l && l[0] !== "#").map((l) => l.split("\t")).map((r) => [r[0], r[3]]));
const tc = JSON.parse(readFileSync(path.join(here, "fixtures/transcap_golden.json"), "utf8"));
const hexOf = (b) => Buffer.from(b).toString("hex");
function fixture() {
  const t = links.fh22_full.slice(links.fh22_full.indexOf("#") + 1), rec = K2Card.splitLink(t).record, card = K2Card.decodeRecord(rec);
  return { cardName: "FH22 100W", payload: hexOf(rec.subarray(4, 4 + rec[2])), fp: card.fp, pdos: [0x0A01912C, 0x0002D12C, 0x0004B12C, 0x000641F4, 0xC1A42164],
           steps: steps.cases[0].blob_hex, blob: readFileSync(path.join(here, "fixtures/pdspec/psc2_gold.hex"), "utf8").replace(/\s+/g, ""), stream: tc.streams[0].hex };
}
const skip = findChrome() ? false : "no chrome";
const D = require("../tools/web/k2dash.js");

// ---- node ------------------------------------------------------------------------------------------------------------------------
test("the source list of a real Deep card (Baseus 140W export): offered, reached, the sweep error of each range", () => {
  const e = JSON.parse(readFileSync(path.join(here, "fixtures/chargers/baseus-140w/charger.json"), "utf8")).lists[0];
  const rows = D.sourceRows(null, e.steps, e.card);   // no list kept: the words the steps asked
  assert.deepEqual(rows.map((r) => [r.pos, r.type, r.offered, r.reached, r.err, r.verdict]), [
    [1, "Fixed", "5V 3A", "5.00V", "", "pass"], [2, "Fixed", "9V 3A", "8.99V", "", "pass"], [3, "Fixed", "15V 3A", "14.98V", "", "pass"],
    [4, "Fixed", "20V 5A", "19.96V", "", "pass"], [5, "PPS", "5V-11V 5A", "10.99V", "-10 .. +2 mV", "pass"], [6, "PPS", "5V-21V 5A", "20.96V", "-36 .. +4 mV", "pass"],
    [8, "EPR fixed", "28V 5A", "27.93V", "", "pass"], [9, "EPR AVS", "15V-28V 5A", "27.95V", "-57 .. -12 mV", "pass"]]);
});

test("wire: the change check reads the numbers, one chunk per card and the PD Spec save; op 4 refused by an older K2 is null, Busy throws", async () => {
  function RemoteError(status) { this.name = "RemoteError"; this.status = status; this.message = "refused " + status; }
  const sent = [];
  function K2Remote(answer) { this.link = { call: async (cmd, req) => { sent.push([cmd, ...req]); return answer(cmd, req); } }; }
  K2Remote.prototype.pdSpecStatus = async function () { return { state: "finished", save: "saved", seen: 1, score: 26, blob_len: 900 }; };
  D.install({ K2Remote, CMD: { CARDS: 0x62, PD_SPEC: 0x0B, TRANS_CAP: 0x71 } });
  const cards = new K2Remote((cmd, req) => ({ payload: req[0] === 0 ? Uint8Array.of(0, 2, 2, 7, 0, 3, 0) : Uint8Array.of(0, req[3], 0xAB, req[1]) }));
  assert.deepEqual(await cards.cardsSig(), { cards: "0000ab07,0000ab03", spec: "saved.1.26.900" });
  assert.deepEqual(sent.map((s) => s.slice(0, 5)), [[0x62, 0], [0x62, 1, 7, 0, 0], [0x62, 1, 3, 0, 0]], "one chunk per card");
  K2Remote.prototype.pdSpecStatus = async function () { return { state: "running", save: "none", seen: 0, score: 0, blob_len: 0 }; };
  assert.equal((await cards.cardsSig()).spec, null, "a run in progress is no news");
  const blob = [1, 2, 3, 4, 5];
  const spec = new K2Remote((cmd, req) => { const off = req[3] | (req[4] << 8), part = blob.slice(off, off + 2); return { payload: Uint8Array.of(0, 0, blob.length, 0, part.length, ...part) }; });
  assert.deepEqual([...await spec.cardSpecBlob(7)], blob);
  assert.deepEqual(sent.slice(-1)[0].slice(0, 4), [0x0B, 4, 7, 0], "PD_SPEC op 4 names the card");
  for (const st of [1, 2, 3]) assert.equal(await new K2Remote(() => { throw new RemoteError(st); }).cardSpecBlob(7), null, "older firmware " + st);
  await assert.rejects(() => new K2Remote(() => { throw new RemoteError(4); }).cardSpecBlob(7), (e) => e.status === 4, "Busy is an error to retry");
});

const shots = process.env.K2_SHOTS || "";

let srv;
before(async () => { if (!skip) srv = await startServer(); });
after(async () => { if (srv) await srv.close(); });

async function open(width, height) {
  const page = await launch({ width, height, mobile: width < 700 });
  await page.goto(srv.url + "#home");
  await page.until('window.__fake && document.querySelectorAll("#rail a").length > 8', 10000, "the rail");
  await page.until('document.getElementById("status").textContent !== "not connected"', 10000, "the fake link");
  await page.eval("window.__dashFixture = " + JSON.stringify(fixture()) + ";" + readFileSync(path.join(here, "support/fakedash.js"), "utf8"));
  // a second, legacy-only card (no PD list) beside the PD charger, and K2-like read times: a list read is slow (every chunk of every card)
  await page.eval(`(function () {
    var R = K2Proto.K2Remote.prototype, F = window.__fake, list = R.cardsList;
    F.cards.push({ no: 3, name: "", pass: 2, fail: 0, skip: 0, vid: 0, pid: 0, pdos: 0, runs: 11, state: "done", groups: ["QC2", "QC3", "AFC"] });
    F.listReads = 0; F.cardReads = 0; F.listDelay = 400;
    R.cardsList = function () { F.listReads++; return new Promise(function (r) { setTimeout(r, F.listDelay); }).then(function () { return list.call(this); }.bind(this)); };
    var pay = R.cardPayload;
    var spec = R.cardSpecBlob, sig = R.cardsSig;
    F.specReads = 0;
    R.cardSpecBlob = function (no) {   // a firmware without PD_SPEC op 4; F.blob2: a newer run saved with the card
      F.specReads++;
      if (F.noOp4) return Promise.resolve(null);
      return F.blob2 && no === 7 ? Promise.resolve(Uint8Array.from(F.blob2.match(/../g).map(function (h) { return parseInt(h, 16); }))) : spec.call(this, no);
    };
    R.cardsSig = function () { return sig.call(this).then(function (s) { s.spec = F.specSig === undefined ? null : F.specSig; return s; }); };
    R.cardPayload = function (no) { F.cardReads++; if (F.cardFail) return Promise.reject(new K2Proto.RemoteError(K2Proto.STATUS.BUSY, K2Proto.CMD.CARDS)); return pay.call(this, no); };
  })()`);
  await page.eval("document.getElementById('connect').click(); document.getElementById('connect').click()");
  await sleep(1500);
  return page;
}
// Every change under the library section from now on (nodes, text, attributes: a busy bar or a dimmed list is a change too).
const WATCH = `(function () {
  window.__mut = [];
  var box = document.getElementById("c-cards");
  new MutationObserver(function (ms) { ms.forEach(function (m) { window.__mut.push(m.type + " " + (m.target.id || m.target.className || m.target.nodeName) + (m.attributeName ? " @" + m.attributeName : "")); }); })
    .observe(box, { subtree: true, childList: true, characterData: true, attributes: true });
  return 1;
})()`;
async function pickCard(page, no) {
  await page.eval("location.hash = '#cards'");
  await page.until(`!!document.querySelector('#cards [data-id="${no}"]')`, 8000, "card " + no + " in the list");
  await page.eval(`document.querySelector('#cards [data-id="${no}"]').click()`);
}

test("idle library: no DOM change in the library while nothing on the K2 changes", { skip, timeout: 90000 }, async () => {
  const page = await open(1280, 1400);
  try {
    await pickCard(page, 7);
    await page.until("/FH22/.test(document.getElementById('c-cards').textContent) && document.getElementById('rd-card').textContent.length > 200", 10000, "the card");
    await sleep(2500);   // the first reads settle
    const reads = await page.eval("__fake.cardReads");
    await page.eval(WATCH);
    await sleep(12000);   // longer than every library poll (10 s) and the old 5 s retry
    assert.deepEqual(await page.eval("__mut.slice(0, 8)"), [], "the library DOM stayed as it was");
    assert.equal(await page.eval("__fake.cardReads"), reads, "the card was not read again");
  } finally { await page.close(); }
});

test("a failed card read shows the error and a Retry button; it never loops", { skip, timeout: 90000 }, async () => {
  const page = await open(1280, 1400);
  try {
    await page.eval("__fake.cardFail = true");
    await pickCard(page, 7);
    await page.until("/could not be read/i.test(document.getElementById('c-cards').textContent)", 10000, "the error");
    const reads = await page.eval("__fake.cardReads");
    await page.eval(WATCH);
    await sleep(12000);
    assert.deepEqual(await page.eval("__mut.slice(0, 8)"), [], "no retry loop");
    assert.equal(await page.eval("__fake.cardReads"), reads, "not read again on its own");
    await page.until("!!document.querySelector('#c-cards [data-act=\"lb-retry\"]')", 2000, "the Retry button");
    await page.eval("__fake.cardFail = false; document.querySelector('#c-cards [data-act=\"lb-retry\"]').click()");
    await page.until("/FH22/.test(document.getElementById('rd-card').textContent) && !/could not be read/i.test(document.getElementById('c-cards').textContent)", 10000, "read on Retry");
  } finally { await page.close(); }
});

for (const width of [1280, 420]) {
  test("a PD charger's card with its saved PD Spec run, the legacy group, at " + width + " px", { skip, timeout: 90000 }, async () => {
    const page = await open(width, 2600);
    try {
      await pickCard(page, 7);
      await page.until("/penalty, 0 is ideal/.test(document.getElementById('rd-card').textContent)", 10000, "the PD Spec summary");
      const t = (id) => page.eval("document.getElementById('" + id + "').textContent");
      const list = await t("cards");
      assert.match(list, /PD chargers/);
      assert.match(list, /FH22 100W/);
      assert.match(list, /100W · 7 PDOs · PPS · 2 runs/);
      assert.match(list, /Test 1 fail/);
      assert.match(list, /Spec 26 · 6 fail/);
      assert.match(list, /Legacy only, no PD list \(1\)/);
      assert.match(list, /#3 QC2, QC3, AFC/);
      assert.match(await t("rc-count"), /2 cards · 1 PD · 1 legacy only/);
      assert.match(await t("lb-status"), /Up to date · changes when the K2 saves a run/);
      const head = await t("lb-head");
      assert.match(head, /FH22 100W/); assert.match(head, /Card 7 · VID 0x2B1D/); assert.match(head, /list /);
      assert.equal(await page.eval("['cdrename', 'cdsave', 'cdpublish'].every(function (a) { return !!document.querySelector('#lb-head .k-act[data-act=' + a + ']'); })"), true, "Rename, Save file, Publish");
      assert.equal(await page.eval("!!document.querySelector('#lb-foot .k-act[data-act=cddel]')"), true, "Delete set apart");
      const card = await t("rd-card");
      assert.match(card, /Charger test results/);
      assert.match(card, /26penalty, 0 is ideal · 15 pass · 6 fail · 15 skip/);
      assert.match(card, /Claims R3\.1 \(EPR\): meets R3\.1/);
      assert.equal(await page.eval("document.querySelectorAll('#rd-card .lb-fails li').length"), 6, "the failed checks");
      assert.match(card, /Source list/);
      const cols = await page.eval("document.querySelector('#rd-card .lb-srcw') ? 6 : 4");   // the card box's width picks the table
      assert.equal(await page.eval("document.querySelectorAll('#rd-card .lb-srcw > .r-td, #rd-card .lb-srcn > .r-td').length"), 5 * cols, "one row per PDO");
      assert.match(card, /Runs on this card/);
      assert.ok(await page.eval("!!document.querySelector('#rd-card .k-rg, #rd-card [class*=k-rg]')"), "the shared result grid");
      await page.eval("document.querySelector('#rd-card [data-lb-open=spec]').click()");
      assert.equal(await page.eval("document.getElementById('lb-specfull').open"), true, "the link opens the full PD Spec report");
      await page.eval("document.getElementById('lb-specfull').open = false; window.scrollTo(0, 0)");
      await sleep(300);
      const { MEASURE } = await import("./support/measure.mjs");
      assert.deepEqual(await page.eval(MEASURE), [], "layout at " + width);
      if (shots) { mkdirSync(shots, { recursive: true }); await page.shot(path.join(shots, "library-" + width + ".png")); }
      // the legacy card: its results, no PD Spec part to read
      await page.eval("document.querySelector('#cards details.lb-legacy').open = true");
      await pickCard(page, 3);
      await page.until("/Card 3/.test(document.getElementById('lb-head').textContent)", 5000, "the legacy card head");
      if (shots) await page.shot(path.join(shots, "library-legacy-" + width + ".png"));
    } finally { await page.close(); }
  });
}

test("a run saved on the K2: the list and that card are read once more; a K2 without op 4 says No PD Spec run", { skip, timeout: 90000 }, async () => {
  const page = await open(1280, 1400);
  try {
    await pickCard(page, 7);
    await page.until("/penalty, 0 is ideal/.test(document.getElementById('rd-card').textContent)", 10000, "the PD Spec summary");
    await sleep(1000);
    const before = await page.eval("({ list: __fake.listReads, card: __fake.cardReads })");
    await page.eval("__fake.noOp4 = true; __fake.cards[0].runs = 3");
    await page.until("/3 runs/.test(document.getElementById('cards').textContent)", 15000, "the new run count");
    await page.until("/No PD Spec run/.test(document.getElementById('cards').textContent)", 5000, "the op 4 refusal");
    await page.until("/this firmware does not keep one/.test(document.getElementById('rd-card').textContent)", 5000, "the card says why");
    const after = await page.eval("({ list: __fake.listReads, card: __fake.cardReads })");
    assert.deepEqual(after, { list: before.list + 1, card: before.card + 1 }, "one list read, one card read");
  } finally { await page.close(); }
});

test("a PD Spec run saved to a card without a new charger test: the chips read again, the card itself is not", { skip, timeout: 90000 }, async () => {
  const page = await open(1280, 1400);
  try {
    await pickCard(page, 7);
    await page.until("/Spec 26 · 6 fail/.test(document.getElementById('cards').textContent)", 10000, "the first run's chip");
    await sleep(1500);
    const reads = await page.eval("__fake.cardReads");
    const blob2 = readFileSync(path.join(here, "fixtures/pdspec/psc3_fh22_140w.hex"), "utf8").replace(/\s+/g, "");
    await page.eval("__fake.blob2 = " + JSON.stringify(blob2) + "; __fake.specSig = 'saved.1.40.1200'");   // no run finished at load: null, now one
    await page.until("!/Spec 26 · 6 fail/.test(document.getElementById('cards').textContent) && /Spec /.test(document.getElementById('cards').textContent)", 15000, "the new run's chip");
    assert.equal(await page.eval("__fake.cardReads"), reads, "the card payload is not read again");
  } finally { await page.close(); }
});
