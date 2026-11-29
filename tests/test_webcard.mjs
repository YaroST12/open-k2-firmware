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
const C = require("../docs/site/r/card.js");
const golden = JSON.parse(readFileSync(new URL("./fixtures/web_card_golden.json", import.meta.url), "utf8"));
const bytes = (h) => Uint8Array.from(h.match(/../g).map((x) => parseInt(x, 16)));
const shape = (lines) => lines.map((l) => ({ label: l.label, section: !!l.section, cells: l.cells.map((c) => [c.verdict, c.label, c.current || ""]) }));

test("the card grid from stored steps is the K2's, line for line", () => {
  assert.ok(golden.grids.length >= 4);
  for (const g of golden.grids) {
    const want = g.lines.map((l) => ({ label: l.label, section: l.section, cells: l.cells.map((c) => [c[0], c[1], c[2]]) }));
    assert.deepEqual(shape(R.cardGridLines(CS.decodeSteps(bytes(g.blob_hex)), g.vid)), want, g.name);
  }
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

test("the notes are the firmware's words", () => {
  for (const n of golden.notes) {
    const card = C.decodeRecord(bytes(n.record_hex)), notes = R.cardNotes(card);
    const text = (k) => (notes.find((x) => x.key === k) || { text: "" }).text;
    assert.equal(text("QC"), n.qc, n.name + " QC");
    assert.equal(text("SCP"), n.scp, n.name + " SCP");
    // OK on a NOTES row: the web note starts with what the K2 says (the QC note keeps the label the K2 drops when it does not fit)
    for (const [k, said] of Object.entries(n.toasts)) if (k !== "QC") assert.ok(text(k).startsWith(said), n.name + " " + k + ": " + text(k) + " / " + said);
    if (n.oppo) assert.match(text("OPPO"), /0x22D9/, n.name + " OPPO keeps the SVID");
    else assert.equal(text("OPPO"), "", n.name + " no OPPO note");
    assert.equal(notes[0].key, "Handover", n.name);
  }
});

test("the Xiaomi note: the chain's words, the modes by their watts", () => {
  for (const [code, words] of golden.mi_chain) {
    const done = code === 20 || code === 21;
    assert.equal(R.miNote({ chain: code, chain_text: words, done: done, modes: [] }), done ? "done, no new modes" : words);
  }
  // the watts the Deep block decoder names a mode by are the firmware's (report_card_deep mi_watts)
  for (const [mv, ma, w] of golden.mi_watts) assert.equal(Math.floor((mv * ma + 500000) / 1000000), w, mv + " mV " + ma + " mA");
  assert.equal(R.miNote({ chain: 20, done: true, modes: [{ watts: 55, verdict: "pass" }, { watts: 66, verdict: "fail" }, { watts: 120, verdict: "skip" }] }),
    "55W✓ 66W✗ 120W skip");
  assert.equal(R.miNote(null), "");
});

test("handover and lists read as on the K2", () => {
  const card = C.decodeRecord(bytes(golden.notes[0].record_hex));
  const h = (o, ms) => R.cardNotes({ ...card, handover: o, handover_ms: ms })[0];
  for (const [o, said] of golden.handover) assert.equal(h(o, 1500).text, said, o);   // the K2's toast, give-up time included
  assert.deepEqual(h("stayed PD", 0), { key: "Handover", text: "Stayed in PD", tone: "" });
  assert.equal(h("reboot", 1500).tone, "fail");
  assert.equal(h("fault", 0).tone, "fail");
  const lists = (w) => R.cardNotes(card, { lists: w }).filter((x) => x.key === "Lists").map((x) => x.text);
  assert.deepEqual(lists([65, 100]), ["100W 65W"]);
  assert.deepEqual(lists([100]), [], "one list: no note");
});

test("the card report puts the grid and the notes above the steps table", () => {
  const g = golden.grids[0], card = R.readEntry(g.link).data, steps = CS.decodeSteps(bytes(g.blob_hex));
  const html = R.cardReportHtml(card, { tier: "full", cardSteps: steps, listW: [100, 65] });
  const at = (s) => html.indexOf(s);
  assert.ok(at('class="k-rg"') > 0 && at('class="k-rg"') < at(">Steps<"), "grid above the steps table");
  assert.ok(at(">Notes<") > 0 && at("100W 65W") > at(">Notes<"));
  const none = R.cardReportHtml(card, { tier: "qr" });
  assert.doesNotMatch(none, /class="k-rg"/, "no steps, no grid");
  assert.match(none, />Notes</, "the notes stand without steps");
});
