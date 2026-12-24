// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The web's card report against the firmware (tests/fixtures/web_card_golden.json, written by tests/test_web_card_golden.cpp):
// the ResultGrid lines k2report.js lays out from a card's stored steps equal the K2's card page, line for line and cell for cell;
// the notes it derives from the card (QC label and why, SCP readout, OPPO SVID, Xiaomi words) are the firmware's words; a v2 card
// link carries the steps, so /r/ draws the same grid.
import { test } from "node:test";
import assert from "node:assert/strict";
import { createRequire } from "node:module";
import { readFileSync } from "node:fs";

const require = createRequire(import.meta.url);
const R = require("../tools/web/k2report.js");
const CS = require("../tools/web/cardsteps.js");
const CtGrid = require("../tools/web/ctgrid.js");
const C = require("../docs/site/r/card.js");
const golden = JSON.parse(readFileSync(new URL("./fixtures/web_card_golden.json", import.meta.url), "utf8"));
const bytes = (h) => Uint8Array.from(h.match(/../g).map((x) => parseInt(x, 16)));
const ALG_GROUP = [0, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 0, 0, 0, 0, 1, 2];   // k2proto TEST_ALGORITHM_GROUPS
// A range chip reads the range only and its line wears the kind badge (2026-12-03), on the K2 and here: the K2 names the kind as the
// line's label, the web keeps it on the chips (a line of one kind's chips).
const KW = { pps: "PPS", avs: "AVS" };
const lineKind = (l) => (l.cells.length && l.cells.every((c) => c.kind && c.kind === l.cells[0].kind) ? KW[l.cells[0].kind] || "" : "");
// mark: a deep sweep's "+S" on the line's label ("SCP+S", "PPS+S", "AVS+S") in the worst sweep's tone (user 2026-12-08)
// fc: the Xiaomi row draws its blue FC badge word ("MI") in place of the label, the word the K2 draws there.
// a line of one kind's chips draws that kind's badge over its family label
const shape = (lines) => lines.map((l) => ({ label: l.fc || lineKind(l) || l.label, section: !!l.section, mark: l.mark || "",
  cells: l.cells.map((c) => [c.verdict, c.label, c.current || ""]) }));

test("the card grid from stored steps is the K2's, line for line", () => {
  assert.ok(golden.grids.length >= 4);
  for (const g of golden.grids) {
    const want = g.lines.map((l) => ({ label: l.label, section: l.section, mark: l.mark || "", cells: l.cells.map((c) => [c[0], c[1].trimStart(), c[2]]) }));   // the K2 leaves a cell's kind badge four blanks
    const steps = CS.decodeSteps(bytes(g.blob_hex));
    assert.deepEqual(shape(R.cardGridLines(steps)), want, g.name);
    assert.equal(CtGrid.tallyOf(R.cardWireRows(steps)).skip, g.skipped, g.name + ": the head's skip count");
  }
});

test("each step's window is the K2's judged band (charger_test step_band)", () => {
  let n = 0;
  for (const g of golden.grids) {
    const st = CS.decodeSteps(bytes(g.blob_hex)), rows = R.cardWireRows(st);
    assert.equal(rows.length, g.bands.length, g.name);
    rows.forEach((r, i) => {
      const b = R.stepBand(rows, i), [lo, hi] = g.bands[i];
      // the worst-width fixture pairs algorithms with other groups; a real run's group is its algorithm's (the remote row's)
      if (!r.target_mv || st[i].group !== ALG_GROUP[st[i].alg]) return;
      n++;
      assert.deepEqual(b, [lo, hi], g.name + " step " + i + " " + r.algorithm + " " + r.target_mv);
    });
  }
  assert.ok(n > 40, n + " bands checked");
});

test("card steps carry the reading, window, UFCS mode and Xiaomi before / after the K2's Detail page showed", () => {
  const g = golden.grids.find((x) => x.name === "realistic_112") || golden.grids[0];
  const rows = R.stepRows(CS.decodeSteps(bytes(g.blob_hex)));
  const read = rows.filter((r) => r.reading);
  assert.ok(read.length > 5);
  for (const r of read) assert.match(r.reading, /^\d+\.\d\dV (in|out of) \d+\.\d\d-\d+\.\d\dV$/);
  assert.ok(rows.some((r) => r.verdict === "fail" && / out of /.test(r.reading)) || !rows.some((r) => r.verdict === "fail" && r.meas_mv), "a measured fail reads out of");
  assert.equal(R.ufcsModeText(50 | 200 << 9 | 20 << 18 | 60 << 25), "5-20V 1-3A");
  assert.equal(R.ufcsModeText(50 | 110 << 9 | 60 << 18 | 60 << 25), "5-11V 3A");
  const mi = { modes: [{ mv: 11000, ma: 5000, before: "PPS 5-11V 3A", after: "PPS 5-11V 5A" }] };
  const ex = R.stepExtras([{ group: "pd", algorithm: "pps", target_mv: 11000, request_ma: 5000, mi: true, reason: "none", raw_pdo: 0, result: "pass" }], 0, mi);
  assert.equal(ex.before, "PPS 5-11V 3A"); assert.equal(ex.after, "PPS 5-11V 5A");
  const html = R.stepBoxHtml(Object.assign({ verdict: "pass", label: "Mi", meas_mv: 11020 }, ex, { reading: "11.02V in 10.45-12.10V" }));
  assert.match(html, /Before/); assert.match(html, /11\.020/);
});

test("a v2 card link carries the steps when they fit one code, and they lay out the same grid", () => {
  let carried = 0;
  for (const g of golden.grids) {
    const rd = R.readEntry(g.link), steps = R.stepsOf(rd);
    assert.equal(rd.kind, "card", g.name);
    if (!steps) continue;
    carried++;
    assert.deepEqual(steps, CS.decodeSteps(bytes(g.blob_hex)), g.name);
    const html = R.cardReportHtml(rd.data, { tier: "qr", cardSteps: steps });
    assert.match(html, /class="k-rg"/, g.name + ": the grid on /r/");
    assert.match(html, /Steps/, g.name);
  }
  assert.ok(carried >= 3, "the fixture links carry their steps");
});

test("the record's facts (debug only) are the firmware's words", () => {
  for (const n of golden.notes) {
    const card = C.decodeRecord(bytes(n.record_hex)), notes = R.cardNotes(card);
    const text = (k) => (notes.find((x) => x.key === k) || { text: "" }).text;
    assert.equal(text("QC"), n.qc, n.name + " QC");
    assert.equal(text("SCP"), n.scp, n.name + " SCP");
    if (n.oppo) assert.match(text("OPPO"), /0x22D9/, n.name + " OPPO keeps the SVID");
    else assert.equal(text("OPPO"), "", n.name + " no OPPO note");
    assert.equal(text("Handover"), "", n.name + " no handover fact");
  }
});

test("the Order note: an SPR AVS range at a position after the first PPS range (pdspec avs_follows_pps, ui_cards cards_avs_late)", () => {
  const rg = (alg, pos) => ({ alg, pos });
  const order = (ranges) => R.cardNotes({ ranges }).filter((x) => x.key === "Order").map((x) => x.text);
  assert.deepEqual(order([rg("PPS (PD3.x)", 2), rg("PD3.2+ SPR AVS", 3)]), ["AVS after PPS"]);
  assert.deepEqual(order([rg("PPS (PD3.x)", 4), rg("PPS (PD3.x)", 2), rg("PD3.2+ SPR AVS", 3)]), ["AVS after PPS"], "the first PPS counts");
  assert.deepEqual(order([rg("PPS (PD3.x)", 3), rg("PD3.2+ SPR AVS", 2)]), []);
  assert.deepEqual(order([rg("PPS (PD3.x)", 0), rg("PD3.2+ SPR AVS", 0)]), [], "an older card keeps no positions");
  assert.deepEqual(order([rg("EPR AVS", 9), rg("PPS (PD3.x)", 2)]), [], "an EPR AVS APDO is no SPR AVS");
  assert.deepEqual(order(undefined), []);
  // the record decoder carries the position through
  const card = C.decodeRecord(bytes(golden.notes[0].record_hex));
  assert.ok(card.ranges.every((r) => typeof r.pos === "number"));
});

test("the Xiaomi note: the chain's words, the modes by their watts", () => {
  for (const [code, words] of golden.mi_chain) {
    const done = code === 20 || code === 21;
    const want = code === 0 ? "" : done ? "done, no new modes" : words;   // 0: the chain never ran, the card has no Xiaomi note
    assert.equal(R.miNote({ chain: code, chain_text: words, done: done, modes: [] }), want);
  }
  // the watts the Deep block decoder names a mode by are the firmware's (report_card_deep mi_watts)
  for (const [mv, ma, w] of golden.mi_watts) assert.equal(Math.floor((mv * ma + 500000) / 1000000), w, mv + " mV " + ma + " mA");
  assert.equal(R.miNote({ chain: 20, done: true, modes: [{ watts: 55, verdict: "pass" }, { watts: 66, verdict: "fail" }, { watts: 120, verdict: "skip" }] }),
    "55W✓ 66W✗ 120W skip");
  assert.equal(R.miNote(null), "");
});

test("the handover warning reads as on the K2, and lists as before", () => {
  const card = C.decodeRecord(bytes(golden.notes[0].record_hex));
  for (const [o, said] of golden.handover) assert.equal(R.handoverWarning({ ...card, handover: o }), said, o);   // charger_test::handover_warning
  assert.equal(R.handoverWarning(null), "");
  const lists = (w) => R.cardNotes(card, { lists: w }).filter((x) => x.key === "Lists").map((x) => x.text);
  assert.deepEqual(lists([65, 100]), ["100W 65W"]);
  assert.deepEqual(lists([100]), [], "one list: no note");
});

test("the card report puts the grid above the steps table, with no notes", () => {
  const g = golden.grids[0], card = R.readEntry(g.link).data, steps = CS.decodeSteps(bytes(g.blob_hex));
  const html = R.cardReportHtml(card, { tier: "full", cardSteps: steps, listW: [100, 65] });
  const at = (s) => html.indexOf(s);
  assert.ok(at('class="k-rg"') > 0 && at('class="k-rg"') < at(">Steps<"), "grid above the steps table");
  assert.equal(at(">Notes<"), -1, "no notes panel (user, 2026-12-10)");
  assert.equal(at("100W 65W"), -1, "the lists are no note");
  assert.equal(html.slice(0, at("Every recorded field")).indexOf(">Handover<"), -1, "no Handover row above the folded record");
  // a handover fault or reboot takes the best line's place, in the error colour
  for (const [o, said] of golden.handover) {
    const w = R.cardReportHtml({ ...card, handover: o }, { tier: "full", cardSteps: steps });
    if (said) {
      assert.ok(w.includes('<div class="k-hint"><span class="k-u-err">' + said + "</span></div>"), o + ": the warning");
      assert.doesNotMatch(w, /Best:/, o + ": no best line");
    } else assert.match(w, /class="k-hint"><span class="k-kt">Best:/, o + ": the best line");
  }
  // the Groups table: PD kinds as badges, a skipped kind grey, the FC protocols as text; the best line: FC protocols as the blue badge
  assert.match(html, /<b class="k-kb k-kb-pd">PD<\/b>/);
  assert.match(html, /class="k-hint"><span class="k-kt">Best: <b class="k-kb k-kb-fc">QC2<\/b> 12V, <b class="k-kb k-kb-fc">QC3<\/b> 12V/);
  assert.doesNotMatch(html.replace(/<div class="k-hint"><span class="k-kt">Best:.*?<\/div>/, ""), /k-kb[^"]*">(QC|AFC|FCP|SCP|VOOC)/, "FC protocols stay text outside the best line");
  const none = R.cardReportHtml(card, { tier: "qr" });
  assert.doesNotMatch(none, /class="k-rg"/, "no steps, no grid");
  assert.doesNotMatch(none, />Notes</, "no notes without steps either");
});

test("card group reasons 54 (LinesOpen) and 55 (NotBbk) decode without throwing", () => {
  const rec = bytes(golden.notes[0].record_hex);
  const payload = rec.subarray(4, 4 + rec[2]);
  // Group 1 (QC2) at byte 56 + 4*1 = 60, Group 7 (VOOC) at byte 56 + 4*7 = 84; verdict 3 (skip) << 6 = 0xC0, detail in byte+3 bits 2..6
  payload[60] = 0xC0 | 54;
  payload[61] = payload[62] = 0; payload[63] = 6 << 2;
  payload[84] = 0xC0 | 55;
  payload[85] = payload[86] = 0; payload[87] = 1 << 2;
  const card = C.decodePayload(payload);
  assert.equal(card.groups.QC2.reason, "D+/D- open: flip or data cable");
  assert.equal(card.groups.QC2.why, "lines open");
  assert.equal(card.groups.VOOC.reason, "VID not OPPO/OnePlus/vivo");
  assert.equal(card.groups.VOOC.why, "other vendor");
  payload[84] = 0xC0 | 56;   // NoVbusOppo
  const card2 = C.decodePayload(payload);
  assert.equal(card2.groups.VOOC.reason, "no VBUS with OPPO cable");
  assert.equal(card2.groups.VOOC.why, "no VBUS");
});
