// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// tools/web/cardsteps.js against tests/fixtures/card_steps_golden.json: blobs from the C++ encoder, steps from tools/report_card.py decode_steps.
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { createRequire } from "node:module";
import { fileURLToPath } from "node:url";
import path from "node:path";

const require = createRequire(import.meta.url);
const root = path.join(path.dirname(fileURLToPath(import.meta.url)), "..");
const K2CardSteps = require(path.join(root, "tools/web/cardsteps.js"));
const golden = JSON.parse(readFileSync(path.join(root, "tests/fixtures/card_steps_golden.json"), "utf8"));

function bytesOf(hex) {
  const out = new Uint8Array(hex.length / 2);
  for (let i = 0; i < out.length; i++) out[i] = parseInt(hex.substr(i * 2, 2), 16);
  return out;
}

test("golden cases: the JS decode equals the Python decode of the same blob", () => {
  assert.ok(golden.cases.length >= 2);
  for (const c of golden.cases) {
    assert.deepStrictEqual(K2CardSteps.decodeSteps(bytesOf(c.blob_hex)), c.steps, c.name);
  }
});

test("format 2: the SCP sweep row keeps its range word (tests/test_card_steps.cpp test_scp_sweep_row_round_trips)", () => {
  const s = K2CardSteps.decodeSteps(bytesOf("0e0132046504be0a0520c5e188645228ba49a1d8228528886e52cc52201414401929860c"));
  assert.equal(s.length, 6);
  assert.deepEqual([s[4].group, s[4].pdo >>> 0, s[4].detail, s[4].mv, s[4].measured_mv], [6, (11000 * 65536 + 4500), 161, 11000, 11010]);
  assert.deepEqual(s.map((x) => x.pdo), [0, 0, 0, 0, 11000 * 65536 + 4500, 0]);
});

test("format 3: the Deep QC3 sweep row keeps its range word (tests/test_card_steps.cpp test_scp_sweep_row_round_trips)", () => {
  const s = K2CardSteps.decodeSteps(bytesOf("f00033048403b80b032005a29614887852206a4901062289140442c100949102"));
  assert.equal(s.length, 6);
  assert.deepEqual([s[4].group, s[4].pdo >>> 0, s[4].detail, s[4].mv], [2, (12000 * 65536 + 3600), 161, 3600]);
});

test("format 4: the rows the plan dropped past kMaxSteps ride the head (tests/test_card_steps.cpp)", () => {
  const s = K2CardSteps.decodeSteps(bytesOf("f700344402c201dc85019002514b0a443c2910b5a4000391440a02a16000ca4801"));
  assert.equal(s.length, 6);
  assert.equal(s.dropped, 9);
  assert.equal(s[4].pdo >>> 0, 12000 * 65536 + 3600);
  assert.equal(K2CardSteps.decodeSteps(bytesOf("0e0132046504be0a0520c5e188645228ba49a1d8228528886e52cc52201414401929860c")).dropped, undefined);
});

test("format 5: the Deep-only checks ride the head (tests/test_card_steps.cpp)", () => {
  const s = K2CardSteps.decodeSteps(bytesOf("59013544823181874622f0d04844b2775f0807701706400a442d2910f1a440d492020c4412290884820128230500"));
  assert.equal(s.length, 6);
  assert.equal(s.dropped, 9);
  assert.equal(s[4].pdo >>> 0, 12000 * 65536 + 3600);
  assert.deepEqual(s.deep, { divider: 4, switching: 1, sw_unit: 3, cable: [
    { st: 1, epr: false, top_ma: 3000, fp: 0x1234 }, { st: 1, epr: false, top_ma: 3000, fp: 0x1234 }, { st: 1, epr: true, top_ma: 5000, fp: 0xBEEF }] });
});

test("golden cases: a plain number array decodes the same as a Uint8Array", () => {
  const c = golden.cases[0];
  assert.deepStrictEqual(K2CardSteps.decodeSteps(Array.from(bytesOf(c.blob_hex))), c.steps);
});

test("the 112-step ladder decodes to 112 steps with the Python keys", () => {
  const c = golden.cases.find((x) => x.name === "realistic_112");
  const steps = K2CardSteps.decodeSteps(bytesOf(c.blob_hex));
  assert.equal(steps.length, 112);
  assert.deepStrictEqual(Object.keys(steps[0]).sort(),
    ["alg", "detail", "flags", "group", "ma", "measured_mv", "mv", "pdo", "pos", "reason", "tries", "verdict"]);
});

test("a truncated blob returns null, as the Python does", () => {
  assert.equal(K2CardSteps.decodeSteps(bytesOf(golden.truncated.blob_hex)), null);
  assert.equal(K2CardSteps.decodeSteps(bytesOf(golden.truncated.blob_hex)), golden.truncated.steps);
});

test("empty, short, zero-count and wrong-length blobs return null", () => {
  assert.equal(K2CardSteps.decodeSteps(null), null);
  assert.equal(K2CardSteps.decodeSteps(new Uint8Array(0)), null);
  assert.equal(K2CardSteps.decodeSteps(new Uint8Array([5])), null);
  assert.equal(K2CardSteps.decodeSteps(new Uint8Array([0, 0])), null);
  const c = golden.cases[0];
  const long = bytesOf(c.blob_hex + "00");
  assert.equal(K2CardSteps.decodeSteps(long), null);
});
