// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The shared report renderer (tools/web/k2report.js) and the browser history (tools/web/k2history.js) over real producer outputs:
// every golden QR link (tests/fixtures/qrlink.tsv) through records.js and the renderer, the PSC2 gold blob, the compare rule, the
// share text round trip, escaping of hostile names, the fingerprint twin and the idempotent history store.
import { test } from "node:test";
import assert from "node:assert/strict";
import { createRequire } from "node:module";
import { readFileSync } from "node:fs";

const require = createRequire(import.meta.url);
const R = require("../tools/web/k2report.js");
const H = require("../tools/web/k2history.js");
const P = require("../tools/web/k2proto.js");
const Rec = require("../docs/site/r/records.js");
const rows = readFileSync(new URL("./fixtures/qrlink.tsv", import.meta.url), "utf8").split("\n").filter((l) => l && l[0] !== "#").map((l) => l.split("\t"));
const link = (name) => rows.find((r) => r[0] === name)[3];
const gold = () => { const h = readFileSync(new URL("./fixtures/pdspec/psc2_gold.hex", import.meta.url), "utf8").replace(/\s+/g, ""); return Uint8Array.from(h.match(/../g).map((x) => parseInt(x, 16))); };
const clean = (html) => { assert.doesNotMatch(html, /undefined|NaN|\[object|>null</); return html; };

test("every golden link renders at both widths without bad text", () => {
  for (const r of rows) {
    const rd = Rec.read(r[3]);
    for (const n of [false, true]) {
      const html = rd.kind === "card" ? R.cardReportHtml(rd.data, { tier: "qr", narrow: n }) : rd.kind === "pdspec" ? R.specReportHtml(rd.data, { tier: "qr", narrow: n }) : R.viewHtml(rd.view, n);
      clean(html);
      assert.ok(html.length > 200, r[0]);
    }
  }
});

test("PD Spec QR: every check by key family, each with its key and one-line why", () => {
  const rd = Rec.read(link("pdspec_v3"));
  const html = R.specReportHtml(rd.data, { tier: "qr" });
  assert.equal((html.match(/class="r-ck( r-foc)?" data-ck=/g) || []).length, P.PDSPEC_CHECKS.length);   // a 48-cell record: the later cells pending
  for (const f of P.PDSPEC_KEY_FAMILIES) assert.ok(html.includes(">" + P.PDSPEC_KEY_FAMILY_NAMES[f] + "<"), f);
  for (const d of P.PDSPEC_CHECKS) { assert.ok(R.WHY[d.ref], d.ref); assert.ok(R.WHY[d.ref].length <= 52, d.ref); }
  // rows in key order, each led by its key
  const keys = [...html.matchAll(/data-ck="(\w+)"/g)].map((m) => m[1]);
  assert.deepEqual(keys, P.PDSPEC_BY_KEY);
  assert.match(html, /<span class="r-key">T10<\/span> Accept/);
  assert.doesNotMatch(html, /Result matrix/);   // a version 3 record has none
  assert.match(html, /not in the QR/);
  assert.doesNotMatch(html, /Transitions/);   // tier qr: what the record carries only
});

// A version 7 record (the engine-run golden): the matrix at the top, rows by key, a cell per PDO the list offered plus the run column;
// a cell opens its check at that column; a compare marks the cells that differ.
test("PD Spec v7: the result matrix, a cell's detail and a compare", () => {
  const rd = Rec.read(link("pdspec_v7"));
  assert.equal(rd.data.version, 7);
  const html = clean(R.specReportHtml(rd.data, { tier: "qr" }));
  assert.match(html, /Result matrix/);
  assert.ok(html.indexOf("Result matrix") < html.indexOf('data-ck="'), "the matrix comes before the check rows");
  const cols = rd.data.matrix.kinds.filter((k) => k !== "none").length;
  assert.equal(cols, 7);   // 5 fixed + PPS, the EPR fixed 28 V and the EPR AVS APDO: 4 fixed + PPS + fixed + AVS
  const cells = [...html.matchAll(/data-mx="(\w+):(-?\d+)"/g)].map((m) => [m[1], +m[2]]);
  // every row of the record's matrix and every run check is there; per-level rows only in the columns of their kind
  for (const [key, row] of Object.entries(rd.data.matrix.rows))
    row.forEach((x, col) => { if (x !== null) assert.ok(cells.some((c) => c[0] === key && c[1] === col), key + " " + col); });
  for (const d of P.PDSPEC_CHECKS.filter((d) => !d.cols)) assert.ok(cells.some((c) => c[0] === d.key && c[1] === -1), d.ref + " run column");
  assert.ok(!cells.some((c) => c[0] === "accuracy" && c[1] === 4), "a fixed check has no cell under the PPS APDO");
  assert.ok(!cells.some((c) => c[0] === "avs_accuracy"), "no SPR AVS APDO: the AVS rows are left out");
  assert.match(html, /class="r-mxc r-mx-fail" data-mx="fall_time:0"/);   // the slow fall fails the step down to 5 V
  // the cell opened: its column, the worst (here or at another PDO), the limit and the fails
  const open = clean(R.specReportHtml(rd.data, { tier: "qr", focus: "fall_time", focusCol: 0 }));
  assert.match(open, /r-mx-foc/);
  assert.match(open, /PDO 1 Fixed/);
  assert.match(open, /Worst \((here|PDO \d+)\)/);
  assert.match(open, /Limit/);
  // narrow: the same cells, keys only
  const narrow = clean(R.specReportHtml(rd.data, { tier: "qr", narrow: true }));
  assert.equal((narrow.match(/data-mx=/g) || []).length, cells.length);
  // compare: the run against itself changes nothing; a flipped cell is marked and named
  const A = Rec.read(link("pdspec_v7")).data, B = Rec.read(link("pdspec_v7")).data;
  assert.match(R.compareHtml(A, B), /0 cells changed/);
  B.matrix.rows.fall_time[0] = "pass";
  const cmp = clean(R.compareHtml(A, B));
  assert.match(cmp, /1 cell changed/);
  assert.match(cmp, /r-mx-chg" data-mx="fall_time:0"[^>]*B: pass/);
  // against an older record (no matrix): only the run column compares, and the page says why
  const old = Rec.read(link("pdspec_v3")).data;
  assert.match(clean(R.compareHtml(A, old)), /Run B has no matrix/);
  assert.match(clean(R.compareHtml(old, A)), /Run A has no matrix/);
});

test("PD Spec blob (full tier): transitions, passes and timers", () => {
  const d = P.decodePdSpecBlob(gold());
  const html = clean(R.specReportHtml(d, { tier: "full", charger: "Bench <b>", curve: null }));
  assert.match(html, /Transitions/);
  assert.match(html, /Programmable passes/);
  assert.match(html, /Hard Reset and detach/);
  assert.match(html, /Bench &lt;b&gt;/);
  assert.match(html, /No curve\. The web was not attached/);
});

test("PD Spec blob: the K2's own stall is a caution (timers word 7), absent on a healthy run", () => {
  const b = gold(), d0 = P.decodePdSpecBlob(b);
  assert.equal(d0.timers.k2_stall_ms, 0);
  assert.doesNotMatch(R.specReportHtml(d0, { tier: "full" }), /K2 loop stalled/);
  const n = b[13], w7 = (b[3] === 0x33 ? 24 : 16) + n * 20 + 28;   // header (PSC3 24, PSC2 16), the checks, then timer word 7
  b.set([42, 0, 5, 3], w7);
  const d = P.decodePdSpecBlob(b);
  assert.equal(d.timers.k2_stall_ms, 42);
  assert.equal(d.timers.suspect, 3);
  const html = clean(R.specReportHtml(d, { tier: "full" }));
  assert.match(html, /K2 loop stalled/);
  assert.match(html, /42 ms in remote: host traffic during the run\?/);
  assert.match(html, /3 timings/);
  b[w7 + 2] = P.STAGE_NAMES.indexOf("ui");   // a stall of the K2's own: named, not blamed on the host
  const ui = clean(R.specReportHtml(P.decodePdSpecBlob(b), { tier: "full" }));
  assert.match(ui, /42 ms in ui</);
  assert.doesNotMatch(ui, /host traffic/);
});

test("compare: changed above 5 % of the pass window, verdict flips and fail counts", () => {
  const A = P.decodePdSpecBlob(gold()), B = P.decodePdSpecBlob(gold());
  const c = B.checks.find((x) => x.key === "ps_rdy_time"), w = R.windowOf(c);
  assert.ok(w > 0);
  c.worst = A.checks.find((x) => x.key === "ps_rdy_time").worst + Math.floor(w * 0.04);
  let r = R.compareChecks(A, B).find((x) => x.key === "ps_rdy_time");
  assert.equal(r.moved, false);
  c.worst = A.checks.find((x) => x.key === "ps_rdy_time").worst + Math.ceil(w * 0.06);
  r = R.compareChecks(A, B).find((x) => x.key === "ps_rdy_time");
  assert.equal(r.moved, true);
  assert.equal(r.changed, true);
  const same = R.compareChecks(A, P.decodePdSpecBlob(gold()));
  assert.ok(same.every((x) => !x.changed));
  assert.equal(R.windowOf({ kind: "range", lo: 10, hi: 30 }), 20);
  assert.equal(R.windowOf({ kind: "max", lo: 0, hi: 1500 }), 1500);
  assert.equal(R.windowOf({ kind: "range", lo: 4750, hi: 1000000 }), 4750);
  clean(R.compareHtml(A, B, { narrow: true })); clean(R.compareHtml(A, B, {}));
});

test("share text: link, fragment, bare text and K2: frames all read back as the same record", () => {
  for (const r of rows) {
    const t = R.shareText(r[3]);
    assert.ok(t, r[0]);
    assert.deepEqual(Rec.read(t).data, Rec.read(r[3]).data, r[0]);
    assert.equal(R.shareText(t), t);
    assert.equal(R.shareText(R.linkFor(t, "https://example.org/r/#old")), t);
    assert.deepEqual(Rec.read(R.linkFor(t)).data, Rec.read(r[3]).data);
  }
  assert.equal(R.shareText("https://example.org/r/"), null);
  assert.equal(R.shareText("hello"), null);
  assert.equal(R.shareText("  K2:PDS1:ABC\n K2:PDS1:DEF "), "K2:PDS1:ABC\nK2:PDS1:DEF");
});

test("hostile names are escaped everywhere they are drawn", async () => {
  const evil = '<img src=x onerror="alert(1)">\'"&';
  const st = new H.Store(H.memoryBackend());
  const e = await st.save({ kind: "card", payload: "2c.AAAA", fp: "06D1B4D6", charger: evil, title: evil, summary: evil });
  await st.rename(e.id, evil);
  const html = R.historyHtml({ entries: await st.list(), picks: [e.id] }, {});
  assert.doesNotMatch(html, /<img/);
  assert.match(html, /&lt;img src=x onerror=&quot;alert\(1\)&quot;&gt;&#39;&quot;&amp;/);
  const ed = R.historyHtml({ entries: await st.list() }, { editing: e.id, narrow: true });
  assert.doesNotMatch(ed, /<img/);
  const rd = Rec.read(link("fh22_full"));
  rd.data.name = evil;
  assert.doesNotMatch(R.cardReportHtml(rd.data, { tier: "qr" }), /<img/);
  assert.doesNotMatch(R.specReportHtml(P.decodePdSpecBlob(gold()), { charger: evil }), /<img/);
});

test("history: idempotent save keeps the first time and the user's name; rename, remove, clear", async () => {
  const st = new H.Store(H.memoryBackend());
  const a = await st.save({ kind: "pdspec", payload: "1s.XYZ", summary: "1 pass" }, new Date("2026-11-01T10:00:00Z"));
  assert.equal(a.fresh, true);
  await st.rename(a.id, "  bench run\x07 ");
  const b = await st.save({ kind: "pdspec", payload: "1s.XYZ", summary: "2 pass" }, new Date("2026-11-02T10:00:00Z"));
  assert.equal(b.fresh, false);
  assert.equal(b.id, a.id);
  assert.equal(b.saved, "2026-11-01T10:00:00.000Z");
  assert.equal(b.name, "bench run");
  assert.equal((await st.list()).length, 1);
  await st.save({ kind: "card", payload: "2c.Q", fp: "AAAA0001" });
  assert.equal((await st.ofCharger(["AAAA0001", "BBBB0002"])).length, 1);
  await st.remove(a.id);
  assert.equal((await st.list()).length, 1);
  await st.clear();
  assert.equal((await st.list()).length, 0);
  await assert.rejects(st.save({ kind: "card", payload: "" }));
});

test("history: a failing backend falls back to memory and the page keeps working", async () => {
  const no = () => Promise.reject(new Error("quota"));
  const st = new H.Store({ kind: "indexeddb", all: no, get: no, put: no, del: no, clear: no });
  await st.save({ kind: "card", payload: "2c.Z" });
  assert.equal(st.kind, "memory");
  assert.equal((await st.list()).length, 1);
});

test("entryOf files a card and an offers record under their fingerprint, a PD Spec record unfiled", () => {
  const card = Rec.read(link("fh22_full")), e = R.entryOf(card, R.shareText(link("fh22_full")));
  assert.equal(e.fp, card.data.fp);
  assert.equal(e.charger, "FH22 100W");
  const ps = R.entryOf(Rec.read(link("pdspec_v3")), "x");
  assert.equal(ps.fp, "");
  const pc = Rec.read(link("pdcaps_spr")), pe = R.entryOf(pc, "x");
  assert.equal(pe.fp, R.fingerprint(pc.data.pdos.map((p) => p.raw), pc.data.spec_rev));
  const ch = R.chargersOf([{ ...e, saved: "2026-11-02" }, { ...ps, saved: "2026-11-03" }]);
  assert.deepEqual(ch.map((c) => c.name), ["Unfiled", "FH22 100W"]);
});

test("fingerprint is FNV-1a over the PDO bytes and the revision, as report_card::fingerprint", () => {
  let h = 2166136261;   // worked by hand from the offset basis: the bytes 2C 91 01 08 (PDO 5V 3A), then the revision 02
  for (const b of [0x2C, 0x91, 0x01, 0x08, 0x02]) h = Math.imul((h ^ b) >>> 0, 16777619) >>> 0;
  assert.equal(R.fingerprint([0x0801912C], 2), h.toString(16).toUpperCase().padStart(8, "0"));
  assert.notEqual(R.fingerprint([0x0801912C], 2), R.fingerprint([0x0801912C], 1));
  assert.equal(R.fingerprint([(0x0801912C ^ (1 << 25)) >>> 0], 2), R.fingerprint([0x0801912C], 2, true));
});

test("offers: every PDO decoded with its flags and raw word; R3.3 rule for AVS beside PPS", () => {
  const words = [0x0801912C, 0x0002D12C, 0x0004B12C, 0x00164145, 0xC8DC325A, 0xC9A4323C, 0xE004B145];
  const p = words.map(R.pdoDecode);
  assert.deepEqual(p.map((x) => x.type), ["Fixed", "Fixed", "Fixed", "Fixed", "PPS", "PPS", "SPR AVS"]);
  assert.equal(p[0].v + " " + p[0].a, "5V 3A");
  assert.deepEqual(p[0].flags, ["Unconstrained"]);
  assert.equal(p[3].a, "3.25A");
  assert.deepEqual(p[4].flags, ["Power limited"]);
  assert.equal(p[4].v, "5V-11V");
  assert.equal(p[6].a, "3A / 3.25A");
  assert.equal(R.pdpOf(p), 65);
  const html = clean(R.offersHtml({ words, rev: 2, header: null }));
  for (const w of words) assert.ok(html.includes(R.hex8(w)));
  assert.match(html, /role="cell"><b class="k-kb k-kb-pd">PD<\/b><\/div>/, "the type column is the offer-kind badge");
  assert.match(html, /<b class="k-kb k-kb-pps">PPS<\/b>/); assert.match(html, /<b class="k-kb k-kb-avs">AVS<\/b>/);
  assert.equal(R.capsRules(p, null).find((r) => r.rule === "SPR AVS with PPS").r33, "pass");
  clean(R.offersHtml({ words, rev: 2, narrow: true }));
});

test("the card's best line: PD kinds as badges, no revision prefix", () => {
  const link = rows.find((r) => r[0] === "fh22_full")[3];
  const html = R.cardReportHtml(R.readEntry(link).data, { tier: "qr" });
  assert.match(html, /class="k-hint"><span class="k-kt">Best: <b class="k-kb k-kb-avs">AVS<\/b> 19\.4V 1A/);
  assert.doesNotMatch(html, /Best: [^<]*PD3/, "an unknown revision field leads with nothing");
  const card = Object.assign({}, R.readEntry(link).data, { spec_rev: 2 });
  assert.match(R.cardReportHtml(card, { tier: "qr" }), /Best: PD3\.x  <b class="k-kb k-kb-avs">AVS<\/b> 19\.4V 1A/, "the revision leads as text");
});

test("RDO derived as pd_sink rdo_fixed / rdo_pps / rdo_avs", () => {
  assert.equal(R.rdoDerived({ kind: "fixed", pos: 4, ma: 3250 }), ((4 << 28) | (3 << 24) | (325 << 10) | 325) >>> 0);
  assert.equal(R.rdoDerived({ kind: "pps", pos: 6, mv: 21000, ma: 3000 }), ((6 << 28) | (3 << 24) | (1050 << 9) | 60) >>> 0);
  assert.equal(R.rdoDerived({ kind: "avs", pos: 7, mv: 20000, ma: 3250 }), ((7 << 28) | (3 << 24) | (800 << 9) | 65) >>> 0);
});

test("charts: band, markers and the sample line", () => {
  const svg = R.curveSvg({ samples: [[0, 15000], [50, 15010], [120, 19900], [300, 20050]], marks: [[0, "req"], [12, "acc"], [130, "rdy"], [200, "trg"]] }, { set_mv: 20000 });
  assert.match(svg, /<polyline/);
  assert.match(svg, /Accept 12\.0 ms/);
  assert.match(svg, /PS_RDY 130\.0 ms/);
  assert.match(svg, /Trigger 200\.0 ms/);
  // Trigger lane (y=59) must sit strictly above plot top (T=68)
  const trgY = Number(/y="([0-9.]+)"[^>]*>Trigger/.exec(svg)[1]);
  const axisTop = Number(/y1="([0-9.]+)"[^>]*stroke="var\(--k-rule\)"/.exec(svg)[1]);
  assert.ok(trgY < axisTop, `Trigger label y=${trgY} must be above plot top y=${axisTop}`);
  // Multi-second capture gets adaptive X ticks and secondary Y tick without collision
  const longSvg = R.curveSvg({ samples: [[0, 5000], [600, 12000], [1250, 20000]], marks: [] }, { set_mv: 20000 });
  assert.match(longSvg, /1000 ms/);
  assert.match(longSvg, /5\.00V/);
  assert.match(longSvg, /20\.00V/);
  assert.doesNotMatch(longSvg, /height="236"/, "responsive SVG omits fixed height");
  // Thumbnails keep explicit width and height
  const thumbSvg = R.curveSvg({ samples: [[0, 5000], [100, 9000]], marks: [] }, { set_mv: 9000, w: 112, h: 34, thumb: true });
  assert.match(thumbSvg, /width="112" height="34"/);
  // sweepsHtml: 1 graph uses single-column k-stk, 2 uses r-g2, 3 uses r-g3
  const g0 = { range: 0, lo_mv: 3300, n: 10, step_mv: 100, buckets: [{ mean_mv: 1, min_mv: 0, max_mv: 2 }] };
  const baseCard = { no: 1, state: "done", fp: "12345678", vid: 0, pid: 0, runs: 1, boots: 1, uptime_s: 10, fw: "test", handover: "none",
    groups: [], ranges: [], deep: { graphs: [g0] } };
  assert.match(R.cardReportHtml(baseCard, { tier: "full" }), /Sweep error.*class="k-stk"/s);
  baseCard.deep.graphs = [g0, g0];
  assert.match(R.cardReportHtml(baseCard, { tier: "full" }), /Sweep error.*class="r-g2"/s);
  baseCard.deep.graphs = [g0, g0, g0];
  assert.match(R.cardReportHtml(baseCard, { tier: "full" }), /Sweep error.*class="r-g3"/s);
});

test("a card read over the link becomes the version-1 link text its QR carries; a PD Spec blob becomes a K2B text", () => {
  const C = require("../docs/site/r/card.js");
  for (const name of ["fh22_full", "ufcs_modes", "fh22_lz"]) {
    const t = link(name).slice(link(name).indexOf("#") + 1), rec = C.splitLink(t).record, pay = rec.subarray(4, 4 + rec[2]);
    const text = R.cardText(pay), a = Rec.read(t).data, b = R.readEntry(text).data;
    delete a.deep; delete a.deep_error; delete b.deep;
    assert.match(text, /^1c\./);
    assert.deepEqual(b, a, name);
    assert.equal(R.shareText(R.linkFor(text)), text, "the /r/ link of it reads back");
  }
  const blob = gold(), text = R.blobText(blob);
  assert.equal(R.shareText(text), text);
  assert.deepEqual(R.readEntry(text).data, P.decodePdSpecBlob(blob));
  assert.deepEqual(Array.from(R.unb64url(R.b64url(Uint8Array.of(0, 255, 7, 8)))), [0, 255, 7, 8]);
  assert.equal(R.fingerprint([0x01020304], 2), "ACBED7F5", "tests/test_report_card.cpp known answer");
  assert.match(R.specReportHtml(R.readEntry(text).data, { tier: "full" }), /Transitions/, "a K2B text draws in full");
});

test("cable seen: a spoof name that states the rating is not repeated", () => {
  assert.equal(R.cableSeenText({ kind: "spoof", name: "EPR 50V 5A", max_voltage_v: 50, max_current_a: 5, epr: true }), "spoof, EPR 50V 5A");
  assert.equal(R.cableSeenText({ kind: "spoof", name: "Xiaomi", max_voltage_v: 50, max_current_a: 5, epr: true }), "spoof, Xiaomi, 50V 5A, EPR");
  assert.equal(R.cableSeenText({ kind: "emarker", max_voltage_v: 20, max_current_a: 5 }), "e-marker, 20V 5A");
  // an e-marker with a placeholder VID has no id to show; the speed stays
  assert.equal(R.cableIdText({ kind: "emarker", vid: 0, pid: 0, speed: "USB 2.0" }), "USB 2.0");
  assert.equal(R.cableIdText({ kind: "emarker", vid: 0xffff, pid: 1 }), "");
  assert.equal(R.cableIdText({ kind: "emarker", vid: 0x2b1d, pid: 0 }), "2B1D:0000");
});

// P60 judges a small PPS step as the USB-IF source test does (325 ms + 2); P61 keeps the spec figure (25 ms + 2) as a note. The engine-run
// golden (tests/fixtures/pdspec/tool_v7_gold.hex) has 15 small steps at 39 ms: P60 fails only on the slam, P61 notes the 15 and the P60
// row says why. An older record (tool_v7_gold_pre_p61.hex: the same run before P61, no P61 cell) keeps its stored fail and score; its
// P60 row says it was judged at 25 ms.
test("PD Spec P60: USB-IF source-test limit on small PPS steps, the spec figure as a note", () => {
  const h = readFileSync(new URL("./fixtures/pdspec/tool_v7_gold.hex", import.meta.url), "utf8").split("\n")[0].replace(/\s+/g, "");
  const d = P.decodePdSpecRecord(Uint8Array.from(Buffer.from(h, "hex")));
  const by = Object.fromEntries(d.checks.map((c) => [c.key, c]));
  assert.equal(by.pps_ps_rdy.fails, 1);
  assert.equal(by.pps_ps_rdy.hi, 277000);
  assert.equal(by.pps_rdy_spec.verdict, "unverified");
  assert.equal(by.pps_rdy_spec.fails, 15);
  assert.equal(by.pps_rdy_spec.worst, 39000);
  assert.equal(by.pps_rdy_spec.hi, 27000);
  assert.equal(by.pps_rdy_spec.penalty, 0);
  for (const n of [false, true]) {
    const html = clean(R.specReportHtml(d, { tier: "qr", narrow: n, focus: n ? "pps_ps_rdy" : undefined }));
    if (n) assert.match(html, /The USB PD spec figure is 25 ms/);   // narrow: the why opens with the row
    if (!n) assert.match(html, /The USB PD spec figure is 25 ms \(4\.5\.2\.1\)\. The USB-IF source test allows 325 ms\./);
    assert.match(html, /data-ck="pps_rdy_spec"[^]*?NOTE/);
  }
  const oh7 = readFileSync(new URL("./fixtures/pdspec/tool_v7_gold_pre_p61.hex", import.meta.url), "utf8").replace(/\s+/g, "");
  const old = P.decodePdSpecRecord(Uint8Array.from(Buffer.from(oh7, "hex")));
  const o = Object.fromEntries(old.checks.map((c) => [c.key, c]));
  assert.equal(o.pps_ps_rdy.verdict, "fail");
  assert.equal(o.pps_ps_rdy.fails, 16);
  assert.ok(!o.pps_rdy_spec || o.pps_rdy_spec.verdict === "pending");
  const oh = clean(R.specReportHtml(old, { tier: "qr" }));
  assert.match(oh, /This run judged small steps at the USB PD spec figure, 25 ms \+ 2 ms\. The USB-IF source test allows 325 ms\./);
  assert.doesNotMatch(oh, /The USB PD spec figure is 25 ms/);
});

// The probe lists (tests/fixtures/pdspec/tool_v7_lists.hex, tests/test_spec_record.cpp): the toggle map and the up/down spans get a
// section after the matrix, each row named by its APDO and window, the counts past the caps as "+N more".
test("PD Spec: the probe lists render with their overflow counts", () => {
  const h = readFileSync(new URL("./fixtures/pdspec/tool_v7_lists.hex", import.meta.url), "utf8").split("\n")[0];
  const d = P.decodePdSpecRecord(Uint8Array.from(Buffer.from(h, "hex")));
  const rd = Rec.read(link("pdspec_v7_lists"));   // the results page's path: a link, records.js, pdspec.js
  assert.equal(rd.kind, "pdspec");
  assert.deepEqual(rd.data.probe_lists, d.probe_lists);
  for (const n of [false, true]) {
    const html = clean(R.specReportHtml(rd.data, { tier: "qr", narrow: n }));
    assert.match(html, /Toggles and up\/down/);
    assert.match(html, /5 toggles, 3 spans/);
    assert.match(html, /APDO 5 7\.98-8\.02 V/);
    assert.match(html, /toggling, 40 mV at 8\.00 V, off in 2 of 3 looks/);
    assert.match(html, /up leg 90 mV high, 1 level</);
    assert.match(html, /\+2 more/);
    assert.match(html, /\+1 more/);
  }
});

// ---- the runs a list change split one START into: two real blobs from the firmware's session ----
const seg = (n) => Uint8Array.from(readFileSync(new URL("./fixtures/pdspec_seg" + n + ".hex", import.meta.url), "utf8").replace(/\s+/g, "").match(/../g).map((x) => parseInt(x, 16)));
test("a run that ended on a list change reads as a segment, not a stop; the merged view lists both", () => {
  const a = P.decodePdSpecBlob(seg(0)), b = P.decodePdSpecBlob(seg(1));
  assert.equal(a.stop, "done");
  assert.equal(a.segment.continues, true);
  assert.equal(a.segment.act, "Request");
  assert.equal(a.caps_change.cont, true);
  assert.equal(a.segment.next_id, b.segment.list_id);
  assert.equal(b.segment.continues, false);
  assert.equal(a.probe_lists, undefined);   // the header-only list that carries the tag is no list
  for (const n of [false, true]) {
    const one = clean(R.specReportHtml(a, { tier: "full", narrow: n }));
    assert.match(one, /LIST CHANGED/);
    assert.doesNotMatch(one, /STOPPED/);
  }
  const m = P.pdSpecMerge([b, a]);
  assert.equal(m.lists.length, 2);
  assert.equal(m.lists[0].why, "voltage");
  assert.equal(m.tally.fail, Math.max(a.tally.fail, b.tally.fail));
  m.checks.forEach((c, i) => assert.equal(c.n, a.checks[i].n + b.checks[i].n));
  for (const n of [false, true]) {
    const html = clean(R.specReportHtml(m, { tier: "full", narrow: n }));
    assert.match(html, /Source lists/);
    if (!n) assert.match(html, /after \d+(\.\d)? s, after the K2(&#39;|')s Request/);
  }
  assert.equal(P.pdSpecMerge([a]), a);
});

test("a presentation pass reads from its tag: next, same list as an earlier one, merged with the pass before", () => {
  const raw = Array.from(seg(1));
  const g = raw.length - 17;
  raw[g] = 2 | 4; raw[g + 2] = 1;
  const b = P.decodePdSpecBlob(Uint8Array.from(raw));
  assert.equal(b.segment.next_pass, true);
  assert.equal(b.segment.same, true);
  assert.equal(b.segment.pass, 1);
  const first = P.decodePdSpecBlob(seg(1));
  first.segment.index = 0;
  const m = P.pdSpecMerge([first, b]);
  assert.equal(m.lists[1].pass, 1);
  assert.equal(m.lists[1].same, true);
  for (const n of [false, true]) {
    const html = clean(R.specReportHtml(m, { tier: "full", narrow: n }));
    assert.match(html, /same list as an earlier presentation/);
  }
});
