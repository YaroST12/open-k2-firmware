// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Node tests for the dashboard's tool clients in tools/web/k2proto.js: report-card rename/delete, the Black Box live read,
// the lab hand-back and Apple readout, and the PD Spec Check (status, start, stop, blob). Byte vectors follow
// include/k2/core/remote_proto.hpp and tools/k2_remote.py. Run: node --test tests/test_k2tools.mjs
import test from "node:test";
import assert from "node:assert/strict";
import { createRequire } from "node:module";
import { readFileSync } from "node:fs";
import { spawnSync } from "node:child_process";
import { fileURLToPath } from "node:url";
import path from "node:path";

const require = createRequire(import.meta.url);
const here = path.dirname(fileURLToPath(import.meta.url));
const P = require("../tools/web/k2proto.js");

const pad64 = (bytes) => { const o = new Uint8Array(64); o.set(bytes); return o; };
const rsp = (cmd, seq, status, payload = []) => pad64([0xA6, 0x4B, cmd, seq, status, payload.length, ...payload]);
function rig(replies) {
  const sent = [];
  const link = new P.Link({
    send: async (f) => {
      sent.push(f);
      for (const r of replies(f, sent.length) || []) setImmediate(() => link.feed(r));
    },
  }, { timeoutMs: 0, streamTimeoutMs: 0, busyPollMs: 5 });
  return { link, sent, remote: new P.K2Remote(link) };
}
const body = (f) => Array.from(f.slice(5, 5 + f[4]));
const le32 = (v) => [v & 255, (v >> 8) & 255, (v >> 16) & 255, (v >>> 24) & 255];

// ---- report cards: rename and delete ----------------------------------------------------------------

test("cards: rename sends [2, no lo, no hi, name] and returns true", async () => {
  const { remote, sent } = rig((f) => [rsp(0x62, f[3], 0, [0])]);
  assert.equal(await remote.cardsRename(0x0103, "Desk 65W"), true);
  assert.deepEqual(body(sent[0]), [2, 3, 1, ...Array.from("Desk 65W", (c) => c.charCodeAt(0))]);
});

test("pdspec: the fixed set and PPS rules over a list are the engine's (caps_lists.tsv, written by test_pdspec_plan from caps_rules)", () => {
  const rows = readFileSync(path.join(here, "fixtures/pdspec/caps_lists.tsv"), "utf8").split("\n").filter((l) => l).map((l) => l.split("\t"));
  assert.ok(rows.length > 5000);
  for (const [w, pdp, c5, heard, ...want] of rows) {
    const r = P.pdSpecCapsRules(w.split(",").map((x) => parseInt(x, 16)), { pdp_w: +pdp, cable5: c5 === "1", heard: +heard });
    assert.deepEqual([r.fixed.bits, r.fixed.a, r.fixed.b, r.pps.bits, r.pps.a, r.pps.b, r.pps.skip ? 1 : 0], want.map(Number), [w, pdp, c5, heard].join(" "));
  }
});

test("pdspec: a stored run's list is judged again with the rules added since; a list that does not give back its bits is left alone", () => {
  // 5 V 3 A, 9 V 3 A (27 W), 12 V 2 A (24 W): the run kept "12V out of spec" (8, a note); 9 V gives more power than 12 V (R3.2 3.2.1, 128)
  const w = [0x0A01912C, 0x0002D12C, 0x0003C0C8];
  const run = (fixed) => ({ version: 3, meta: { cable: 0 }, tally: { pass: 0, fail: 0, skip: 0, unverified: 0 }, groups: null, checks: [
    { key: "pdo_order", verdict: "pass", n: 1, worst: 0, b: 0x32, weight: 3, penalty: 0, fails: 0 },
    { key: "pdp_fixed", label: "Fixed per PDP", unit: "count", verdict: "unverified", n: 1, worst: fixed, lo: 27, a: 3, b: 12, weight: 3, penalty: 0, fails: 0, text: "12V out of spec" }] });
  const a = P.pdSpecRejudgeRun(run(8), w), f = a.checks[1];
  assert.deepEqual([f.worst, f.a, f.b, f.verdict, f.penalty, f.text, a.tally.fail], [8 | 128, 3, 12, "fail", 3, undefined, 1]);
  assert.equal(P.pdSpecRejudgeRun(run(8)).checks[1].verdict, "unverified");   // no list: the kept bits only
  assert.equal(P.pdSpecRejudgeRun(run(2), w).checks[1].worst, 2);             // the list does not give back the kept bits: as kept
});

test("pdspec: the word verdicts are the engine's (word_verdicts.tsv, written by test_pdspec_plan from result.hpp word_fail_bits)", () => {
  const rows = readFileSync(path.join(here, "fixtures/pdspec/word_verdicts.tsv"), "utf8").split("\n").filter((l) => l).map((l) => l.split("\t").map(Number));
  const keys = ["pdo_order", "pdp_fixed", "pdp_avs", "pdp_pps", "pdp_epr"];
  assert.ok(rows.length > 50);
  for (const [i, heard, ns, legacy, mask] of rows) {
    const every = i === 0 ? P.PDSPEC_ORDER_REVS.reduce((m, x) => m | x[0], 0) : P.PDSPEC_CAPS_WORDS.filter((w) => w[0] === keys[i]).reduce((m, w) => m | w[1], 0);
    assert.equal(P.pdSpecWordFailBits(keys[i], ns ? every : every & ~16, heard, !!legacy), mask, [i, heard, ns, legacy].join());
  }
  // a stored cell judged again: "needs #" (fixed current) is an R2.0 rule, a fail on an R3.1 source, a note with no claim known
  const cells = [{ key: "pdo_order", verdict: "pass", n: 1, worst: 0, b: 0x31, fails: 0 }, { key: "pdp_fixed", verdict: "unverified", n: 1, worst: 2, fails: 0, weight: 3, penalty: 0 }];
  assert.deepEqual(P.pdSpecRejudge(cells), { code: 0x31, from: "revision", header: 0, legacy: false, answer: 0x31 });
  assert.deepEqual([cells[1].verdict, cells[1].fails, cells[1].penalty], ["fail", 1, 3]);
  cells[0].b = 0;
  P.pdSpecRejudge(cells);
  assert.equal(cells[1].verdict, "unverified");
  // the header's claim: R3.0 (order lo since the claim, else the record's revision byte), an R2.0 rule fails there
  assert.equal(P.pdSpecRejudge(cells, 0x30).from, "header");
  assert.equal(cells[1].verdict, "fail");
  cells[1].worst = 1;   // "no # fixed" on a run from before the claim: computed by R3.2's Max PDP basis, a note at a header claim
  P.pdSpecRejudge(cells, 0x30);
  assert.equal(cells[1].verdict, "unverified");
  cells[0].lo = 0x30;   // the same bit on a run since the claim: computed at R3.0, a fail
  P.pdSpecRejudge(cells, 0x30);
  assert.equal(cells[1].verdict, "fail");
  const s = P.pdSpecClaimSum(cells, P.pdSpecClaim(cells, 0x30));
  assert.equal(s.text, "Claims R3.0 (header): 1 of R3.0's rules missed, first: Fixed per PDP: no ?V fixed");
  // a Revision answer that disagrees with the header: the answer is the claim, and the line says so
  cells[0].b = 0x31; cells[0].lo = 0x20;
  assert.equal(P.pdSpecClaimSum(cells, P.pdSpecClaim(cells, 0x20)).head, "Claims R3.1 (Revision; header says R2.0)");
  // an EPR list read raises a header's (or an older answer's) claim to R3.1: kept in lo (0x100) on new runs, else an EPR check measured
  cells[0].b = 0; cells[0].lo = 0x130;
  assert.equal(P.pdSpecClaimSum(cells, P.pdSpecClaim(cells, 0)).head, "Claims R3.1 (EPR; header says R3.0)");
  cells[0].lo = 0; cells[0].b = 0x30;
  cells.push({ key: "epr_keepalive", verdict: "pass", n: 1, worst: 100, fails: 0 });
  assert.equal(P.pdSpecClaimSum(cells, P.pdSpecClaim(cells, 0)).head, "Claims R3.1 (EPR; Revision says R3.0)");
});

test("pdspec: the claim line is the K2's (claim_sums.tsv, written by test_spec_tool from spec_tool.hpp claim_sum)", () => {
  const rows = readFileSync(path.join(here, "fixtures/pdspec/claim_sums.tsv"), "utf8").split("\n").filter((l) => l).map((l) => l.split("\t").map(Number));
  const keys = ["pdo_order", "pdp_fixed", "pdp_avs", "pdp_pps", "pdp_epr"], V = ["pending", "pass", "fail", "skip", "unverified"];
  assert.ok(rows.length > 50);
  for (const r of rows) {
    const [b, lo, meta] = r, cells = keys.map((key, i) => {
      const [v, , value] = r.slice(3 + 3 * i, 6 + 3 * i);
      return { key, verdict: V[v] || "?", skip: v === 3 ? "skipped" : null, n: v === 3 ? 0 : 1, worst: value, b: 0 };
    });
    const [code, from, legacy, disagree, missed, first, firstBit, judged, skip] = r.slice(18);
    const s = P.pdSpecClaimSum(cells, P.pdSpecClaimOf(b, lo, meta, P.pdSpecEprSeen(cells)));
    const why = r.slice(0, 3).join() + " " + r.slice(3, 18).join();
    if (!code) { assert.equal(s, null, why); continue; }
    assert.deepEqual([s.code, s.from, s.legacy, s.disagree, s.missed, s.first_key, s.first_bit, s.caps_judged, !!s.caps_skip],
      [code, ["", "header", "revision", "epr"][from], !!legacy, !!disagree, missed, keys[first] || null, firstBit, judged, !!skip], why);
  }
});

test("cards: rename checks the name before it sends anything", async () => {
  const { remote, sent } = rig(() => []);
  for (const bad of ["", "x".repeat(21), "tab\there", "Zażółć"]) {
    await assert.rejects(() => remote.cardsRename(3, bad), /A name is 1 to 20 characters/);
  }
  assert.equal(sent.length, 0);
});

test("cards: rename refused while a charger test runs says so", async () => {
  const { remote } = rig((f) => [rsp(0x62, f[3], 0, [5])]);
  await assert.rejects(() => remote.cardsRename(3, "Desk"), /cards rename: a charger test is running/);
});

test("cards: delete sends the confirm byte and names a missing card", async () => {
  const a = rig((f) => [rsp(0x62, f[3], 0, [0])]);
  assert.equal(await a.remote.cardsDelete(7), true);
  assert.deepEqual(body(a.sent[0]), [3, 7, 0, 1]);
  const b = rig((f) => [rsp(0x62, f[3], 0, [2])]);
  await assert.rejects(() => b.remote.cardsDelete(9), /cards delete: not found/);
});

// ---- Black Box live read ----------------------------------------------------------------------------

// Records: len type ts(4) payload. A TX GoodCRC (type 3, header 0x0001) and an RX Source_Capabilities (type 1: token, header, 1 PDO, crc).
const rec = (type, ts, pl) => [6 + pl.length, type, ...le32(ts), ...pl];
const RECS = [
  ...rec(3, 1000, [0x01, 0x00]),
  ...rec(1, 3500, [0xE0, 0x61, 0x11, 0x2C, 0x91, 0x01, 0x27, 0, 0, 0, 0]),
  ...rec(12, 4000, [0x88, 0x13, 0x2C, 0x01]),
];

test("blackbox: read without a cursor sends [0]; with one, the cursor LE", async () => {
  const a = rig((f) => [rsp(0x70, f[3], 0, [0, ...le32(5), ...le32(9)])]);
  await a.remote.blackboxRead();
  assert.deepEqual(body(a.sent[0]), [0]);
  await a.remote.blackboxRead(0x01020304);
  assert.deepEqual(body(a.sent[1]), [0, 4, 3, 2, 1]);
});

test("blackbox: read decodes flags, next, head and the records", async () => {
  const { remote } = rig((f) => [rsp(0x70, f[3], 0, [0b101, ...le32(77), ...le32(99), ...RECS])]);
  const r = await remote.blackboxRead(10);
  assert.deepEqual([r.next, r.head, r.overwritten, r.frozen, r.rebooted], [77, 99, true, false, true]);
  assert.equal(r.events.length, 3);
  assert.equal(r.events[0].name, "GoodCRC");
  assert.equal(r.events[1].name, "Source_Capabilities");
  assert.deepEqual([r.events[2].kind, r.events[2].mv, r.events[2].ma], ["vbus", 5000, 300]);
});

test("blackbox: a reply shorter than its header is a frame error", async () => {
  const { remote } = rig((f) => [rsp(0x70, f[3], 0, [0, 1, 2])]);
  await assert.rejects(() => remote.blackboxRead(), /too short/);
});

test("bbMessageRows: PD messages only, GoodCRC dropped, last N, with arrows and times", () => {
  const events = P.parseBbRecords(Uint8Array.from(RECS));
  const rows = P.bbMessageRows(events, { max: 5 });
  assert.equal(rows.length, 1);
  assert.deepEqual([rows[0].dir, rows[0].name, rows[0].objects.length], ["rx", "Source_Capabilities", 1]);
  assert.equal(P.bbMessageRows(events, { max: 5, goodCrc: true }).length, 2);
  assert.equal(P.bbMessageRows(events, { max: 1, goodCrc: true })[0].name, "Source_Capabilities");
  assert.deepEqual(P.bbMessageRows([], {}), []);
});

// ---- lab hand-back ----------------------------------------------------------------------------------

test("handback: without confirm sends nothing in the payload, with it [1]", async () => {
  const a = rig((f) => [rsp(0x49, f[3], 0, [2])]);
  const v = await a.remote.pdHandback(false);
  assert.deepEqual(body(a.sent[0]), []);
  assert.deepEqual([v.verdict, v.text, v.allowed], [2, "confirm needed", false]);
  const b = rig((f) => [rsp(0x49, f[3], 0, [0])]);
  const w = await b.remote.pdHandback(true);
  assert.deepEqual(body(b.sent[0]), [1]);
  assert.deepEqual([w.text, w.allowed], ["allowed", true]);
});

test("handback: every verdict has a name and an unknown one is shown as a number", () => {
  assert.deepEqual(P.HANDBACK_VERDICTS, ["allowed", "charger test running", "confirm needed", "not inline", "no contract owned",
    "far sink Request seen this attach", "already handed back this attach"]);
  assert.equal(P.handbackText(9), "verdict 9");
});

// ---- lab Apple readout ------------------------------------------------------------------------------

const cs = (s) => [...Array.from(s, (c) => c.charCodeAt(0)), 0];

test("apple read: arm, then header and the six fields", async () => {
  const fields = ["Apple Inc.", "Charger", "1.2.3", "A1", "00", "SN0001"];
  const { remote, sent } = rig((f) => {
    const b = body(f);
    if (b[0] === 1) return [rsp(0x4A, f[3], 0, [1, 0, 0, 0, 6])];
    if (b[1] === 0) return [rsp(0x4A, f[3], 0, [1, 1, 12, 6, 6])];
    return [rsp(0x4A, f[3], 0, [b[1], ...cs(fields[b[1] - 1])])];
  });
  const r = await remote.appleRead(true);
  assert.deepEqual(sent.map(body), [[1], [0, 0], [0, 1], [0, 2], [0, 3], [0, 4], [0, 5], [0, 6]]);
  assert.deepEqual([r.armed, r.why, r.reads, r.ok], [true, "done", 12, 6]);
  assert.deepEqual([r.maker, r.product, r.fw, r.hw, r.field90, r.serial], fields);
});

test("apple read: status only does not arm; a refusal is named", async () => {
  const a = rig((f) => [rsp(0x4A, f[3], 0, [0, 0, 0, 0, 0])]);
  const r = await a.remote.appleRead(false);
  assert.deepEqual(body(a.sent[0]), [0, 0]);
  assert.equal(r.armed, false);
  assert.equal(a.sent.length, 1);   // nothing armed: no field reads
  const b = rig((f) => [rsp(0x4A, f[3], 3, [3])]);
  await assert.rejects(() => b.remote.appleRead(true), /apple read refused: not partner/);
});

// ---- PD Spec Check ----------------------------------------------------------------------------------

test("pdspec: the 17-byte status block", () => {
  const p = Uint8Array.from([1, 0, 0, 2, 4, 9, 0x3F, 3, 12, 1, 1, ...[0x2C, 0x01], ...[0x5A, 0x00], ...[0x40, 0x03]]);
  const s = P.decodePdSpecStatus(p);
  assert.deepEqual([s.state, s.stop, s.start, s.family, s.item, s.items, s.families], ["running", "running", "ok", "PPS timeout", 4, 9, 0x3F]);
  assert.deepEqual([s.fails, s.passes, s.skips, s.release_unconfirmed, s.score, s.elapsed_s, s.blob_len], [3, 12, 1, true, 300, 90, 832]);
  assert.equal(s.families_text, "Transitions, PPS/AVS, PPS timeout, EPR timeout, Hard Reset, Detach");
  assert.deepEqual([s.reattach, s.cable_refusal], [false, null]);
  p[2] = 8; p[10] = 8 | 2 << 4;   // refused after the re-attach: the Ra still saw a contract
  const r = P.decodePdSpecStatus(p);
  assert.deepEqual([r.start, r.reattach, r.cable_refusal], ["cable not presented", true, "contract"]);
  assert.throws(() => P.decodePdSpecStatus(new Uint8Array(16)), /too short/);
  // bit1 of flags on an idle block: the START is waiting for the charger (reads "waiting", not a reboot)
  const w = P.decodePdSpecStatus(Uint8Array.from([0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0]));
  assert.equal(w.state, "waiting");
  assert.equal(P.decodePdSpecStatus(Uint8Array.from([1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0])).state, "running");
  // flags 6 (waiting + held) on an idle block: the START is held at the list warning
  assert.equal(P.decodePdSpecStatus(Uint8Array.from([0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 6, 0, 0, 0, 0, 0, 0])).state, "listwarn");
  // byte 19 (newer firmware): bit0 chained, bits1-3 the charger test's Then PD Spec outcome; null on a 19-byte block
  const old = P.decodePdSpecStatus(new Uint8Array(19));
  assert.deepEqual([old.chained, old.chain], [null, null]);
  const ch = new Uint8Array(20); ch[19] = 1 | 2 << 1;
  assert.deepEqual([P.decodePdSpecStatus(ch).chained, P.decodePdSpecStatus(ch).chain], [true, "started"]);
  ch[19] = 5 << 1;
  assert.deepEqual([P.decodePdSpecStatus(ch).chained, P.decodePdSpecStatus(ch).chain], [false, "cancelled"]);
});

test("pdspec: start needs confirm, sends op families flags; stop and status are single ops", async () => {
  const st = [0, 0, 0, 0, 0, 0, 0x3F, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0];
  const { remote, sent } = rig((f) => [rsp(0x5A, f[3], 0, st)]);
  await assert.rejects(() => remote.pdSpecStart(0x05, false), /confirm/);
  assert.equal(sent.length, 0);
  await assert.rejects(() => remote.pdSpecStart(0x2000, true), /families/);
  await remote.pdSpecStart(0x05, true);
  await remote.pdSpecStart(0, true);
  await remote.pdSpecStart(0x02, true, true);      // PPS 20 mV over the whole window: flags bit 1 (kPdSpecFlagFull20)
  await remote.pdSpecStart(0x9FFF, true, false, 3);   // the wide form: families lo, flags, families hi, cable
  await remote.pdSpecStart(0, true, false, 2);
  await remote.pdSpecStop();
  await remote.pdSpecStatus();
  assert.deepEqual(sent.map(body), [[1, 5, 1], [1, 0, 1], [1, 2, 3], [1, 0xFF, 1, 0x9F, 3], [1, 0, 1, 0, 2], [3], [0]]);
});

test("pdspec: start reports a refusal that rides in the status block", async () => {
  const { remote } = rig((f) => [rsp(0x5A, f[3], 0, [0, 0, 2, 0, 0, 0, 0x3F, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0])]);
  const s = await remote.pdSpecStart(0, true);
  assert.equal(s.start, "no PD source");
});

// A blob with one transition and its records, the layout of tools/pdspec_blob.py: PSC1 (21 checks, 14-byte PPS points) or PSC2
// (n_checks, caps note and options in the header, 28-byte programmable passes).
const u16 = (v) => [v & 255, (v >> 8) & 255];
function makeBlob(version = 2) {
  const T = version === 1 ? P.PDSPEC_CHECKS.slice(0, 21) : version === 2 ? P.PDSPEC_CHECKS.slice(0, 41) : P.PDSPEC_CHECKS, n = T.length;
  const out = [];
  const i32 = (v) => le32(v | 0);
  const nRec = version === 1 ? 1 : 3;
  out.push(...Array.from("PSC" + version, (c) => c.charCodeAt(0)), 2, 1, 1, nRec, ...u16(700), ...u16(95), 1,
    version === 1 ? 0 : n, version === 1 ? 0 : 1, version === 1 ? 0 : 1);
  // PSC3: families 0x9FFF (all), cable EPR 50V 5A, revision 3.2, 2 notes, one spare byte
  if (version === 3) out.push(...u16(0x9FFF), 4, 100, 50, 0x32, 2, 0);
  T.forEach((d, k) => {
    const verdict = k === 0 ? 1 : k === 1 ? 2 : k === 11 ? 4 : 3;       // pass, fail, unverified, skip
    const skip = verdict === 3 ? 3 : 0;
    // accept_time's worst came from a PPS move (APDO 6, 100 mV class, down to 10.6 V), ps_rdy_time's from a fixed pair
    const a = k === 0 ? 0x96 : k === 1 ? 2 : 0, b = k === 0 ? 106 : k === 1 ? 3 : 0;
    out.push(verdict, skip, a, b, ...u16(verdict === 3 ? 0 : 4), ...u16(k === 1 ? 1 : 0),
      ...i32(k === 0 ? 20000 : 31000), ...i32(0), ...i32(k === 0 ? 25000 : 30000));
  });
  out.push(...le32(2900), ...le32(5500), ...le32(5000 | (123 << 16)), ...le32(80 | (700 << 16)), ...le32(150 | (5000 << 16)),
    ...le32(40 | (900 << 16)), ...le32(4), ...le32(0));
  out.push(1, 3, 1, 0, ...u16(150), ...u16(80), ...u16(300), ...u16(0), ...u16(5000), ...u16(5600), ...u16(9000), ...u16(2));
  if (version === 1) {
    out.push(2, 5, 0, 1, ...u16(9000), ...u16(0xFFFE), ...u16(0xFFEC), ...u16(40), ...u16(35));
  } else {
    const s16 = (v) => u16(v & 0xFFFF);
    // pos cls steps lo hi band psrdy err dmin over out | fails band rdy mono acc over out | status pad
    out.push(6, 1, ...u16(154), ...u16(3300), ...u16(11000), ...u16(21), ...u16(309), ...s16(17), ...s16(98), ...s16(-140), ...u16(0),
      0, 11, 0, 0, 0, 0, 0, 1);
    out.push(6, 0, ...u16(60), ...u16(3300), ...u16(11000), ...u16(80), ...u16(255), ...s16(-17), ...s16(17), ...s16(-144), ...u16(0),
      0, 1, 0, 0, 0, 0, 0x06, 0);
    out.push(7, 0x83, ...u16(2), ...u16(9000), ...u16(20000), ...u16(0xFFFF), ...u16(1000), ...s16(-5), ...s16(0x7FFF), ...s16(-0x7FFF),
      ...u16(20), 1, 0, 0, 0, 0, 1, 0, 0);
  }
  return { blob: Uint8Array.from(out), n };
}

test("pdspec: a PSC2 blob decodes to the header, checks, timers, transitions and programmable passes", () => {
  const { blob, n } = makeBlob();
  const r = P.decodePdSpecBlob(blob);
  assert.deepEqual([r.version, r.state, r.stop, r.score, r.elapsed_s, r.release_unconfirmed], [2, "finished", "done", 700, 95, true]);
  assert.deepEqual([r.caps_note, r.full20], ["PPS without AVS: allowed before PD R3.3", true]);
  assert.equal("phone" in r, false);   // additive: only a phone-preset run has the key
  const ph = Uint8Array.from(blob); ph[15] |= 4;
  assert.equal(P.decodePdSpecBlob(ph).phone, true);
  assert.equal(r.checks.length, n);
  assert.equal(n, 41);
  assert.deepEqual([r.checks[0].key, r.checks[0].verdict, r.checks[0].worst, r.checks[0].hi], ["accept_time", "pass", 20000, 25000]);
  assert.deepEqual([r.checks[1].verdict, r.checks[1].fails, r.checks[1].penalty], ["fail", 1, 2]);   // ps_rdy_time weight 2
  assert.deepEqual([r.checks[11].verdict, r.checks[11].penalty], ["unverified", 0]);                 // inferred: no penalty
  assert.deepEqual([r.checks[2].verdict, r.checks[2].skip, r.checks[2].worst], ["skip", "no PPS", null]);
  assert.deepEqual(r.tally, { pass: 1, fail: 1, skip: n - 3, unverified: 1 });
  assert.equal(r.timers.pps_ka_ms, 2900);
  assert.deepEqual([r.timers.hr_from_mv, r.timers.hr_off_ms, r.timers.hr_dark_ms, r.timers.hr_on_ms], [5000, 123, 80, 700]);
  assert.equal(r.transitions[0].accept_ms, 15);
  assert.deepEqual([r.transitions[0].from, r.transitions[0].to, r.transitions[0].gap_ms, r.transitions[0].final_mv], [1, 3, 2, 9000]);
  assert.deepEqual(r.pps, []);
  assert.equal(r.passes.length, 3);
  const [p100, p20, slams] = r.passes;
  assert.deepEqual([p100.pos, p100.kind, p100.class, p100.step, p100.lo_mv, p100.hi_mv, p100.steps], [6, "pps", 1, "100 mV", 3300, 11000, 154]);
  assert.deepEqual([p100.band_ms, p100.psrdy_ms, p100.worst_err_mv, p100.min_delta_mv, p100.over_mv, p100.out_ms], [2.1, 30.9, 17, 98, -140, 0]);
  assert.deepEqual(p100.fails, { band: 0, ps_rdy: 11, monotonic: 0, accuracy: 0, overshoot: 0, transient: 0 });
  assert.equal(p100.status_text, "clean");
  assert.deepEqual([p100.track, p20.track, slams.track], [true, false, false]);
  assert.deepEqual([p20.step, p20.status, p20.status_text], ["20 mV", 6, "no answer, voltage"]);
  assert.deepEqual([slams.kind, slams.class, slams.step, slams.band_ms, slams.min_delta_mv, slams.over_mv, slams.status_text],
    ["avs", 3, "slams", null, null, null, null]);
  assert.deepEqual([slams.fails.band, slams.fails.transient], [1, 1]);
});

test("pdspec: a PSC3 blob carries the families, cable, revision, notes and one summary per group", () => {
  const { blob, n } = makeBlob(3);
  assert.equal(n, 72);
  const r = P.decodePdSpecBlob(blob);
  assert.deepEqual([r.version, r.checks.length, r.passes.length, r.caps_note, r.full20], [3, 72, 3, "PPS without AVS: allowed before PD R3.3", true]);
  assert.deepEqual(r.meta, { families: 0x9FFF, families_text: "all", cable: 4, cable_ma: 5000, cable_mv: 50000, cable_text: "EPR 50V 5A (5 A, 50 V)",
                             revision: 0x32, revision_text: "3.2", notes: 2 });
  assert.deepEqual(r.checks[47].key, "eavs_track");
  assert.equal(r.groups.length, 9);   // one per key family
  assert.deepEqual(r.groups.map((g) => g.group), ["Offers and power", "Fixed timing", "Fixed levels", "PPS", "AVS", "EPR AVS", "Resets and detach", "Timeouts", "Protocol answers"]);
  // the fixture marks accept_time (T) a pass, ps_rdy_time (T) a fail, pps_settle (P) unverified; the rest skip
  const [caps, fixed, , pps] = r.groups;
  assert.deepEqual([caps.pass, caps.fail, caps.skip, caps.notes, caps.worst], [0, 0, 5, 0, null]);
  assert.deepEqual([fixed.pass, fixed.fail, fixed.penalty, fixed.fails_total, fixed.worst.key], [1, 1, 2, 1, "ps_rdy_time"]);
  assert.equal(pps.unverified, 1);
  assert.equal(r.groups.reduce((s, g) => s + g.pass + g.fail + g.skip + g.unverified, 0), 72);
  // an EPR AVS check names its APDO move like an AVS one
  assert.equal(P.pdSpecAt({ key: "eavs_band", a: 0x96, b: 106 }, 41, 3, r.passes), "APDO 6 500 mV down to 10.6 V");
  // a mask without bit 15 is an old unit mask: PPS carried AVS, every caps family ran
  assert.equal(P.pdSpecFamText(0x3F), "all");
  assert.equal(P.pdSpecFamText(0x8001), "Fixed steps");
  assert.equal(P.pdSpecFamText(0x8000 | 0xC0), "AVS walk, EPR AVS walk");
});

test("pdspec: the caps split by revision is the engine's (caps_families.tsv, written by test_pdspec_plan from result.hpp caps_split)", () => {
  const rows = readFileSync(path.join(here, "fixtures/pdspec/caps_families.tsv"), "utf8").split("\n").filter((l) => l).map((l) => l.split("\t").map(Number));
  const keys = ["pdp_fixed", "pdp_avs", "pdp_pps", "pdp_epr"];
  assert.ok(rows.length > 2000);
  for (const [i, bits, heard, fail, note] of rows) assert.deepEqual(P.pdSpecCapsSplit(keys[i], bits, heard), { fail, note }, [i, bits, heard].join());
  // the decode attaches the families: the PDO order apart, then R2.0 .. R3.3, a selected flag from the run's mask
  const r = P.decodePdSpecBlob(makeBlob(3).blob);
  assert.deepEqual(r.caps_families.map((f) => f.name), ["Caps order", "Caps R2.0", "Caps R3.0", "Caps R3.1", "Caps R3.2", "Caps R3.3"]);
  assert.ok(r.caps_families.every((f) => f.selected && f.fail === 0 && f.notes === 0 && f.worst === null));
  const pps = (verdict) => ({ key: "pdp_pps", label: "PPS per PDP", unit: "count", verdict, worst: 4, b: 0 });
  const fixed = { key: "pdp_fixed", label: "Fixed per PDP", unit: "count", verdict: "pass", worst: 8 };
  // R3.2 source: no SPR AVS is an R3.3 rule (a note), an out of spec fixed offer a note at every revision (filed with R3.2)
  const order = (rev) => ({ key: "pdo_order", label: "PDO order", unit: "count", verdict: "pass", worst: 0, b: rev });   // the Revision answer
  const f = P.pdSpecCapsFamilies([order(0x32), pps("pass"), fixed], { revision: 0x32, families: 0x8000 | 0x400 });
  assert.deepEqual(f.map((x) => [x.fail, x.notes, x.selected]), [[0, 0, true], [0, 0, false], [0, 0, false], [0, 0, true], [0, 1, false], [0, 1, false]]);
  // a R3.3 source: the same finding is a fail; a mask without bit 15 selected every caps family
  const g = P.pdSpecCapsFamilies([order(0x33), pps("fail")], { revision: 0x33, families: 0 });
  assert.deepEqual(g.map((x) => x.fail), [0, 0, 0, 0, 0, 1]);
  assert.deepEqual([g[5].worst.text, g.every((x) => x.selected)], ["no SPR AVS", true]);
  // a fail and notes of other revisions in one cell (Baseus 65W strip, cable off): R3.0's worst is its own finding (tests/test_pd_spec.py)
  const h = P.pdSpecCapsFamilies([{ key: "pdo_order", label: "PDO order", unit: "count", verdict: "pass", worst: 0, lo: 48, b: 0, n: 1 },
    { key: "pdp_pps", label: "PPS per PDP", unit: "count", verdict: "fail", worst: 800, lo: 9537, b: 20 }], { revision: 0x30, families: 0x9F00 });
  assert.deepEqual(h.map((x) => [x.fail, x.notes]), [[0, 0], [0, 1], [1, 0], [0, 0], [0, 1], [0, 0]]);
  assert.equal(h[2].worst.text, "no 20V Prog");
});

test("pdspec: the family, cable and tool tables are the firmware's own", () => {
  const res = readFileSync(path.join(here, "../include/k2/pdspec/result.hpp"), "utf8");
  const m = /kFamFixed = 1, kFamPps = 2, kFamPpsTimeout = 4, kFamEprTimeout = 8, kFamReset = 16, kFamDetach = 32,\s*kFamAvs = 64, kFamEprAvs = 128, kFamCaps = 0x1F00, kFamNew = 0x8000;/.exec(res);
  assert.ok(m, "the kFam constants moved: update PDSPEC_FAM_BITS");
  assert.deepEqual(P.PDSPEC_FAM_BITS.map((f) => f[0]), [1, 2, 4, 8, 16, 32, 64, 128, 0x100, 0x200, 0x400, 0x800, 0x1000]);
  assert.match(res, /kCableUnset = 0, kCableOff = 1, kCable3A = 2, kCable5A = 3, kCableEpr = 4, kCableVendor = 5, kCableRefused = 6;/);
  assert.equal(P.PDSPEC_CABLES.length, 7);
  const tool = readFileSync(path.join(here, "../include/k2/chargertest/spec_tool.hpp"), "utf8").replace(/\/\/[^\n]*/g, "");
  const camel = (k) => k.split("_").map((w) => w[0].toUpperCase() + w.slice(1)).join("");
  const enumOf = Object.fromEntries(P.PDSPEC_CHECKS.map((c) => [c.key, camel(c.key).replace(/^Eavs/, "EAvs").replace("Src", "Src").replace("Safe0v", "Safe0V").replace("Ps", "Ps")]));
  const order = /kToolOrder\{([\s\S]*?)\};/.exec(tool)[1].match(/C::(\w+)/g).map((s) => s.slice(3));
  assert.equal(order.length, P.PDSPEC_TOOL_ORDER.length);
  assert.deepEqual(P.PDSPEC_TOOL_ORDER.map((k) => enumOf[k].toLowerCase()), order.map((e) => e.toLowerCase()));
  assert.deepEqual(P.PDSPEC_TOOL_SIZES, /kToolGroupSize\{([^}]*)\}/.exec(tool)[1].split(",").map(Number));
  // the host's names (the run families' own: FAM_BITS), not the K2's shorter Results labels; one per ToolGroup
  assert.equal(P.PDSPEC_TOOL_GROUPS.length, [...tool.matchAll(/case ToolGroup::\w+:\s*return\s*(?:K2_P\()?"([^"]*)"\)?;/g)].length);
  assert.deepEqual(P.PDSPEC_TOOL_GROUPS, ["Caps", "Fixed steps", "PPS walk", "AVS walk", "Timeouts", "Hard Reset", "EPR AVS walk", "Stable levels", "Pass analysis", "Probes"]);
});

test("pdspec: a PSC2 blob saved before the families (the gold fixture) still decodes", () => {
  const gold = Uint8Array.from(Buffer.from(readFileSync(path.join(here, "fixtures/pdspec/psc2_gold.hex"), "utf8").replace(/\s+/g, ""), "hex"));
  const r = P.decodePdSpecBlob(gold);
  assert.deepEqual([r.version, r.meta, r.groups, r.checks.length], [2, null, null, 41]);
});

test("pdspec: a PSC1 blob (21 checks, PPS points) still decodes", () => {
  const { blob } = makeBlob(1);
  const r = P.decodePdSpecBlob(blob);
  assert.deepEqual([r.version, r.caps_note, r.full20, r.checks.length, r.passes.length], [1, null, false, 21, 0]);
  assert.deepEqual([r.pps[0].pos, r.pps[0].set_mv, r.pps[0].worst_err_mv, r.pps[0].min_delta_mv, r.pps[0].max_settle_ms], [2, 9000, -2, -20, 3.5]);
});

test("pdspec: a PDO reads in the words of report_card.pdo_text (tests/test_pd_spec.py holds the same table)", () => {
  const cases = [[0x0001912C, "PD 5V 3A"], [0x0008C1F4, "EPR 28V 5A"], [0xC0DC213C, "PPS 3.3-11V 3A"], [0xE00001F4, "AVS 9-20V 5A"],
                 [0xE004B000, "AVS 9-15V 3A"], [0xD230968C, "AVS 15-28V 5A"], [0x9F40B4C8, "PDO 0x9F40B4C8"]];
  for (const [w, t] of cases) assert.equal(P.pdSpecPdoText(w), t);
  assert.equal(P.pdSpecListText([0x0001912C, 0, 0xE00001F4, 0, 0, 0, 0], false), "1: PD 5V 3A; 3: AVS 9-20V 5A");
  assert.equal(P.pdSpecListText([0x0008C1F4, 0, 0, 0, 0, 0, 0], true), "8: EPR 28V 5A");
  assert.equal(P.pdSpecListText([0, 0, 0, 0, 0, 0, 0], false), "empty");
});

test("pdspec: a stop 'source list changed' blob carries the list-change trailer", () => {
  const { blob } = makeBlob(3);
  assert.equal(P.decodePdSpecBlob(blob).caps_change, null);   // header byte 23 = 0: no trailer
  const le = (v) => [v & 255, (v >>> 8) & 255, (v >>> 16) & 255, (v >>> 24) & 255];
  const old = [0x0001912C, 0x0002D12C, 0xC8DC213C, 0, 0, 0, 0], nw = [0x0001912C, 0x0002D12C, 0x0004B12C, 0x9F40B4C8, 0, 0, 0];
  const trailer = [2, 0, 3, 0, 0, 2, 8, 0, ...le(12500), ...old.flatMap(le), ...nw.flatMap(le)];
  const whole = Uint8Array.from([...blob, ...trailer]);
  whole[23] = 1;
  whole[5] = 10;
  const r = P.decodePdSpecBlob(whole);
  assert.equal(r.stop, "source list changed");
  assert.deepEqual({ ...r.caps_change }, { why: "voltage", fault: null, pos: 3, epr: false, cont: false, family: "Transitions", item: 2, items: 8, at_ms: 12500, old, "new": nw });
  assert.throws(() => P.decodePdSpecBlob(whole.slice(0, whole.length - 1)), /trailer/);
  assert.equal(P.decodePdSpecBlob(Uint8Array.from([...blob, ...trailer])).caps_change, null);   // the flag, not the length, says so
});

test("pdspec: a blob with a wrong magic or a short body is refused", () => {
  assert.throws(() => P.decodePdSpecBlob(Uint8Array.from(Array.from("XXXX00000000000000"), (c) => c.charCodeAt(0))), /PSC1 \/ PSC2 \/ PSC3/);
  const { blob } = makeBlob();
  assert.throws(() => P.decodePdSpecBlob(blob.slice(0, blob.length - 1)), /bytes/);
});

// op 5's reply as tests/test_remote_proto.cpp's dispatcher sends it (tests/test_pd_spec.py decodes the same bytes).
test("pdspec: pdSpecSeen decodes the seen record; null on firmware before op 5", async () => {
  const bytes = [7, 0, 3, 0, 2, 1, 4, 3, 2, 1, 5, 1, 0x0D, 0x0C, 0x0B, 0x0A];
  let status = 0;
  const { remote, sent } = rig((f) => [rsp(0x5A, f[3], status, status ? [] : bytes)]);
  const s = await remote.pdSpecSeen(7);
  assert.deepEqual(body(sent[0]), [5, 7, 0]);
  assert.deepEqual([s.card, s.times, s.boots, s.uptime_s, s.now_boots, s.now_uptime_s, s.boots_ago, s.ago_s], [7, 3, 0x0102, 0x01020304, 0x0105, 0x0A0B0C0D, 3, null]);
  const same = P.decodePdSpecSeen(Uint8Array.from([7, 0, 3, 0, 5, 0, 100, 0, 0, 0, 5, 0, 0x2C, 0x01, 0, 0]));
  assert.deepEqual([same.ago_s, same.boots_ago], [200, null]);
  status = 3;
  assert.equal(await remote.pdSpecSeen(0), null);
});

test("pdspec: pdSpecRead gathers the chunks until the blob is whole", async () => {
  const { blob } = makeBlob(3);
  const { remote, sent } = rig((f) => {
    const off = f[6] | f[7] << 8, n = Math.min(48, blob.length - off);
    return [rsp(0x5A, f[3], 0, [off & 255, off >> 8, blob.length & 255, blob.length >> 8, n, ...blob.slice(off, off + n)])];
  });
  const r = await remote.pdSpecRead();
  assert.equal(r.checks.length, P.PDSPEC_CHECKS.length);
  assert.equal(sent.length, Math.ceil(blob.length / 48));
  assert.deepEqual(body(sent[1]), [2, 48, 0]);
});

// The PD Spec QR record (tests/fixtures/qrshare.tsv rows pdspec / pdspec_v1, the firmware's own bytes): the web decode against the host one.
const qrFix = Object.fromEntries(readFileSync(path.join(here, "fixtures/qrshare.tsv"), "utf8").split("\n").filter((l) => l && !l.startsWith("#"))
  .map((l) => l.split("\t")).map((c) => [c[0], c[3]]));
const havePy = spawnSync("python3", ["-I", "-c", "pass"]).status === 0;
for (const name of ["pdspec", "pdspec_v1", "pdspec_v3"]) {
  test(`pdspec: the QR record ${name} decodes on the web like on the host`, { skip: !havePy }, () => {
    const py = spawnSync("python3", ["-I", "-c",
      "import sys, json; sys.path.insert(0, sys.argv[1]); import pdspec_blob as p; print(json.dumps(p.decode_tool_record(bytes.fromhex(sys.argv[2]))))",
      path.join(here, "../tools"), qrFix[name]], { encoding: "utf8" });
    assert.equal(py.status, 0, py.stderr);
    const want = JSON.parse(py.stdout), got = P.decodePdSpecRecord(Uint8Array.from(Buffer.from(qrFix[name], "hex")));
    assert.deepEqual([got.version, got.end, got.why, got.unconfirmed], [want.version, want.end, want.why, want.unconfirmed]);
    assert.deepEqual(got.meta, want.meta);
    assert.deepEqual(got.tally, want.tally);
    const pick = (c) => ({ key: c.key, verdict: c.verdict, skip: c.skip, n: c.n, fails: c.fails, penalty: c.penalty, worst: c.worst, lo: c.lo, hi: c.hi, a: c.a, b: c.b });
    assert.deepEqual(got.checks.map(pick), want.checks.map(pick));
    assert.deepEqual(got.groups.map((g) => [g.group, g.pass, g.fail, g.skip, g.notes, g.penalty]), want.groups.map((g) => [g.group, g.pass, g.fail, g.skip, g.notes, g.penalty]));
    assert.equal(got.checks.length, 72);
  });
}
// The version 7 record of an engine run (tests/fixtures/pdspec/tool_v7_gold.hex and .tsv, written by tests/test_pdspec_engine.cpp):
// the cells and matrix cells the C++ reader got back, here and in the host decoder.
test("pdspec: the version 7 record decodes like the C++ reader and the host", { skip: !havePy }, () => {
  const hex = readFileSync(path.join(here, "fixtures/pdspec/tool_v7_gold.hex"), "utf8").trim();
  const got = P.decodePdSpecRecord(Uint8Array.from(Buffer.from(hex, "hex")));
  const py = spawnSync("python3", ["-I", "-c",
    "import sys, json; sys.path.insert(0, sys.argv[1]); import pdspec_blob as p; print(json.dumps(p.decode_tool_record(bytes.fromhex(sys.argv[2]))))",
    path.join(here, "../tools"), hex], { encoding: "utf8" });
  assert.equal(py.status, 0, py.stderr);
  const want = JSON.parse(py.stdout);
  assert.deepEqual([got.version, got.seq, got.end, got.unconfirmed], [7, 7, want.end, want.unconfirmed]);
  assert.deepEqual(got.meta, want.meta);
  assert.deepEqual(got.tally, want.tally);
  const pick = (c) => ({ key: c.key, verdict: c.verdict, skip: c.skip, n: c.n, fails: c.fails, worst: c.worst, lo: c.lo, hi: c.hi, a: c.a, b: c.b });
  assert.deepEqual(got.checks.map(pick), want.checks.map(pick));
  assert.deepEqual(got.matrix, want.matrix);
  const byRef = Object.fromEntries(P.PDSPEC_CHECKS.map((d) => [d.ref, d.key]));
  let cells = 0;
  for (const line of readFileSync(path.join(here, "fixtures/pdspec/tool_v7_gold.tsv"), "utf8").split("\n")) {
    const f = line.split(" ");
    if (f[0] === "M") { assert.equal(got.matrix.rows[byRef[f[1]]][+f[2]], P.pdSpecMatrixCell(P.PDSPEC_CHECKS.find((d) => d.ref === f[1]), +f[3]), line); cells++; }
    if (f[0] === "C") assert.equal(got.checks.find((c) => c.key === byRef[f[1]]).fails, +f[3], line);
  }
  assert.ok(cells > 40);
  const rec = Uint8Array.from(Buffer.from(hex, "hex"));
  for (let n = 0; n < rec.length; n++) assert.throws(() => P.decodePdSpecRecord(rec.slice(0, n)), /cut short|past|bytes/, "cut at " + n);
  assert.throws(() => P.decodePdSpecRecord(Uint8Array.from([...rec, 0])), /past its cells/);
});
// tests/fixtures/pdspec/tool_v7_unknown.hex (tests/test_spec_record.cpp): a record with a check id this table lacks, then the same
// record without it. The reader keeps the known cells and matrix and reads past the rest.
test("pdspec: a version 7 record with a newer check decodes like one without it", () => {
  const [newer, plain] = readFileSync(path.join(here, "fixtures/pdspec/tool_v7_unknown.hex"), "utf8").trim().split("\n")
    .map((h) => P.decodePdSpecRecord(Uint8Array.from(Buffer.from(h, "hex"))));
  assert.deepEqual(newer.checks, plain.checks);
  assert.deepEqual(newer.matrix, plain.matrix);
  assert.equal(newer.matrix.rows.accuracy[1], "fail");
});
// tests/fixtures/pdspec/tool_v7_lists.hex (tests/test_spec_record.cpp): a record with the probe lists, then the lists alone (a blob's
// tail after the provenance); fixtures/pdspec_lists_decoded.json is their expected decode, the same for tools/pdspec_blob.py.
test("pdspec: the probe lists decode from a record and from a blob's tail", () => {
  const [rec, lists] = readFileSync(path.join(here, "fixtures/pdspec/tool_v7_lists.hex"), "utf8").trim().split("\n")
    .map((h) => Uint8Array.from(Buffer.from(h, "hex")));
  const want = JSON.parse(readFileSync(path.join(here, "fixtures/pdspec_lists_decoded.json"), "utf8"));
  assert.deepEqual(P.decodePdSpecRecord(rec).probe_lists, want);
  for (let n = 0; n < rec.length; n++) assert.throws(() => P.decodePdSpecRecord(rec.slice(0, n)), /cut short|past|bytes/, "cut at " + n);
  const blob = Uint8Array.from(Buffer.from(readFileSync(path.join(here, "fixtures/pdspec/psc3_fh22_140w.hex"), "utf8").trim(), "hex"));
  assert.equal(P.decodePdSpecBlob(blob).probe_lists, undefined);
  const both = new Uint8Array(blob.length + lists.length);
  both.set(blob); both.set(lists, blob.length);
  assert.deepEqual(P.decodePdSpecBlob(both).probe_lists, want);
});
test("pdspec: a ver 3 QR record carries the true fail counts (a check at 624 fails, not 255)", () => {
  const got = P.decodePdSpecRecord(Uint8Array.from(Buffer.from(qrFix.pdspec_v3, "hex")));
  assert.equal(got.version, 3);
  assert.deepEqual([10, 15, 25, 30].map((i) => got.checks[i].fails), [624, 300, 127, 128]);
  assert.equal(got.checks[10].penalty, got.checks[10].weight * 624);
  const rec = Uint8Array.from(Buffer.from(qrFix.pdspec_v3, "hex"));
  assert.throws(() => P.decodePdSpecRecord(rec.slice(0, rec.length - 1)), /cut short|past/);
});
test("pdspec: a cut or padded QR record is refused", () => {
  const rec = Uint8Array.from(Buffer.from(qrFix.pdspec, "hex"));
  assert.throws(() => P.decodePdSpecRecord(rec.slice(0, 10)), /bytes/);
  for (let n = 0; n < rec.length; n++) assert.throws(() => P.decodePdSpecRecord(rec.slice(0, n)), /cut short|past|bytes/, "cut at " + n);
  assert.throws(() => P.decodePdSpecRecord(Uint8Array.from([...rec, 0])), /past its cells/);
  assert.throws(() => P.decodePdSpecRecord(Uint8Array.from([9, ...rec.slice(1)])), /not a PD Spec record/);
});

test("pdspec: formatting of a check's value, limit and origin", () => {
  const { blob } = makeBlob();
  const r = P.decodePdSpecBlob(blob);
  assert.equal(P.pdSpecValue("us", 15000), "15.0 ms");
  assert.equal(P.pdSpecValue("ms", 2900), "2900 ms");
  assert.equal(P.pdSpecValue("mv", 9000), "9.000 V");
  assert.equal(P.pdSpecValue("count", 3), "3");
  assert.equal(P.pdSpecValue("ms", 99999999), "not seen");
  assert.equal(P.pdSpecValue("ms", null), "-");
  assert.equal(P.pdSpecLimit(r.checks[0]), "<= 25.0 ms");
  assert.equal(P.pdSpecAt(r.checks[1], 1), "PDO 2 to 3");
  // accept_time is shared: a programmable move carries its level in b (33 and up), never a PDO index (tools/pdspec_blob.py fmt_at)
  assert.equal(P.pdSpecAt(r.checks[0], 0, r.version, r.passes), "APDO 6 100 mV down to 10.6 V");
  const k = (key) => P.PDSPEC_CHECKS.findIndex((d) => d.key === key);
  assert.equal(P.pdSpecAt({ key: "pps_band", a: 0x25, b: 50 }, k("pps_band")), "APDO 5 500 mV up to 5.0 V");
  assert.equal(P.pdSpecAt({ key: "avs_band", a: 0x17, b: 180 }, k("avs_band")), "APDO 7 500 mV up to 18.0 V");
  assert.equal(P.pdSpecAt({ key: "accept_time", a: 0x97, b: 180 }, 0, 2, [{ pos: 7, kind: "avs" }]), "APDO 7 500 mV down to 18.0 V");
  assert.equal(P.pdSpecAt({ key: "pps_settle", a: 2, b: 5 }, k("pps_settle"), 1), "APDO 2, point 5");
  // the PPS timeout's finding (pdspec::kKaPpsWithdrawn in b): the source withdrew its PPS until a re-attach
  assert.equal(P.pdSpecAt({ key: "pps_keepalive", a: 6, b: 1 }, k("pps_keepalive")), "PDO 6, PPS withdrawn after timeout until re-attach");
  assert.equal(P.pdSpecAt({ key: "pps_keepalive", a: 6, b: 0 }, k("pps_keepalive")), "PDO 6");
  assert.equal(P.pdSpecAt({ key: "hr_safe0v", a: 0, b: 0 }, k("hr_safe0v")), "the source");
  assert.equal(P.pdSpecAt({ key: "pdo_order", a: 0, b: 0x32 }, k("pdo_order")), "the source, rev 3.2");   // a pass names the revision too
  assert.equal(P.pdSpecAt({ key: "pps_keepalive", a: 6, b: 0 }, k("pps_keepalive")), "PDO 6");
});

test("pdspec: the check table is the firmware's own (result.hpp kDefs and engine.hpp names)", () => {
  const res = readFileSync(path.join(here, "../include/k2/pdspec/result.hpp"), "utf8");
  const rows = /kDefs\{\{([\s\S]*?)\n\}\};/.exec(res)[1];
  const colBits = Object.fromEntries([...res.matchAll(/\b(kCol\w+) = (\d+)/g)].map((m) => [m[1], +m[2]]));
  const defs = [...rows.matchAll(/\{'(\w)',\s*(\d+),\s*(kCol\w+),\s*(?:K2_P\()?"(\w+)"\)?,\s*(?:K2_P\()?"([^"]*)"\)?,\s*Kind::(\w+),\s*Unit::(\w+),\s*(\d+)(?:,\s*(true|false))?\}/g)]
    .map((m, i) => ({ key: m[4], label: m[5], kind: m[6].toLowerCase(), unit: m[7].toLowerCase(), weight: +m[8],
                      ref: m[1] + String(m[2]).padStart(2, "0"), fam: m[1], cols: colBits[m[3]], id: i, inferred: m[9] === "true" }));
  assert.ok(defs.length > 10);
  assert.deepEqual(P.PDSPEC_CHECKS.map((c) => ({ ...c })), defs);
  const eng = readFileSync(path.join(here, "../include/k2/pdspec/engine.hpp"), "utf8");
  const cases = (fn, en) => {
    const body = new RegExp("const char\\* " + fn + "\\([^)]*\\)\\s*\\{([\\s\\S]*?)\\n\\}").exec(eng)[1];
    return [...body.matchAll(new RegExp("case " + en + "::\\w+:\\s*return\\s*(?:K2_P\\()?\"([^\"]*)\"\\)?;", "g"))].map((m) => m[1]);
  };
  assert.deepEqual(P.PDSPEC_STOPS, cases("stop_name", "Stop"));
  assert.deepEqual(P.PDSPEC_STARTS, cases("start_name", "StartResult"));
  assert.deepEqual(P.PDSPEC_FAMILIES, cases("family_name", "Family"));
  const sane = readFileSync(path.join(here, "../include/k2/pd/caps_sane.hpp"), "utf8");
  const sbody = /const char\* caps_fault_name\([^)]*\)\s*\{([\s\S]*?)\n\}/.exec(sane)[1];
  assert.deepEqual(P.PDSPEC_FAULTS, [...sbody.matchAll(/case CapsFault::\w+:\s*return\s*(?:K2_P\()?"([^"]*)"\)?;/g)].map((m) => m[1]));
  const cbody = /const char\* chg_name\([^)]*\)\s*\{([\s\S]*?)\n\}/.exec(res)[1];
  assert.deepEqual(P.PDSPEC_CHG, [...cbody.matchAll(/case ChgWhy::\w+:\s*return\s*(?:K2_P\()?"([^"]*)"\)?;/g)].map((m) => m[1]));
  // the skip reasons and caps notes (result.hpp) and the step sizes per class (plan.hpp)
  const rcases = (fn, en) => {
    const body = new RegExp("const char\\* " + fn + "\\([^)]*\\)\\s*\\{([\\s\\S]*?)\\n\\}").exec(res)[1];
    return [...body.matchAll(new RegExp("case " + en + "::\\w+:\\s*return\\s*(?:K2_P\\()?\"([^\"]*)\"\\)?;", "g"))].map((m) => m[1]);
  };
  assert.deepEqual(P.PDSPEC_SKIPS, ["-"].concat(rcases("skip_name", "Skip").slice(1)));
  assert.deepEqual(P.PDSPEC_CAPS_NOTES, rcases("caps_note_name", "CapsNote"));
  const plan = readFileSync(path.join(here, "../include/k2/pdspec/plan.hpp"), "utf8");
  const steps = (kind) => new RegExp(kind + "\\[3\\]\\s*=\\s*\\{([^}]*)\\}").exec(plan)[1].split(",").map(Number);
  assert.deepEqual(P.PDSPEC_STEPS, { pps: steps("pps"), avs: steps("avs") });
});


// ---- the PD spec section of a Deep charger test (0x0B [6, off]; specsec::to_wire) -----------------------------------------
const specFx = JSON.parse(readFileSync(path.join(here, "fixtures/ct_spec_section.json"), "utf8"));
const specWire = Uint8Array.from(Buffer.from(specFx.wire, "hex"));
const specDetail = Uint8Array.from(Buffer.from(specFx.detail, "hex"));

test("charger spec section: the tables are the firmware's own (spec_section.hpp order, spec_text.hpp labels)", () => {
  const sec = readFileSync(path.join(here, "../include/k2/chargertest/spec_section.hpp"), "utf8");
  const keys = P.PDSPEC_CHECKS.map((c) => c.key);
  const enumNames = [...readFileSync(path.join(here, "../include/k2/pdspec/result.hpp"), "utf8").matchAll(/kDefs\{\{([\s\S]*?)\n\}\};/g)][0][1]
    .match(/\{'\w',\s*\d+,\s*kCol\w+,\s*(?:K2_P\()?"(\w+)"/g).map((s) => /"(\w+)"$/.exec(s)[1]);
  assert.deepEqual(enumNames, keys);
  const order = /kOrder\{\s*([\s\S]*?)\};/.exec(sec)[1].match(/C::(\w+)/g).map((s) => s.slice(3));
  // Check::PpsMonotonic is "pps_monotonic": the enumerators are the CamelCase of the keys
  const camel = (k) => k.split("_").map((w) => w[0].toUpperCase() + w.slice(1)).join("");
  assert.deepEqual(P.CT_SPEC_ORDER.map(camel), order);
  assert.equal(P.CT_SPEC_WIRE, 3 + 4 * order.length);
  assert.equal(P.CT_SPEC_DETAIL_WIRE, 8 * order.length);
  assert.match(sec, /kDetailBytes = 8 \* kCellsV2,/);                     // the head (0x0B [7]); the tail ([11]) holds the rest
  assert.match(sec, /kDetailTailBytes = 8 \* \(kCells - kCellsV2\)/);
  assert.equal(P.CT_SPEC_DETAIL_HEAD, 8 * +/kCellsV1 = \d+, kCellsV2 = (\d+)/.exec(sec)[1]);
  const text = readFileSync(path.join(here, "../include/k2/ui/spec_text.hpp"), "utf8");
  const short = [...(/kCheckShort\[\]\[\d+\] = \{([\s\S]*?)\};/.exec(text)[1]).matchAll(/"([^"]*)"/g)].map((m) => m[1]);
  assert.equal(short.length, keys.length);
  keys.forEach((k, i) => { if (P.CT_SPEC_ORDER.includes(k)) assert.equal(P.CT_SPEC_SHORT[k], short[i], k); });
  // The section starts of the frozen card layout (the firmware no longer paints sections itself, see the spec-stage cleanup)
  const starts = ["PpsMonotonic", "AvsMonotonic", "SourceReset"];
  const sections = P.decodeChargerSpecSection(specWire).cells.filter((c) => c.section).map((c) => camel(c.key));
  assert.deepEqual(sections, [camel(P.CT_SPEC_ORDER[0]), ...starts]);
});

test("charger spec section: decodes the firmware's own bytes like the Python tool", () => {
  const s = P.decodeChargerSpecSection(specWire), want = specFx.decoded;
  assert.deepEqual({ end: s.end, why: s.why, unconfirmed: s.unconfirmed, tally: s.tally }, { end: want.end, why: want.why, unconfirmed: want.unconfirmed, tally: want.tally });
  assert.deepEqual(s.cells.map((c) => ({ key: c.key, label: c.label, unit: c.unit, verdict: c.verdict, skip: c.skip, fails: c.fails, value: c.value, value_text: c.value_text })),
                   want.cells);
  assert.equal(s.cells[0].short, "Accept");
  assert.throws(() => P.decodeChargerSpecSection(specWire.subarray(1)), /expected 131/);
  const bad = Uint8Array.from(specWire); bad[0] = 9;
  assert.throws(() => P.decodeChargerSpecSection(bad), /not a PD spec section/);
});

test("charger spec section: the PDO order reads as words, and a record from before it still decodes", () => {
  const s = P.decodeChargerSpecSection(specWire, specDetail);
  const o = s.cells[27];
  assert.deepEqual([o.key, o.short, o.verdict, o.value_text, o.limit_text, o.at_text], ["pdo_order", "PDO ord", "fail", "AVS after PPS", "spec order", "PDO 7, rev 3.2"]);
  const old = P.decodeChargerSpecSection(specWire.subarray(0, 111), specDetail.subarray(0, 216));
  // a record from before the caps power rules (28 cells, the head of the detail): the caps cells read skipped, no data
  const v2 = P.decodeChargerSpecSection(specWire.subarray(0, 115), specDetail.subarray(0, 224));
  assert.deepEqual(v2.cells.slice(0, 28), s.cells.slice(0, 28));
  assert.deepEqual(v2.cells.slice(28).map((c) => [c.verdict, c.skip, c.count]), Array(4).fill(["skip", "no data", 0]));
  // the caps power rules read as words: the finding with the want from the detail, the PDP basis, the PDO
  const f = s.cells[29], nt = s.cells[30];
  assert.deepEqual([f.key, f.short, f.verdict, f.value_text, f.limit_text, f.at_text], ["pdp_avs", "AVS PDP", "fail", "15-20V want 5A", "PDP 100W, ext", "PDO 7"]);
  assert.deepEqual([nt.key, nt.verdict, nt.value_text, nt.limit_text, nt.at_text], ["pdp_pps", "unverified", "9V Prog barred", "PDP 100W, PDOs", "PDO 6"]);
  assert.equal(P.decodeChargerSpecSection(specWire).cells[29].value_text, "15-20V want ?A");
  assert.deepEqual(P.decodeChargerSpecSection(specWire, specDetail).cells.map((c) => c.value_text), specFx.decoded_detail.cells.map((c) => c.value_text));
  // the caps words are the firmware's (result.hpp kCapsWords, kCapsPass)
  const words = /kCapsWords\{([\s\S]*?)\n\};/.exec(readFileSync(path.join(here, "../include/k2/pdspec/result.hpp"), "utf8"))[1];
  const camelKey = Object.fromEntries(P.PDSPEC_CHECKS.map((c) => [c.key.split("_").map((w) => w[0].toUpperCase() + w.slice(1)).join(""), c.key]));
  const fromHpp = [...words.matchAll(/CapsWord\{Check::(\w+),\s*(\d+),\s*('\w'|0),\s*K2_P\("([^"]*)"\),\s*(0x[0-9A-Fa-f]+|0)(?:,\s*(true|false))?(?:,\s*(true|false))?(?:,\s*(0x[0-9A-Fa-f]+))?\}/g)]
    .map((m) => [camelKey[m[1]], +m[2], m[3] === "0" ? "" : m[3][1], m[4], Number(m[5]), ...(m[6] ? [m[6] === "true"] : []), ...(m[7] ? [m[7] === "true"] : []), ...(m[8] ? [Number(m[8])] : [])]);
  assert.deepEqual(P.PDSPEC_ORDER_REVS, [...readFileSync(path.join(here, "../include/k2/pdspec/result.hpp"), "utf8").matchAll(/OrdWord\{kOrd(\w+),\s*(0x[0-9A-Fa-f]+)\}/g)]
    .map((m) => [{ First: 2, Type: 4, Volt: 8, Dup: 16, Epr: 32, AvsPps: 1 }[m[1]], Number(m[2])]));
  assert.deepEqual(P.PDSPEC_CAPS_WORDS, fromHpp);
  // a note names the revision its finding fails from (spectext::put_note)
  assert.deepEqual([P.pdSpecNoteText("pdp_pps", 4), P.pdSpecNoteText("pdp_pps", 1 | 4), P.pdSpecNoteText("pdp_pps", 8), P.pdSpecNoteText("pdo_order", 1)],
                   ["a fail from PD R3.3 on", "a fail from PD R3.2 on", "a note at every revision", "a fail from PD R3.2 on"]);
  assert.equal(P.pdSpecNoteText("pdp_fixed", 2), "a fail from PD R2.0 on");
  assert.deepEqual([P.pdSpecNoteText("pdp_pps", 128), P.pdSpecNoteText("pdo_order", 32)], ["a fail on PD R3.0-3.1", "a fail from PD R3.1 on"]);
  assert.deepEqual([P.pdSpecNoteText("pdp_fixed", 8), P.pdSpecNoteText("pdp_pps", 32)], ["a note at every revision", "a note at every revision"]);   // out of spec: a note
  assert.equal(P.pdSpecNoteText("pdp_pps", 1 | 16), "no SCE answer: the PDP of the PDOs is a bound");
  assert.equal(P.pdSpecCapsText("pdp_avs", 16, 0), "no SCE");
  // the tool's runs keep the named bit in lo bits 10..13 (index + 1); without it the lowest bit (tests/test_pd_spec.py the same)
  assert.deepEqual([P.pdSpecCapsText("pdp_fixed", 8 | 32, 67, 6 << 10 | 67), P.pdSpecCapsText("pdp_fixed", 8 | 32, 12, 67),
                    P.pdSpecCapsText("pdp_pps", 32 | 256 | 512, 20, 9 << 10 | 65), P.pdSpecCapsText("pdp_fixed", 8 | 256, 0, 9 << 10 | 65)],
                   ["3.35A over cable", "12V out of spec", "no 20V Prog", "cable not read"]);
  assert.equal(P.pdSpecWordFailBits("pdp_fixed", 256, 0x32), 0);
  assert.deepEqual([P.pdSpecCableText(1, 0, 0), P.pdSpecCableText(1, 100, 20)], ["off (no cable read: cable rules are notes)", "off (5 A, 20 V)"]);
  assert.deepEqual([P.pdSpecCapsText("pdp_fixed", 2, 65), P.pdSpecCapsText("pdp_fixed", 2, 44), P.pdSpecCapsText("pdp_epr", 0, 0)], ["needs 3.25A", "needs 2.2A", P.PDSPEC_CAPS_PASS]);
  assert.deepEqual(old.cells.slice(0, 27), s.cells.slice(0, 27));
  assert.deepEqual([old.cells[27].verdict, old.cells[27].skip, old.cells[27].count], ["skip", "no data", 0]);
  // the words are the firmware's (result.hpp kOrd* bits and order_name)
  const res = readFileSync(path.join(here, "../include/k2/pdspec/result.hpp"), "utf8");
  const bits = Object.fromEntries([...res.matchAll(/kOrd(\w+) = (\d+)/g)].map((m) => [m[1], +m[2]]));
  const body = /order_name\([^)]*\)\s*\{([\s\S]*?)\n\}/.exec(res)[1];
  assert.deepEqual(P.PDSPEC_ORDER_WORDS, [...body.matchAll(/bits & kOrd(\w+)\) return K2_P\("([^"]*)"\)/g)].map((m) => [bits[m[1]], m[2]]));
  assert.equal(P.PDSPEC_ORDER_OK, [...body.matchAll(/return K2_P\("([^"]*)"\);/g)].pop()[1]);
});

test("charger spec section: the detail form decodes like the Python tool (limit, count, place)", () => {
  const s = P.decodeChargerSpecSection(specWire, specDetail), want = specFx.decoded_detail;
  assert.equal(s.detailed, want.detailed);
  assert.deepEqual(s.cells.map((c) => ({ key: c.key, count: c.count, limit: c.limit, limit_text: c.limit_text, at_text: c.at_text })),
                   want.cells.map((c) => ({ key: c.key, count: c.count, limit: c.limit, limit_text: c.limit_text, at_text: c.at_text })));
  assert.equal(s.cells[0].limit_text, "<= 25.0 ms");
  assert.equal(s.cells[1].count, 300);
  assert.equal(P.decodeChargerSpecSection(specWire).detailed, false);   // the first form alone: no detail keys
  assert.equal(P.decodeChargerSpecSection(specWire).cells[0].count, undefined);
  assert.throws(() => P.decodeChargerSpecSection(specWire, specDetail.subarray(1)), /expected 256/);
  // a measured cell with no count (a journal from before the detail record) keeps nothing
  const blank = P.decodeChargerSpecSection(specWire, new Uint8Array(256));
  assert.equal(blank.detailed, false);
  assert.ok(blank.cells.every((c) => c.limit_text === null));
});

test("charger spec section: summary lines name each range's word, and a split kind's merged checks move under its ranges", () => {
  const sp = P.decodeChargerSpecSection(specWire);
  Object.assign(sp, specFx.decoded_ranges);
  sp.cells.find((c) => c.key === "pps_band").verdict = "fail";   // a merged PPS cell the split hides
  const lines = P.specLines(sp);
  const at = lines.findIndex((l) => /^  PPS range, PDO #5: /.test(l));
  assert.ok(at > 0, lines.join("\n"));
  assert.ok(lines.some((l) => /^  AVS range, PDO #9: /.test(l)));
  assert.ok(lines.slice(at + 1).some((l) => /^    PPS in band: FAIL/.test(l)));
  assert.ok(!lines.slice(0, at).some((l) => /PPS in band/.test(l)));
});

test("charger spec section: summary lines", () => {
  const lines = P.specLines(P.decodeChargerSpecSection(specWire));
  assert.match(lines[0], /^PD spec: 2 pass, 3 fail, 1 skip, 2 unverified, 24 not judged$/);
  assert.ok(lines.includes("  PDO order: FAIL, AVS after PPS"), lines.join("\n"));
  const full = P.specLines(P.decodeChargerSpecSection(specWire, specDetail));   // tools/charger_summary.py words them the same
  assert.ok(full.includes("  AVS per PDP: FAIL, 15-20V want 5A at PDO 7"), full.join("\n"));
  assert.ok(full.includes("  PPS per PDP: note, 9V Prog barred at PDO 6 (no SCE answer: the PDP of the PDOs is a bound)"), full.join("\n"));
  assert.ok(lines.some((l) => /FAIL, worst 40\.0 ms, 3 over/.test(l)));
  assert.ok(lines.some((l) => /skipped, no PPS/.test(l)));
  assert.ok(lines.some((l) => /WARNING: the end-of-run return to 5 V was not confirmed/.test(l)));
  assert.deepEqual(P.specLines(null), []);
  assert.ok(P.specLines(P.decodeChargerSpecSection(specWire, specDetail)).some((l) => /FAIL, worst 40\.0 ms, 3 over \(limit <= 25\.0 ms, 300 measured\)/.test(l)));
});

const specChunks = (runId, blob, detail, ranges) => (f) => {
  // the detail's head (0x0B [7], 28 cells) and its tail ([11], the caps power rules)
  const form = body(f)[0], data = form === 7 ? detail && detail.subarray(0, 224) : form === 11 ? detail && detail.subarray(224) : form === 9 ? ranges : blob;
  if (!data) return [rsp(0x0B, f[3], 2, [])];   // BadLength: no such form (an older firmware)
  if (form === 9) {   // the 16-bit offset form: run_id u32, total u16, off u16, n u8
    const off = body(f)[1] | body(f)[2] << 8, n = Math.min(48, data.length - off);
    return [rsp(0x0B, f[3], 0, [...le32(runId), data.length & 0xFF, data.length >> 8, off & 0xFF, off >> 8, n, ...data.subarray(off, off + n)])];
  }
  const off = body(f)[1], n = Math.min(48, data.length - off);
  return [rsp(0x0B, f[3], 0, [...le32(runId), data.length, off, n, ...data.subarray(off, off + n)])];
};
const specRanges = Uint8Array.from(Buffer.from(specFx.ranges, "hex"));

test("charger spec ranges: the slot tables are the firmware's own (spec_section.hpp kApdoPps / kApdoAvs)", () => {
  const sec = readFileSync(path.join(here, "../include/k2/chargertest/spec_section.hpp"), "utf8");
  const camel = (k) => k.split("_").map((w) => w[0].toUpperCase() + w.slice(1)).join("");
  for (const [kind, name] of [["pps", "kApdoPps"], ["avs", "kApdoAvs"]]) {
    const slots = new RegExp(name + "\\{([\\s\\S]*?)\\};").exec(sec)[1].match(/C::(\w+)/g).map((s) => s.slice(3));
    assert.deepEqual(P.CT_SPEC_APDO[kind].map((k) => (k ? camel(k) : "Count")), slots, kind);
  }
  assert.equal(P.CT_SPEC_APDO_BYTES, 2 + 12 * P.CT_SPEC_APDO.pps.length);
});

test("charger spec ranges: the stream 0x0B [9] decodes like the Python tool", () => {
  assert.deepEqual(P.decodeChargerSpecRanges(specRanges), specFx.decoded_ranges);
  assert.deepEqual(P.decodeChargerSpecRanges(new Uint8Array(0)), { split: { pps: false, avs: false }, ranges: [] });
  assert.throws(() => P.decodeChargerSpecRanges(specRanges.subarray(1)), /PD spec ranges/);
});

test("charger spec section: each range's cells ride on it (0x0B [9, off16]); firmware without the form leaves them out", async () => {
  const { remote, sent } = rig(specChunks(0x01020304, specWire, specDetail, specRanges));
  const s = await remote.chargerSpecSection(0x01020304);
  assert.deepEqual(sent.map(body).filter((b) => b[0] === 9), [[9, 0, 0], [9, 48, 0], [9, 96, 0], [9, 144, 0], [9, 192, 0], [9, 240, 0]]);
  assert.deepEqual(s.split, specFx.decoded_ranges.split);
  assert.deepEqual(s.ranges, specFx.decoded_ranges.ranges);
  const old = await rig(specChunks(0x01020304, specWire, specDetail)).remote.chargerSpecSection(0x01020304);
  assert.equal(old.ranges, undefined);
  assert.equal(old.split, undefined);
});

test("charger spec section: read in 48-byte chunks, 0x0B [6, off] then the detail form [7, off]", async () => {
  const { remote, sent } = rig(specChunks(0x01020304, specWire, specDetail));
  const s = await remote.chargerSpecSection(0x01020304);
  assert.deepEqual(sent.map(body), [[6, 0], [6, 48], [6, 96], [7, 0], [7, 48], [7, 96], [7, 144], [7, 192], [11, 0], [9, 0, 0]]);
  assert.equal(s.cells.length, 32);
  assert.equal(s.cells[29].value_text, "15-20V want 5A");   // the tail's b
  assert.equal(s.cells[1].value_text, "40.0 ms");
  assert.equal(s.cells[1].count, 300);
  assert.equal(s.cells[0].limit_text, "<= 25.0 ms");
  assert.equal(s.detailed, true);
});

test("charger spec section: firmware without the detail form gives the cells alone", async () => {
  const { remote, sent } = rig(specChunks(0x01020304, specWire, null));
  const s = await remote.chargerSpecSection(0x01020304);
  assert.deepEqual(sent.map(body), [[6, 0], [6, 48], [6, 96], [7, 0], [9, 0, 0]]);
  assert.equal(s.cells[1].value_text, "40.0 ms");
  assert.equal(s.detailed, false);
  assert.equal(s.cells[1].count, undefined);
});

test("charger spec section: none, a moved run and a stuck chunk", async () => {
  const none = rig((f) => [rsp(0x0B, f[3], 0, [...le32(7), 0, 0, 0])]);
  assert.equal(await none.remote.chargerSpecSection(7), null);
  const moved = rig(specChunks(8, specWire));
  await assert.rejects(() => moved.remote.chargerSpecSection(7), /another run/);
  const stuck = rig((f) => [rsp(0x0B, f[3], 0, [...le32(7), 111, 0, 0])]);
  await assert.rejects(() => stuck.remote.chargerSpecSection(7), /did not advance/);
});
