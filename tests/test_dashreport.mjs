// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The dashboard's report views (tools/web/k2dash.js): the capture status gate and the read race in node, then in headless Chrome
// against the fake K2 plus tests/support/fakedash.js: the selected card's full report (steps, PDO list), the PD Spec report, the
// offers table and Saved results (open, compare, paste) draw at 1280 and 420 px with no layout fault, every K2 read lands in the
// browser history under its fingerprint, and Saved results opens without a K2. K2_SHOTS=<dir> also writes the screenshots.
import { test, before, after } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { createRequire } from "node:module";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { findChrome, launch, startServer, sleep } from "./support/chrome.mjs";
import { MEASURE } from "./support/measure.mjs";

const here = path.dirname(fileURLToPath(import.meta.url)), root = path.join(here, "..");
const require = createRequire(import.meta.url);
globalThis.K2Kit = require("../tools/web/k2kit.js");
globalThis.K2Card = require("../docs/site/r/card.js");
const D = require("../tools/web/k2dash.js");
const T = require("../tools/web/transcap.js");
const tc = JSON.parse(readFileSync(path.join(here, "fixtures/transcap_golden.json"), "utf8"));
const steps = JSON.parse(readFileSync(path.join(here, "fixtures/card_steps_golden.json"), "utf8"));
const hexOf = (b) => Buffer.from(b).toString("hex");
const bytes = (h) => Uint8Array.from(Buffer.from(h, "hex"));

test("capture status: 26 bytes have no step tag, 38 bytes carry run, step, seq, PDO, mV and the owner flags", () => {
  const old = new Uint8Array(26); old[0] = 3;
  assert.equal(D.tcStatusOf(old).tag, undefined);
  const p = new Uint8Array(38); p[0] = 3;
  p.set([0x78, 0x56, 0x34, 0x12], 26); p.set([5, 0], 30); p.set([9, 0], 32); p[34] = 2; p.set([0x28, 0x23], 35); p[37] = 1 | 4;
  assert.deepEqual(D.tcStatusOf(p).tag, { run_id: 0x12345678, step: 5, seq: 9, pos: 2, mv: 9000, owner: "charger", hold: true, kept: false });
});

test("card reads: a refusal is absent, a timeout or the bootloader throws on (never a silent null)", async () => {
  class RemoteError extends Error { constructor() { super("refused"); this.name = "RemoteError"; } }
  class RemoteTimeout extends Error { constructor() { super("timed out"); this.name = "RemoteTimeout"; } }
  function K2Remote(answer) { this.link = { call: async (cmd, req) => answer(req) }; }
  D.install({ K2Remote, CMD: { CARDS: 0x40, TRANS_CAP: 0x71 } });
  const refusing = new K2Remote(() => ({ payload: Uint8Array.of(3) }));
  assert.equal(await refusing.cardTag(1), null);
  assert.equal(await refusing.cardDeep(1), null);
  assert.equal(await refusing.cardNosAll(), null);
  assert.equal(await new K2Remote(() => { throw new RemoteError(); }).cardTag(1), null);
  for (const E of [RemoteTimeout, class BootloaderDetected extends Error {}]) {
    const silent = new K2Remote(() => { throw new E("x"); });
    await assert.rejects(silent.cardTag(1), E);
    await assert.rejects(silent.cardDeep(1), E);
    await assert.rejects(silent.cardNosAll(), E);
  }
});

function fakeK2(o) {
  let seq = o.seq, reads = 0;
  return {
    tcStatus: async () => ({ state: "frozen", tag: o.tag === false ? undefined : { run_id: 77, step: 0, seq: reads && o.moveDuringRead ? seq + 1 : seq, pos: 1, mv: 5000, owner: "charger" } }),
    tcRead: async () => { reads++; return bytes(tc.streams[0].hex); },
    tcList: async () => [],
  };
}
test("step curves: one per new capture of this run; dropped when the capture moved during the read; PPS walks get none", async () => {
  const S = D.state, meta = { run_id: 77, state: "holding" };
  S.ctRun = 0;
  await D.ctTick(fakeK2({ seq: 4 }), meta, [{ result: "pass", target_mv: 5000, measured_mv: 5010 }]);
  assert.equal(S.curves.length, 1);
  assert.ok(S.curves[0].cap.samples.length > 10 && S.curves[0].cap.samples.length <= 480);
  await D.ctTick(fakeK2({ seq: 4 }), meta, []);
  assert.equal(S.curves.length, 1, "the same capture is read once");
  await D.ctTick(fakeK2({ seq: 5, moveDuringRead: true }), meta, []);
  assert.equal(S.curves.length, 1, "a capture the next arm overwrote mid-read is dropped");
  await D.ctTick(fakeK2({ seq: 6 }), meta, [{ continuous: true }]);
  assert.equal(S.curves.length, 1, "no curve for a PPS walk");
  await D.ctTick(fakeK2({ seq: 7, tag: false }), { run_id: 78, state: "holding" }, []);
  assert.equal(S.tcTag, false, "older firmware: no tag, the page shows a hint");
});

function specK2(t, o = {}) {
  let reads = 0;
  return {
    tcStatus: async () => ({ state: o.state || "frozen", tag: { run_id: 5, pos: 2, mv: 9000, owner: "pdspec", hold: false, ...t, seq: reads && o.moveDuringRead ? t.seq + 1 : t.seq } }),
    tcRead: async () => { reads++; return bytes(tc.streams[0].hex); },
  };
}
test("PD Spec curves: every transition, a pass only at its hold, one read per capture, a new run starts over", async () => {
  const S = D.state;
  await D.specTick(specK2({ step: 1, seq: 10 }));
  assert.deepEqual(Object.keys(S.sp.tr), ["1"]);
  assert.ok(S.sp.tr[1].cap.samples.length > 10);
  await D.specTick(specK2({ step: 1, seq: 10 }));
  await D.specTick(specK2({ step: 0x8000, seq: 11 }));
  assert.deepEqual(Object.keys(S.sp.pass), [], "a walk step of a pass: no curve");
  await D.specTick(specK2({ step: 0x8000 | 2, seq: 12, hold: true }));
  assert.deepEqual(Object.keys(S.sp.pass), ["2"], "the frozen hold capture");
  await D.specTick(specK2({ step: 3, seq: 13 }, { moveDuringRead: true }));
  assert.equal(S.sp.tr[3], undefined, "overwritten mid-read: dropped");
  await D.specTick(specK2({ step: 3, seq: 14, owner: "charger" }));
  assert.equal(S.sp.tr[3], undefined, "a charger-test capture is not PD Spec's");
  const cs = D.specCurves({ transitions: [{ from: 1, to: 2 }, { from: 2, to: 3 }], passes: [{}, {}, { pos: 4, kind: "pps", step: "5V" }] }, false);
  assert.deepEqual(cs.map((c) => c.title), ["PDO 2 to 3", "APDO 4 PPS 5V"]);
  assert.match(cs[0].html, /<svg/);
  await D.specTick(specK2({ step: 0, seq: 1, run_id: 6 }));
  assert.deepEqual(Object.keys(S.sp.tr), ["0"], "a new run clears the old curves");
  assert.deepEqual(Object.keys(S.sp.pass), []);
});
test("rows are looked up when painting; the failed steps' captures the K2 kept are read on any firmware once the run is over", async () => {
  const S = D.state;
  await D.ctTick(fakeK2({ seq: 1 }), { run_id: 77, state: "holding" }, []);
  assert.equal(S.curves.length, 1, "a capture whose row is not read yet is still kept");
  assert.equal(S.curves[0].row, undefined, "the row is not stored with it");
  const old = { tcStatus: async () => ({ state: "off" }), tcList: async () => [{ seq: 5, run_id: 91, step: 3, reason: "no-psrdy" }, { seq: 6, run_id: 12, step: 1, reason: "other" }],
                tcRead: async (seq) => { assert.equal(seq, 5); return bytes(tc.streams[0].hex); } };
  await D.ctTick(old, { run_id: 91, state: "done" }, []);
  assert.equal(S.tcTag, false);
  assert.equal(S.stored.length, 1, "only this run's kept capture");
  assert.equal(S.stored[0].step, 3);
});

// The wire reads K2Dash.install adds, against a scripted link: the request bytes of tools/k2_remote.py and loops that end.
test("wire: card payload, tag, Deep block, capture status, stream and the raw PD Spec blob", async () => {
  function Remote(link) { this.link = link; }
  D.install({ K2Remote: Remote, CMD: { CARDS: 0x62, TRANS_CAP: 0x71, PD_SPEC: 0x5A } });
  const sent = [];
  const script = (fn) => new Remote({ call: async (cmd, req) => { sent.push([cmd, Array.from(req)]); return { payload: Uint8Array.from(fn(cmd, Array.from(req))) }; } });
  let k2 = script((cmd, r) => r[0] === 1 ? [0, r[3]].concat(Array(r[3] < 5 ? 48 : 10).fill(r[3])) : [3]);
  const pay = await k2.cardPayload(0x0102);
  assert.equal(pay.length, 250);
  assert.deepEqual(sent.map((s) => s[1]), [0, 1, 2, 3, 4, 5].map((k) => [1, 2, 1, k]));
  assert.equal(await k2.cardDeep(0x0102), null, "older firmware refuses op 7");
  const tag = [0, 1, 2, 0, 0x3C, 0x1F, 0x8A, 0x6B, 3, 0, 0, 0, 100, 0, 0x2C, 0x91, 0x01, 0x00, 0x2C, 0xD1, 0x02, 0x00];
  k2 = script(() => tag);
  assert.deepEqual(await k2.cardTag(7), { cls: "5A", n: 2, fp: "6B8A1F3C", sid: 3, w: 100, pdos: [0x0001912C, 0x0002D12C] });
  // a whole EPR list (the Baseus 140W: 6 SPR words, the empty slot 7, EPR 8-9) reads all 9; more than 11 words never
  const epr = [176263468, 184620, 307500, 410100, 3369874020, 3382981220, 0, 0x0008C1F4, 0xD230968C];
  const words = (ws) => [0, 1, ws.length, 0, 0xB9, 0x3C, 0xB7, 0xF9, 0, 0, 0, 0, 140, 0].concat(ws.flatMap((w) => [w & 255, (w >>> 8) & 255, (w >>> 16) & 255, w >>> 24]));
  k2 = script(() => words(epr));
  assert.deepEqual(await k2.cardTag(1), { cls: "5A", n: 9, fp: "F9B73CB9", sid: 0, w: 140, pdos: epr });
  k2 = script(() => words(epr.concat([0, 0, 0])));
  assert.equal(await k2.cardTag(1), null);
  sent.length = 0;
  const parts = [Array(58).fill(1), Array(58).fill(2), Array(20).fill(3), []];
  k2 = script((cmd, r) => parts[sent.length - 1]);
  assert.equal((await k2.tcRead(null)).length, 136);
  assert.deepEqual(sent.map((s) => s[1]), [[5, 0, 0, 0, 0], [5, 58, 0, 0, 0], [5, 116, 0, 0, 0], [5, 136, 0, 0, 0]]);
  sent.length = 0;
  k2 = script(() => []);
  await k2.tcRead(0x01020304);
  assert.deepEqual(sent[0][1], [7, 4, 3, 2, 1, 0, 0, 0, 0], "op 7: seq u32, offset u32");
  const st = new Uint8Array(38); st[0] = 3; st[37] = 1;
  k2 = script(() => st);
  assert.equal((await k2.tcStatus()).tag.owner, "charger");
  sent.length = 0;
  const blob = Array.from({ length: 100 }, (_, i) => i);
  k2 = script((cmd, r) => { const off = r[1] | (r[2] << 8), n = Math.min(48, 100 - off); return [0, 0, 100, 0, n].concat(blob.slice(off, off + n)); });
  assert.deepEqual(Array.from(await k2.pdSpecBlob()), blob);
  assert.deepEqual(sent.map((s) => s[1]), [[2, 0, 0], [2, 48, 0], [2, 96, 0]]);
});

test("a decoded capture becomes a curve with the request, accept and PS_RDY marks in ms from its start", () => {
  const c = D.curveOf(T.decode(bytes(tc.streams[0].hex)));
  assert.ok(c.samples.every((s, i) => !i || s[0] >= c.samples[i - 1][0]));
  assert.ok(c.marks.length > 0 && c.marks.every((m) => ["req", "acc", "rdy", "trg"].includes(m[1])));
  // 32-bit micros() wrap across 0xFFFFFFFF -> 0 keeps monotonic positive ms
  const wrapped = D.curveOf({ samples: [[0xFFFFFF00, 5000, 0, 0], [1000, 9000, 0, 0]], markers: [[2000, 3]], reasonName: "voltage" });
  assert.deepEqual(wrapped.samples, [[0, 5000], [1.256, 9000]]);
  assert.deepEqual(wrapped.marks, [[2.256, "acc"]]);
});

// The Baseus 140W lists (tests above): 6 SPR words; after Light the EPR list the K2 asked for, padded to 7, EPR 8-9; after Deep, live.
const BASEUS = [0x0A81912C, 0x0002D12C, 0x0004B12C, 0x000641F4, 0xC8DC3264, 0xC9A43264];
const BASEUS_EPR = BASEUS.concat([0, 0x0008C1F4, 0xD230968C]);
test("offers details list: the EPR offers by position after Light and in EPR mode, SPR-only unchanged, fingerprint over SPR only", () => {
  const live = (w) => w.map((raw) => ({ raw }));
  const R = require("../tools/web/k2report.js");
  const light = D.offerList(live(BASEUS), { state: 2, raw: BASEUS_EPR });
  assert.deepEqual(light.words, BASEUS_EPR);
  assert.equal(light.listed, true);
  assert.equal(light.msg, "Source_Caps, 6 objects");
  assert.equal(light.eprMsg, "EPR_Source_Caps, 9 PDOs");
  assert.equal(light.seen, "SPR, EPR listed only");
  const deep = D.offerList(live(BASEUS_EPR), { state: 0, raw: [] });
  assert.deepEqual(deep.words, BASEUS_EPR);
  assert.equal(deep.listed, false);
  assert.equal(deep.msg, "EPR_Source_Caps, 9 PDOs");
  assert.equal(deep.seen, "SPR and EPR, in EPR mode");
  const refused = D.offerList(live(BASEUS), { state: 3, raw: [] });
  assert.deepEqual(refused.words, BASEUS);
  assert.equal(refused.seen, "SPR; EPR refused");
  assert.equal(D.offerList(live(BASEUS), null).seen, "SPR; EPR not read");
  // after a run the live list is gone: the held words the K2's Offers page shows, marked held, not listed
  const held = D.offerList(live(BASEUS), { state: 0, raw: BASEUS_EPR, held: true });
  assert.deepEqual(held.words, BASEUS_EPR);
  assert.equal(held.listed, false); assert.equal(held.held, true); assert.equal(held.seen, "SPR, EPR held");
  assert.match(R.offersHtml(Object.assign({ rev: 2, epr_pdp_w: 140 }, held)), /8 PDOs, EPR held/);
  assert.match(R.offersHtml(Object.assign({ rev: 2, epr_pdp_w: 140 }, held)), /held, 140W/);
  const spr = D.offerList(live([0x0001912C, 0x0002D12C]), null);
  assert.equal(spr.seen, "SPR"); assert.equal(spr.msg, "Source_Caps, 2 objects");
  // every view keys the charger on its SPR list: the EPR words never change the fingerprint
  for (const o of [light, deep]) {
    const html = R.offersHtml(Object.assign({ rev: 2, epr_pdp_w: 140 }, o));
    assert.match(html, /F9B73CB9/);
    assert.match(html, /8 PDOs/);           // the empty slot 7 is a grey row, not an offer: the count matches the OFFERS grid
    assert.match(html, /15V-28V<\/div><div[^>]*>5A</);   // the EPR AVS current is PDP / max V, never watts
    assert.match(html, /28V/); assert.match(html, /D230968C/);
  }
  assert.match(R.offersHtml(Object.assign({ rev: 2, epr_pdp_w: 140 }, light)), /EPR listed only/);
  assert.match(R.offersHtml(Object.assign({ rev: 2, epr_pdp_w: 140 }, light)), /SPR, EPR listed only/);
  assert.doesNotMatch(R.offersHtml(Object.assign({ rev: 2, epr_pdp_w: 140 }, light)), /offered, 140W/);
});

// ---- Chrome --------------------------------------------------------------------------------------------------------------------
const skip = findChrome() ? false : "no chrome";
const links = Object.fromEntries(readFileSync(path.join(here, "fixtures/qrlink.tsv"), "utf8").split("\n").filter((l) => l && l[0] !== "#").map((l) => l.split("\t")).map((r) => [r[0], r[3]]));
function fixture() {
  const t = links.fh22_full.slice(links.fh22_full.indexOf("#") + 1), rec = globalThis.K2Card.splitLink(t).record, card = globalThis.K2Card.decodeRecord(rec);
  return { cardName: "FH22 100W", payload: hexOf(rec.subarray(4, 4 + rec[2])), fp: card.fp, pdos: [0x0A01912C, 0x0002D12C, 0x0004B12C, 0x000641F4, 0xC1A42164],
           steps: steps.cases[0].blob_hex, blob: readFileSync(path.join(here, "fixtures/pdspec/psc2_gold.hex"), "utf8").replace(/\s+/g, ""), stream: tc.streams[0].hex };
}
let srv;
before(async () => { if (!skip) srv = await startServer(); });
after(async () => { if (srv) await srv.close(); });
const shots = process.env.K2_SHOTS || "";

async function open(width, height) {
  const page = await launch({ width, height, mobile: width < 700 });
  await page.goto(srv.url + "#home");
  await page.until('window.__fake && document.querySelectorAll("#rail a").length > 8', 10000, "the rail");
  await page.until('document.getElementById("status").textContent !== "not connected"', 10000, "the fake link");
  await page.eval("window.__dashFixture = " + JSON.stringify(fixture()) + ";" + readFileSync(path.join(here, "support/fakedash.js"), "utf8"));
  // the new connection's card list read has landed: a pick made before it is wiped by the reconnect (a 30 s wait under load)
  await page.eval("(function () { var R = K2Proto.K2Remote.prototype, list = R.cardsList; __fake.listDone = 0;" +
                  " R.cardsList = function () { return list.apply(this, arguments).then(function (v) { __fake.listDone++; return v; }); }; })()");
  await page.eval("document.getElementById('connect').click(); document.getElementById('connect').click()");
  await page.until("__fake.listDone >= 1", 8000, "the list read on connect");
  await sleep(300);
  return page;
}
async function view(page, route, ready, name, width) {
  await page.eval("location.hash = " + JSON.stringify("#" + route));
  await page.until("document.getElementById('main').getAttribute('data-route') === " + JSON.stringify(route), 3000, route);
  await page.until(ready, 8000, name);
  await sleep(300);
  assert.deepEqual(await page.eval(MEASURE), [], name + " at " + width);
  if (shots) await page.shot(path.join(shots, "dash-" + name + "-" + width + ".png"), { full: false });
}

for (const width of [1280, 420]) {
  test("dashboard report views at " + width + " px", { skip, timeout: 120000 }, async () => {
    const page = await open(width, 3200);   // tall: the layout check must see the steps table, not only the first screen
    try {
      await page.eval("location.hash = '#cards'");
      await page.until('document.querySelector("#cards [data-id=\'7\']")', 6000, "the card list");
      await page.eval('document.querySelector("#cards [data-id=\'7\']").click()');
      await view(page, "cards", 'document.getElementById("rd-card").textContent.indexOf("Steps") >= 0', "card", width);
      const html = await page.eval('document.getElementById("rd-card").innerHTML');
      assert.match(html, /Source lists/); assert.match(html, /PD fixed/);
      if (width === 1280) {
        await page.eval('document.querySelector("#rd-card details.r-all").open = true');
        await sleep(1500);
        assert.equal(await page.eval('document.querySelector("#rd-card details.r-all").open'), true, "Every recorded field stays open across poll ticks");
      }
      // the PD Spec page: transition 0's capture, read by the page's own poll, draws in the result
      await page.eval("__fake.tc = { seq: 21, tag: { owner: 'pdspec', run_id: 9, step: 0, pos: 1, mv: 9000 } }");
      await view(page, "spec", '(function(){var e=document.getElementById("rd-spec");return !!e&&/Step curves/.test(e.textContent)&&!!e.querySelector(".r-gfx svg")})()', "spec", width);
      await page.eval("__fake.tc = { seq: 0 }");
      if (shots) {
        await page.eval('document.querySelector("#rd-spec .r-gfx").closest(".k-sec").scrollIntoView()');
        await sleep(200);
        await page.shot(path.join(shots, "dash-spec-curves-" + width + ".png"), { full: false });
      }
      await page.eval("location.hash = '#charger'");
      await page.until('document.getElementById("rd-offers").textContent.indexOf("Fingerprint") >= 0', 6000, "offers");
      await page.eval('document.getElementById("rd-offers").parentNode.open = true');
      await view(page, "charger", "true", "offers", width);
      await view(page, "history", 'document.querySelectorAll("#rd-hist [data-item]").length >= 2 && document.querySelectorAll("#rd-hist [data-open]").length >= 1', "history", width);
      const es = await page.eval("new K2History.Store().list().then(function (a) { return a.map(function (e) { return { kind: e.kind, fp: e.fp, source: e.source }; }); })");
      const card = es.find((e) => e.kind === "card"), spec = es.find((e) => e.kind === "pdspec");
      assert.equal(card.fp, fixture().fp); assert.equal(card.source, "k2");
      assert.match(spec.fp, /^[0-9A-F]{8}$/, "a PD Spec run read with the charger attached files under the live fingerprint");
      await page.eval('document.querySelector("#rd-hist [data-open]").click()');
      await page.until('document.getElementById("rd-text") && document.getElementById("rd-text").value.length > 10', 4000, "the open entry");
      await sleep(200);
      assert.deepEqual(await page.eval(MEASURE), [], "opened entry at " + width);
      if (shots) await page.shot(path.join(shots, "dash-history-open-" + width + ".png"), { full: false });
      // paste the /r/ link of another card: shown and saved
      await page.eval('document.querySelector("[data-act=rd-close]").click()');
      await page.eval("document.getElementById('rd-paste').value = " + JSON.stringify(links.ufcs_modes) + "; document.querySelector('[data-act=rd-show]').click()");
      await page.until('document.getElementById("rd-text") && document.getElementById("rd-text").value === ' + JSON.stringify(links.ufcs_modes.slice(links.ufcs_modes.indexOf("#") + 1)), 4000, "the pasted card");
      await sleep(200);
      assert.deepEqual(await page.eval(MEASURE), [], "pasted at " + width);
      // two runs of one charger, picked and compared
      for (const k of ["fh22", "fh22_repeat"]) {
        await page.eval("document.getElementById('rd-paste').value = " + JSON.stringify(links[k]) + "; document.querySelector('[data-act=rd-show]').click()");
        await sleep(400);
      }
      await page.until('document.querySelectorAll("#rd-hist [data-pick]").length >= 2', 4000, "two runs of one charger");
      await page.eval('document.querySelectorAll("#rd-hist [data-pick]")[0].click()');   // each click redraws the list: look the second one up again
      await page.eval('document.querySelectorAll("#rd-hist [data-pick]")[1].click()');
      await page.eval('document.querySelector("#rd-hist [data-act=h-compare]").click()');
      await page.until('/Run A/.test(document.getElementById("rd-open").textContent) && document.querySelectorAll("#rd-open .r-tb").length > 0', 4000, "the compare view");
      await sleep(200);
      assert.deepEqual(await page.eval(MEASURE), [], "compare at " + width);
      if (shots) await page.shot(path.join(shots, "dash-compare-" + width + ".png"), { full: false });
      // the Charger test page: a step's capture after the step (the fake's tag names run 77, row 0)
      await page.eval("location.hash = '#test'");
      await page.until("document.getElementById('main').getAttribute('data-route') === 'test'", 3000, "test");
      await page.eval("__fake.tc.seq = 3; K2Dash.ctTick(new K2Proto.K2Remote({ call: function () { return Promise.reject(new Error('x')); } }), { run_id: 77, state: 'holding' }, [{ result: 'pass', algorithm: 'pd3x-fixed', pos: 1, target_mv: 5000, measured_mv: 5012, request_ma: 3000, raw_pdo: 0x0001912C }])");
      assert.equal(await page.eval("document.getElementById('rd-curves').hidden"), true, "curves stay hidden until a chip is clicked");
      await page.eval("K2Dash.ctPick([0], '5V 3A')");
      await view(page, "test", '!!document.querySelector("#rd-curves svg")', "curves", width);
      assert.deepEqual([...page.errors], [], "page errors");
    } finally { await page.close(); }
  });
}

test("Saved results opens without a K2", { skip, timeout: 60000 }, async () => {
  const page = await open(1280, 900);
  try {
    await page.eval('document.getElementById("connect").click()');
    await page.until('document.getElementById("connect").textContent === "Connect"', 4000, "disconnected");
    await page.eval("location.hash = '#history'");
    await page.until('(function(){var e=document.getElementById("rd-hist");return !!e&&e.getBoundingClientRect().height>0&&e.textContent.indexOf("Paste")>=0})()', 4000, "Saved results offline");
    assert.equal(await page.eval('getComputedStyle(document.getElementById("c-off")).display'), "none");
  } finally { await page.close(); }
});

// The Charger page's Offer details against the OFFERS grid for three sources (2026-12-08: after Light the details lost the EPR
// offers the grid showed): SPR only, an EPR source after Light (EPR list read in SPR mode), an EPR source after Deep (in EPR mode).
function livePdo(w) {
  w = w >>> 0;
  const t = w >>> 30, sub = (w >>> 28) & 3;
  if (!w) return { type: "unknown", raw: 0, min_mv: 0, max_mv: 0, max_ma: 0, max_mw: 0 };
  if (t === 1 || t === 2) { const lo = ((w >>> 10) & 0x3FF) * 50, hi = ((w >>> 20) & 0x3FF) * 50, x = w & 0x3FF; return t === 1 ? { type: "battery", raw: w, min_mv: lo, max_mv: hi, max_ma: Math.round(x * 250 * 1000 / hi), max_mw: x * 250 } : { type: "variable", raw: w, min_mv: lo, max_mv: hi, max_ma: x * 10, max_mw: hi * x / 100 }; }
  if (t === 0) { const mv = ((w >>> 10) & 0x3FF) * 50, ma = (w & 0x3FF) * 10; return { type: "fixed", raw: w, min_mv: mv, max_mv: mv, max_ma: ma, max_mw: mv * ma / 1000 }; }
  if (sub === 2) return { type: "avs", raw: w, min_mv: 9000, max_mv: 20000, max_ma: ((w >>> 10) & 0x3FF) * 10, max_mw: 20 * (w & 0x3FF) * 10 };
  if (sub === 0) { const lo = ((w >>> 8) & 0xFF) * 100, hi = ((w >>> 17) & 0xFF) * 100, ma = (w & 0x7F) * 50; return { type: "pps", raw: w, min_mv: lo, max_mv: hi, max_ma: ma, max_mw: hi * ma / 1000 }; }
  const lo = ((w >>> 8) & 0xFF) * 100, hi = ((w >>> 17) & 0x1FF) * 100, pdp = w & 0xFF;
  return { type: "avs", raw: w, min_mv: lo, max_mv: hi, max_ma: Math.round(pdp * 1e6 / hi), max_mw: pdp * 1000 };
}
const OFFER_CASES = [
  { name: "spr", live: [0x0001912C, 0x0002D12C, 0x0004B12C, 0x000641F4, 0xC1A42164], epr: null, count: "5 PDOs", seen: "SPR" },
  { name: "light", live: BASEUS, epr: { state: 2, raw: BASEUS_EPR }, count: "8 PDOs, EPR listed only", seen: "SPR, EPR listed only" },
  { name: "held", live: BASEUS, epr: { state: 0, raw: BASEUS_EPR, held: true }, count: "8 PDOs, EPR held", seen: "SPR, EPR held" },
  { name: "eprmode", live: BASEUS_EPR, epr: { state: 0, raw: [] }, count: "8 PDOs", seen: "SPR and EPR, in EPR mode" },
  // the widest cell of each column: battery 100.25W, variable 3.25A, PPS 3.3-21V 6.35A 133.35W, SPR AVS 4.95A / 3.25A, EPR AVS 15.1V-47.9V
  { name: "wide", live: [0x0A01912C, ((1 << 30) | (400 << 20) | (100 << 10) | 401) >>> 0, ((2 << 30) | (400 << 20) | (100 << 10) | 325) >>> 0,
                         ((3 << 30) | (210 << 17) | (33 << 8) | 127) >>> 0, ((3 << 30) | (2 << 28) | (495 << 10) | 325) >>> 0, 0, 0,
                         ((3 << 30) | (1 << 28) | (479 << 17) | (151 << 8) | 240) >>> 0], epr: { state: 0, raw: [] }, count: "6 PDOs", seen: "SPR and EPR, in EPR mode" },
];
for (const width of [1280, 960, 420]) {
  test("offer details match the OFFERS grid at " + width + " px", { skip, timeout: 60000 }, async () => {
    const page = await open(width, 2400);
    try {
      for (const c of OFFER_CASES) {
        const n = c.epr ? c.epr.raw.length : 0, pay = [1, 0, c.epr ? c.epr.state : 0, n];
        (c.epr ? c.epr.raw : []).forEach((w) => { for (let k = 0; k < 4; k++) pay.push((w >>> (8 * k)) & 255); });
        pay.push(c.epr && c.epr.held ? 1 : 0);   // the held byte after the words (newer firmware)
        await page.eval("__fake.pd.pdos = " + JSON.stringify(c.live.map(livePdo)) + "; K2Proto.K2Remote.prototype.eprInfo = " +
          (c.epr ? "async function () { return K2Proto.decodeEprInfo(Uint8Array.from(" + JSON.stringify(pay) + ")); }" : "async function () { throw new K2Proto.RemoteError(2, 0x28); }"));
        await page.eval("location.hash = '#charger'");
        await page.until("document.getElementById('main').getAttribute('data-route') === 'charger'", 3000, "charger");
        await page.until('document.querySelector("[data-act=readoffers]") && !document.querySelector("[data-act=readoffers]").disabled', 6000, "read offers");
        await page.eval('document.querySelector("[data-act=readoffers]").click()');
        await page.until('document.getElementById("rd-offers").textContent.indexOf(' + JSON.stringify(c.seen) + ') >= 0', 6000, c.name + " offers");
        await page.eval('document.getElementById("rd-offers").parentNode.open = true');
        if (shots) { await page.eval('document.getElementById("rd-offers").scrollIntoView()'); await sleep(200); await page.shot(path.join(shots, "dash-offers-" + c.name + "-" + width + ".png"), { full: false }); }
        assert.deepEqual(await page.eval(MEASURE), [], "offers-" + c.name + " at " + width);
        if (width >= 960 && c.name !== "spr") {   // PDO 1's flags: at most 2 lines, broken between words only
          const f = await page.eval('(function(){var c=document.querySelectorAll("#rd-offers .r-ofw > .r-td")[5],s=getComputedStyle(c);return {h:c.getBoundingClientRect().height,lh:parseFloat(s.lineHeight)||1.2*parseFloat(s.fontSize),wb:s.wordBreak,ow:s.overflowWrap,t:c.textContent}})()');
          assert.match(f.t, /Unconstrained/);
          assert.ok(f.h <= 2 * f.lh + 8 + 1, "flags in 2 lines at " + width + ": " + JSON.stringify(f));
          assert.equal(f.wb, "normal"); assert.equal(f.ow, "normal");
        }
        const txt = await page.eval('document.getElementById("rd-offers").textContent');
        assert.ok(txt.indexOf(c.count) >= 0, c.name + ": " + c.count);
        const grid = await page.eval('document.getElementById("chg-offers").textContent');
        assert.match(grid, new RegExp(c.count.split(",")[0]), c.name + ": the grid and the details count the same offers");
        if (c.name === "light" || c.name === "held" || c.name === "eprmode") { assert.match(txt, /0008C1F4/); assert.match(txt, /D230968C/); }
      }
    } finally { await page.close(); }
  });
}
