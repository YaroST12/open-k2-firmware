// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// What a charger answered, on the web: the decoders (k2proto.js) over the vectors the Python tools pass, the words shown for them
// (k2kit.js chargerAnswers), and the requests that read and ask.
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { createRequire } from "node:module";
import { vectors } from "./support/answers.mjs";

const require = createRequire(import.meta.url), P = require("../tools/web/k2proto.js"), KK = require("../tools/web/k2kit.js");
const bytes = (hex) => Uint8Array.from(Buffer.from(hex, "hex"));
const decode = { pd: P.decodeSourceInfo, ufcs: P.decodeUfcsInfo };
const plain = (x) => JSON.parse(JSON.stringify(x));
const view = (pd, ufcs) => KK.chargerAnswers(pd ? decode.pd(bytes(vectors.pd[pd].hex)) : null, ufcs ? decode.ufcs(bytes(vectors.ufcs[ufcs].hex)) : null);
const sum = (m) => Object.fromEntries(m.summary.map((r) => [r.label, r.value]));
const row = (g, id) => g.rows.find((r) => r.id === id);
const fields = (g, id) => Object.fromEntries(row(g, id).fields);

test("the shared vectors", () => {
  for (const kind of ["pd", "ufcs"]) {
    assert.ok(Object.keys(vectors[kind]).length >= 6);
    for (const [name, v] of Object.entries(vectors[kind])) {
      assert.deepEqual(plain(decode[kind](bytes(v.hex))), v.want, kind + " " + name);
      assert.throws(() => decode[kind](bytes(v.hex).subarray(1)), P.FrameError, "a short reply");
    }
  }
});

test("the A120M: refused, answered and never asked are told apart, and nothing is made up", () => {
  const m = view("a120m", "a120m");
  assert.deepEqual(sum(m), { DPS: "not reported", "Limited by": "the cable's current" });
  assert.deepEqual(m.pd.rows.map((r) => r.said), ["not supported", "answered", "not asked", "not asked", "not supported", "not asked"]);
  assert.deepEqual(fields(m.pd, "status"), { "Runs on": "external DC", Events: "none", "Limited by": "the cable's current" });   // no 0 C
  assert.equal(row(m.pd, "status").raw, "000200000002");
  assert.deepEqual(m.ufcs.rows.map((r) => r.said), ["answered", "answered", "refused, not supported", "answered", "not asked", "not asked"]);
  assert.deepEqual(fields(m.ufcs, "source_info"), { Voltage: "5.15 V", Current: "0.00 A", "Temperature inside": "25 C", "Temperature at the port": "25 C" });
  assert.deepEqual(fields(m.ufcs, "device_info"), { Hardware: "0001" });
  assert.deepEqual(sum(view("a120m_5a_spoof")), { DPS: "not reported" });
});

test("the power summary: cut, full, and no word about DPS from a short answer", () => {
  assert.deepEqual(sum(view("dps_cut_hot")), { Power: "45 W now, up to 65 W", DPS: "yes", "Limited by": "temperature", Temperature: "82 C, warning" });
  assert.equal(view("dps_cut_hot").pd.note, "3 alerts, the last: operating condition");
  assert.deepEqual(sum(view("full_power")), { Power: "140 W", DPS: "no" });
  assert.deepEqual(sum(view("one_data_object")), { Power: "100 W", DPS: "not reported" });
  assert.deepEqual(view("nothing_asked").summary, []);
  assert.deepEqual(fields(view("one_data_object").pd, "status"), { Events: "none" });   // a clear input byte names no source
});

test("the other outcomes: cut, accepted, waiting, bytes with no layout", () => {
  assert.deepEqual(view(null, "cable_2022").ufcs.rows.map((r) => r.said),
    ["cut, the session ended first", "no answer", "answered", "refused, not recognised", "refused, reserved", "cut, the session ended first"]);
  assert.deepEqual(view(null, "all_answered").ufcs.rows.map((r) => r.said), ["answered", "answered", "answered", "answered", "accepted", "answered"]);
  const run = view(null, "running").ufcs;
  assert.deepEqual([run.note, row(run, "device_info").said, row(run, "source_info").fields, row(run, "source_info").raw], ["session running", "waiting", [], "0102"]);
  assert.equal(view(null, "nothing_asked").ufcs.note, "not asked yet");   // a session may have run: by itself it asks nothing
  assert.equal(view(null, "live_nothing_asked").ufcs.note, "session running");
  assert.equal(row(view(null, "cut_by_the_k2").ufcs, "device_info").said, "cut, the session ended first");
  const other = view(null, "other_charger").ufcs;
  assert.deepEqual([other.note, other.rows], ["not asked yet, the last session was with another charger", []]);
});

test("markup: every question has a row, the raw bytes are spaced, text from the wire is escaped", () => {
  const html = KK.answersHtml(view("power_bank", "all_answered"));
  assert.equal(html.match(/data-ans=/g).length, 12);
  assert.match(html, /28 08 21 16 02 20 00/);
  const pd = decode.pd(bytes(vectors.pd.power_bank.hex));
  pd.questions.country_info.code = "<b";
  assert.match(KK.answersHtml(KK.chargerAnswers(pd, null)), /&lt;b/);
  for (const n of Object.keys(vectors.pd)) assert.doesNotMatch(KK.answersHtml(view(n)), /undefined|null|NaN|-50|>0 C|<\/i> 0 C/);
});

function remote(reply) {
  const sent = [];
  const k2 = new P.K2Remote({ call: async (cmd, p) => { sent.push([cmd, ...p]); return { payload: reply(cmd, p) }; } });
  return { k2, sent };
}

test("reading asks the K2 only: op 9 twice, UFCS op 7 with no 'more'; an older firmware reads null, Busy is an error", async () => {
  const pd = bytes(vectors.pd.dps_cut_hot.hex), r = remote((cmd, p) => (cmd === P.CMD.UFCS ? bytes(vectors.ufcs.a120m.hex) : pd.subarray(58 * p[1], 58 * p[1] + 58)));
  assert.deepEqual(plain(await r.k2.sourceInfo()), vectors.pd.dps_cut_hot.want);
  assert.deepEqual(plain(await r.k2.ufcsInfo()), vectors.ufcs.a120m.want);
  assert.deepEqual(r.sent, [[0x47, 9, 0], [0x47, 9, 1], [0x52, 7]]);
  for (const st of [P.STATUS.UNKNOWN_CMD, P.STATUS.BAD_LENGTH, P.STATUS.BAD_ARG]) {
    const old = remote((cmd) => { throw new P.RemoteError(st, cmd); });
    assert.deepEqual([await old.k2.sourceInfo(), await old.k2.ufcsInfo()], [null, null]);
  }
  await assert.rejects(remote((cmd) => { throw new P.RemoteError(P.STATUS.BUSY, cmd); }).k2.sourceInfo(), P.RemoteError);
});

test("ask again: op 10 with the CLI's steps, then the run followed to its end", async () => {
  const st = [[1, 0], [1, 2], [2, 0]], r = remote(() => { const s = st.shift(); return Uint8Array.from([s[0], 0, 15, 15, 0, 6, 6, 1, s[1]]); });
  assert.deepEqual(await r.k2.askAgain(1), { state: "done", attach_failed: false });
  assert.deepEqual(r.sent, [[0x47, 10, 15], [0x47, 0], [0x47, 0]]);
  assert.deepEqual(await remote(() => Uint8Array.from([3, 0, 15, 0, 0, 0, 0, 0, 4])).k2.askAgain(1), { state: "aborted", attach_failed: true });
});

test("the log lines that mean a new answer are the firmware's", () => {
  const db = JSON.parse(readFileSync(new URL("../tools/logdb.json", import.meta.url), "utf8")), texts = db.messages;
  const want = { pd: /^\[PD\] (Status|Battery_Cap|Battery_Status|Country_Codes|Country_Info|Source_Info|question|Alert)\b/, ufcs: /^\[UFCS\] (%s: |\w+_Information: )|^\[FC\] %s %s vbus=/ };
  for (const kind of ["pd", "ufcs"]) for (const id of P.ANSWER_LOGS[kind]) {
    assert.match(texts[id], want[kind], String(id));
    assert.equal(P.answerLog("msg#" + id + " 1 2"), kind);
  }
  for (const id of Object.keys(texts)) if (/^\[UFCS\] %s: /.test(texts[id])) assert.ok(P.ANSWER_LOGS.ufcs.includes(Number(id)), id + " " + texts[id]);
  assert.equal(P.answerLog("msg#41 9 0 5000 0 0"), "ufcs", "a session's start and end");
  assert.equal(P.answerLog("msg#11 0"), "");
  assert.equal(P.answerLog("a line with msg#1187"), "");
});
