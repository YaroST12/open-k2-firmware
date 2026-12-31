// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Node tests for tools/web/k2proto.js (the WebHID dashboard's protocol layer).
// Byte vectors are the same literals as tests/test_k2_remote.py and tests/test_remote_proto.cpp.
// Run: node --test tests/test_k2proto.mjs   (make test does it when node is installed)
import test from "node:test";
import assert from "node:assert/strict";
import { createRequire } from "node:module";
import { readFileSync } from "node:fs";
import { fileURLToPath } from "node:url";
import path from "node:path";

const require = createRequire(import.meta.url);
const here = path.dirname(fileURLToPath(import.meta.url));
const P = require("../tools/web/k2proto.js");

const u8 = (...a) => Uint8Array.from(a);
const pad64 = (bytes) => { const o = new Uint8Array(64); o.set(bytes); return o; };
const rsp = (cmd, seq, status, payload = []) =>
  pad64([0xA6, 0x4B, cmd, seq, status, payload.length, ...payload]);
const ascii = (s) => pad64(Array.from(s, (c) => c.charCodeAt(0)));
const BOOT = Uint8Array.from(Buffer.from(
  "ff55d4149b4814da020000000000000000000000000000000000000000000000" +
  "0000000000000000000000000000000000000000000000000000020f", "hex")
);  // k2_flasher.build_frame(2)
const LOG = ascii("[SYS] Heartbeat: up=2s presses=0 page=0\n");

// ---- framing ------------------------------------------------------------------------------

test("button request bytes", () => {
  const f = P.packRequest(P.CMD.BUTTON, 7, u8(2, 100, 0));
  assert.equal(f.length, 64);
  assert.deepEqual([...f.slice(0, 8)], [0xA5, 0x4B, 0x02, 0x07, 0x03, 2, 100, 0]);
  assert.ok(f.slice(8).every((b) => b === 0));
});

test("empty payload request", () => {
  assert.deepEqual([...P.packRequest(P.CMD.PING, 255).slice(0, 5)], [0xA5, 0x4B, 0x01, 0xFF, 0x00]);
});

test("oversize payload rejected, 59 bytes fit", () => {
  P.packRequest(P.CMD.PING, 0, new Uint8Array(59));
  assert.throws(() => P.packRequest(P.CMD.PING, 0, new Uint8Array(60)), RangeError);
});

test("seq wraps to a byte", () => {
  assert.equal(P.packRequest(P.CMD.PING, 256)[3], 0);
});

test("debug pdos request bytes", () => {
  assert.deepEqual([...P.packRequest(P.CMD.DEBUG_PDOS, 2, u8(7)).slice(0, 6)],
    [0xA5, 0x4B, 0x20, 0x02, 0x01, 7]);
});

test("bootloader request magic differs from the remote one", () => {
  assert.notDeepEqual([...P.packRequest(1, 1).slice(0, 2)], [...BOOT.slice(0, 2)]);
});

// ---- response parsing and the log/response split --------------------------------------------

test("parse valid response", () => {
  const r = P.parseResponse(rsp(2, 9, 0, [2, 100, 0]));
  assert.deepEqual([r.cmd, r.seq, r.status], [2, 9, 0]);
  assert.deepEqual([...r.payload], [2, 100, 0]);
});

test("error status keeps an empty payload", () => {
  const r = P.parseResponse(rsp(2, 3, 3));
  assert.equal(r.status, P.STATUS.BAD_ARG);
  assert.equal(r.payload.length, 0);
});

test("log text is not a response", () => {
  assert.equal(P.isResponse(LOG), false);
  assert.throws(() => P.parseResponse(LOG), P.FrameError);
});

test("wrong length and oversize payload length rejected", () => {
  assert.throws(() => P.parseResponse(rsp(1, 1, 0).slice(0, 10)), P.FrameError);
  const bad = rsp(1, 1, 0); bad[5] = 59;
  assert.throws(() => P.parseResponse(bad), P.FrameError);
});

test("bootloader frame is recognised", () => {
  assert.equal(P.isBootloaderFrame(BOOT), true);
  assert.equal(P.isResponse(BOOT), false);
  assert.equal(P.isBootloaderFrame(rsp(1, 1, 0)), false);
});

test("classify splits responses, bootloader frames, log text and idle reports", () => {
  assert.equal(P.classify(rsp(1, 1, 0)), "response");
  assert.equal(P.classify(BOOT), "bootloader");
  assert.equal(P.classify(LOG), "log");
  assert.equal(P.classify(new Uint8Array(64)), "idle");
  assert.equal(P.classify(new Uint8Array(0)), "idle");
});

test("logText cuts at the first NUL", () => {
  assert.equal(P.logText(LOG), "[SYS] Heartbeat: up=2s presses=0 page=0\n");
  assert.equal(P.logText(ascii("[BOOT] hello\n")), "[BOOT] hello\n");
});

// ---- decoders ---------------------------------------------------------------------------------

const cpad = (s, n) => { const o = new Uint8Array(n); o.set(Array.from(s, (c) => c.charCodeAt(0))); return o; };

test("decode ping", () => {
  const p = Uint8Array.from([1, 4, 3, 2, 1, ...cpad("abc1234", 24), ...cpad("1.0", 3)]);
  assert.deepEqual(P.decodePing(p),
    { proto: 1, uptime_ms: 0x01020304, git: "abc1234", version: "1.0" });
});

test("ping hardware part: the serial is appended, older firmware has none", () => {
  const r = P.decodePingHw(u8(0x11, 2, 3, 1, 0x38, 0x31, 0xD1, 0x4E));
  assert.deepEqual([r.hw, r.serial], ["Q6.03", "4ED13138"]);
  assert.equal(P.decodePingHw(u8(0x11, 2, 3, 1, 9, 0, 0, 0)).serial, "00000009");
  assert.equal("serial" in P.decodePingHw(u8(0x11, 2, 3, 1)), false);
});

test("ping keeps a dirty hash", () => {
  const p = Uint8Array.from([1, 0, 0, 0, 0, ...cpad("cef22c4-dirty", 24), ...cpad("1.0", 3)]);
  assert.equal(P.decodePing(p).git, "cef22c4-dirty");
});

test("decode state with negative current", () => {
  const s = P.decodeState(u8(1, 2, 2, 4, 1, 2, 1, 1,
    0x20, 0x4E, 0, 0, 0x24, 0xFA, 0xFF, 0xFF, 0x45, 0x23, 0x01, 0, 7, 0, 0, 0));
  assert.equal(s.page, 1);
  assert.equal(s.page_name, "detail");
  assert.equal(s.active_cc, 2);
  assert.equal(s.spec_rev, "PD3.x");
  assert.equal(s.num_pdos, 4);
  assert.equal(s.chip, "INA226");
  assert.equal(s.pm_online, true);
  assert.equal(s.log_on, true);
  assert.deepEqual([s.vbus_mv, s.current_ma, s.power_mw, s.energy_mwh], [20000, -1500, 74565, 7]);
  assert.equal(s.direction, "down");
});

test("direction", () => {
  assert.equal(P.directionOf(1500), "up");
  assert.equal(P.directionOf(-1500), "down");
  assert.equal(P.directionOf(0), "idle");
});

test("short payloads are FrameErrors", () => {
  assert.throws(() => P.decodeState(new Uint8Array(23)), P.FrameError);
  assert.throws(() => P.decodePing(new Uint8Array(28)), P.FrameError);
  assert.throws(() => P.decodePdo(new Uint8Array(3)), P.FrameError);
  assert.throws(() => P.decodeEmarker(new Uint8Array(16)), P.FrameError);
});

test("decode fixed pdo", () => {
  const { head, pdo } = P.decodePdo(u8(1, 2, 2, 0, 1, 0x2C, 0x91, 0x01, 0x00, 0x88, 0x13, 0x88, 0x13,
    0xB8, 0x0B, 0x98, 0x3A, 0, 0));
  assert.deepEqual(head, { valid: true, spec_rev: "PD3.x", num_pdos: 2, index: 0, pdp_w: null, pdp_src: null, epr_pdp_w: null, raw_header: null });
  assert.deepEqual(pdo, { type: "fixed", raw: 0x0001912C, min_mv: 5000, max_mv: 5000,
    max_ma: 3000, max_mw: 15000 });
});

test("pdo tail: PDP, its source, EPR PDP, header (1.4; same bytes as test_k2_remote.py)", () => {
  let r = P.decodePdo(u8(1, 2, 2, 0, 1, 0x2C, 0x91, 0x01, 0x00, 0x88, 0x13, 0x88, 0x13, 0xB8, 0x0B, 0x98, 0x3A, 0, 0, 65, 1, 0, 0xA1, 0x21));
  assert.deepEqual([r.head.pdp_w, r.head.pdp_src, r.head.epr_pdp_w, r.head.raw_header], [65, "sce", 0, 0x21A1]);
  assert.equal(r.pdo.max_mw, 15000);
  r = P.decodePdo(u8(1, 2, 0, 0, 45, 2, 0, 0x61, 0x11));
  assert.equal(r.pdo, null);
  assert.deepEqual([r.head.pdp_w, r.head.pdp_src, r.head.raw_header], [45, "derived", 0x1161]);
});

test("transcap status: 26 bytes old, 38 with the tag", () => {
  const base = [3, 7, 0, 0x40, 0x06, 5, ...new Array(20).fill(0)];
  let s = P.decodeTransCapStatus(Uint8Array.from(base));
  assert.deepEqual([s.state, s.reason, s.samples, s.seq, s.tool], ["frozen", "voltage", 1600, null, null]);
  s = P.decodeTransCapStatus(Uint8Array.from([...base, 0x34, 0x12, 0, 0, 6, 0, 9, 0, 2, 0x28, 0x23, 1 | 4 | 8]));
  assert.deepEqual([s.run_id, s.step, s.seq, s.pos, s.mv, s.tool, s.hold, s.early, s.pass_row], [0x1234, 6, 9, 2, 9000, "charger-test", true, true, null]);
  s = P.decodeTransCapStatus(Uint8Array.from([...base, 77, 0, 0, 0, 3, 0x80, 10, 0, 4, 0xF8, 0x2A, 2]));
  assert.deepEqual([s.tool, s.pass_row, s.step & 0x7FFF], ["pd-spec", true, 3]);
});

test("transcap live read flags a re-arm (seq moved)", async () => {
  const st = (seq) => [3, 7, 0, 0, 0, 0, ...new Array(20).fill(0), 0, 0, 0, 0, 0, 0, seq, 0, 0, 0, 0, 1];
  const stream = [0x4B, 0x32, 0x54, 0x44, 1, 2, 3];
  for (const [seqs, changed] of [[[5, 5], false], [[5, 6], true]]) {
    let n = 0;
    const k = new P.K2Remote({ call: async (cmd, p) => {
      assert.equal(cmd, P.CMD.TRANS_CAP);
      if (p[0] === 0) return { payload: Uint8Array.from(st(seqs[n++])) };
      const off = p[1] | (p[2] << 8);
      return { payload: Uint8Array.from(stream.slice(off)) };
    } });
    const r = await k.transCapRead();
    assert.deepEqual(Array.from(r.bytes), stream);
    assert.equal(r.changed, changed);
  }
});

test("cards deep: op 7 chunks cut at the block's bit count; NotFound is null", async () => {
  const blob = [400 & 255, 400 >> 8, ...Array.from({ length: 50 }, (_, i) => i)];
  const sent = [];
  const k = new P.K2Remote({ call: async (cmd, p) => {
    sent.push(Array.from(p));
    if (p[1] === 9) return { payload: u8(2) };
    return { payload: Uint8Array.from([0, p[3], ...blob.slice(48 * p[3], 48 * p[3] + 48)]) };
  } });
  assert.deepEqual(Array.from(await k.cardsDeep(8)), blob);
  assert.deepEqual(sent, [[7, 8, 0, 0], [7, 8, 0, 1]]);
  assert.equal(await k.cardsDeep(9), null);
});

test("cards prov: op 8 per part; NotFound and an older firmware are null", async () => {
  const rec = [1, 0x23, 1, 4, 2, 3, 0, 0, 0x34, 0x12, 0xcd, 0xab, 0x17, 0x27, 0, 0, 0x40, 0x20, 0x08, 0, 0, 0, 0, 0, 5, 20, 2, 3, 0, 0];
  const sent = [];
  const k = new P.K2Remote({ call: async (cmd, p) => {
    sent.push(Array.from(p));
    if (p[1] === 9) throw new P.RemoteError(2, cmd, u8());
    if (p[3] === 1) return { payload: u8(2) };
    return { payload: Uint8Array.from([0, ...rec, ...Buffer.from("Xiaomi 6A")]) };
  } });
  const t = await k.cardsProv(8, 0);
  assert.equal(t.fw, "1.4.2-3-abcd1234");
  assert.deepEqual(t.cable_seen, { kind: "spoof", vid: 0x2717, pid: 0, vdos: [0x00082040], max_current_a: 5, max_voltage_v: 20, max_power_w: 100,
    epr: false, active: false, speed: "USB 3.2 Gen2 (10G)", name: "Xiaomi 6A", spoof_id: 2, clone: null });
  assert.equal(await k.cardsProv(8, 1), null);
  assert.equal(await k.cardsProv(9, 0), null);
  assert.deepEqual(sent, [[8, 8, 0, 0], [8, 8, 0, 1], [8, 9, 0, 0]]);
});

test("saved log: store op 8 chunks until the total; empty log is empty", async () => {
  const log = Array.from({ length: 90 }, (_, i) => 32 + i);
  const sent = [];
  const k = new P.K2Remote({ call: async (cmd, p) => {
    sent.push([cmd, ...Array.from(p)]);
    const off = p[1] | (p[2] << 8), part = log.slice(off, off + 48);
    return { payload: Uint8Array.from([off & 255, off >> 8, log.length, 0, part.length, ...part]) };
  } });
  assert.deepEqual(Array.from(await k.savedLog()), log);
  assert.deepEqual(sent, [[0x60, 8, 0, 0], [0x60, 8, 48, 0]]);
  const e = new P.K2Remote({ call: async () => ({ payload: u8(0, 0, 0, 0, 0) }) });
  assert.equal((await e.savedLog()).length, 0);
});

test("pdo header only", () => {
  const { head, pdo } = P.decodePdo(u8(0, 0, 0, 0));
  assert.equal(head.valid, false);
  assert.equal(pdo, null);
});

test("raw pdo word above 2^31 stays unsigned", () => {
  const { pdo } = P.decodePdo(u8(1, 2, 1, 0, 1, 0xFF, 0xFF, 0xFF, 0xFF, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0));
  assert.equal(pdo.raw, 0xFFFFFFFF);
});

test("decode emarker with vendor, speed and VDOs", () => {
  const part0 = Uint8Array.from([1, 1, 0xAC, 0x05, 0x34, 0x12, 0x44, 0x33, 0x22, 0x11, 2, 3, 5, 50, 240, 0, 2,
    ...Array.from("Apple\0USB4", (c) => c.charCodeAt(0))]);
  const part1 = u8(0xDD, 0xCC, 0xBB, 0xAA, 0x04, 0x03, 0x02, 0x01);
  const e = P.decodeEmarker(part0, part1);
  assert.equal(e.vid, 0x05AC);
  assert.equal(e.pid, 0x1234);
  assert.equal(e.xid, 0x11223344);
  assert.deepEqual([e.max_current_a, e.max_voltage_v, e.max_power_w], [5, 50, 240]);
  assert.deepEqual([e.vendor, e.speed], ["Apple", "USB4"]);
  assert.equal(e.active, true);
  assert.deepEqual(e.vdos, [0xAABBCCDD, 0x01020304]);
});

// ---- Charger Test: schema 2 evidence and read-only legacy compatibility ------------------------

const TEST_HEADER = u8(1, 4, 3, 2, 1, 8, 7, 6, 5, 3, 0, 3, 1, 0, 0);
const TEST_HEADER2 = u8(2, 4, 3, 2, 1, 8, 7, 6, 5, 3, 0, 3, 1, 0, 0,
  0xFF, 0xFF, 7, 0, 0x10, 0, 4, 0, 0x12, 0x32, 0xFF,
  0xA0, 0x8C, 0x50, 0xC3, 0x88, 0x13, 0x17, 0x44, 0x33, 0x22, 0x11, 0x81, 0x71, 7,
  5, 35);   // ps_rdy_timing (out of band + late), ps_rdy_max (35 * 20 ms)
const TEST_ROWS = [
  u8(6, 0, 1, 0x20, 0x4E, 0, 0, 0x58, 0x4D, 2, 0, 0, 0, 0, 0, 0),
  u8(4, 6, 1, 0x28, 0x23, 0xE8, 3, 0, 0, 1, 0, 0, 0x40, 0x32, 0xDC, 0xC0),
  u8(8, 0, 0, 0xE0, 0x2E, 0, 0, 0, 0, 3, 11, 7, 0, 0, 0, 0)
];
const testPage = (meta, start, rows) =>
  u8(...meta.slice(0, 13), start, rows.length, ...meta.slice(15), ...rows.flatMap((r) => [...r]));
function chargerRig(payloads) {
  const sent = [];
  const remote = new P.K2Remote({ call: async (cmd, payload = []) => {
    assert.equal(cmd, 0x0B, "results must never call an active command");
    sent.push([cmd, [...payload]]);
    const p = payloads.shift();
    if (p instanceof Error) throw p;
    return { payload: u8(...p) };
  } });
  return { remote, sent };
}

test("charger-test EPR AVS is a programmable test", () => {
  const meta = new Uint8Array(TEST_HEADER2);
  new DataView(meta.buffer).setUint32(15, 1 << 19, true);
  const row = new Uint8Array(16), v = new DataView(row.buffer);
  row[0] = 19; row[1] = 8; row[2] = 2; row[9] = 2;
  v.setUint16(3, 28000, true); v.setUint16(5, 1000, true); v.setUint16(7, 28000, true);
  v.setUint32(12, 0xD0000000 | (280 << 17) | (150 << 8) | 100, true);
  const step = P.decodeChargerTest(testPage(meta, 0, [row])).steps[0];
  assert.deepEqual([step.algorithm, step.group, step.protocol, step.result, step.explanation],
                   ["epr-avs", "pd", "epr-avs", "pass", "none"]);
});
// The setup stage is a 4-bit wire field (header byte 23, bits 2..5): the firmware enum is the source of truth and
// k2_remote.py and the dashboard each keep a copy. Stage 9 and up (resume, changes, ask, refuse, waiting) once failed
// to decode in the dashboard because its table stopped at "detail".
test("charger-test stage table matches the firmware enum and k2_remote.py", () => {
  const hpp = readFileSync(path.join(here, "../include/k2/ui/ui_pages.hpp"), "utf8");
  const fw = hpp.match(/enum class Stage : uint8_t \{ (Algorithms, Group[^}]*)\}/);
  assert.ok(fw, "ChargerTestPage::Stage enum not found in include/k2/ui/ui_pages.hpp");
  const firmware = fw[1].split(",").map((s) => s.trim().toLowerCase());
  const py = readFileSync(path.join(here, "../tools/k2_remote.py"), "utf8")
    .match(/^TEST_STAGES = \[([^\]]*)\]/m);
  assert.ok(py, "TEST_STAGES not found in tools/k2_remote.py");
  const remote = Array.from(py[1].matchAll(/"([^"]+)"/g), (m) => m[1]);
  assert.deepEqual(P.TEST_STAGES, firmware);
  assert.deepEqual(remote, firmware);
});
// The run state words: the firmware's name(State) (src/chargertest/charger_test.cpp) is the device's meaning; State::Attach
// is the K2 re-attaching on its own ("Initializing..."), not a request to the user. The card table is those names, the
// status table their lower-case form, in k2_remote.py and here alike.
test("charger-test state words match the firmware names and k2_remote.py", () => {
  const cpp = readFileSync(path.join(here, "../src/chargertest/charger_test.cpp"), "utf8")
    .match(/names = strpack::texts<("Setup"[^>]*)>/);
  assert.ok(cpp, "name(State) not found in src/chargertest/charger_test.cpp");
  const firmware = Array.from(cpp[1].matchAll(/"([^"]+)"/g), (m) => m[1]);
  const py = readFileSync(path.join(here, "../tools/k2_remote.py"), "utf8").match(/^TEST_STATES = \[([^\]]*)\]/m);
  assert.ok(py, "TEST_STATES not found in tools/k2_remote.py");
  const remote = Array.from(py[1].matchAll(/"([^"]+)"/g), (m) => m[1]);
  assert.deepEqual(P.TEST_STATES, remote);
  assert.equal(P.TEST_STATES[9], firmware[9].toLowerCase());
  // the decoder keeps the retired "PD spec" state, which an older card may name
  const card = P.CARD_STATES.at(-1) === "PD spec" ? P.CARD_STATES.slice(0, -1) : P.CARD_STATES;
  assert.deepEqual(card, firmware.slice(0, card.length));
});
test("charger-test run bit 27: the charger went dark", () => {
  const meta = new Uint8Array(TEST_HEADER2);
  assert.equal(P.decodeChargerTest(testPage(meta, 0, [])).selection.dark, false);
  new DataView(meta.buffer).setUint32(15, ((1 << 27) | 0x7FFFF) >>> 0, true);
  const r = P.decodeChargerTest(testPage(meta, 0, []));
  assert.equal(r.selection.dark, true); assert.equal(r.selection.run_mask, 0x7FFFF);
});
test("charger-test every firmware stage decodes", () => {
  P.TEST_STAGES.forEach((name, stage) => {
    const meta = new Uint8Array(TEST_HEADER2);
    meta[23] = (stage << 2) | 2;   // the wire revision bits stay PD3.x
    const r = P.decodeChargerTest(testPage(meta, 0, []));
    assert.equal(r.stage, name);
  });
});
test("charger-test exact schema2 selection and retained evidence", () => {
  const r = P.decodeChargerTest(TEST_HEADER2);
  assert.equal(r.schema, 2); assert.equal(r.stage, "review");
  assert.equal(r.selection.run_mask, 0x7FFFF);
  assert.equal(r.selection.run.length, 19);
  assert.deepEqual(r.selection.configured, ["pps", "pd3.2-revision"]);
  assert.deepEqual(r.evidence, {
    origin: "run-start", source_session: 0x11223344, raw_header: 0x7181, pdo_count: 7,
    wire_revision_code: 2, wire_revision: "PD3.x",
    source_rmdo: { revision: "3.2", version: "1.7", provenance: "source self-report" },
    advertised: { pps: true, epr_table: true, spr_avs: true, epr_capable: true, partial_epr: true },
    monitor_mv: 36000, physical_cable: { observed: true, max_mv: 50000, max_ma: 5000 },
    spoof_on: true, independent_revision_tested: false,
    ps_rdy: { out_of_band: true, inferred: false, late: true, worst_ms: 700 }, cut_retries: 0, dpdm: "unknown",
    pass_scope: "negotiation and measured voltage only; not rated-current/power or PD revision checks"
  });
  const empty = new Uint8Array(42); empty[0] = 2;
  const e = P.decodeChargerTest(empty);
  assert.deepEqual(e.evidence.ps_rdy, { out_of_band: false, inferred: false, late: false, worst_ms: 0 });
  const quirky = new Uint8Array(empty); quirky[40] = 2; quirky[41] = 255;
  assert.deepEqual(P.decodeChargerTest(quirky).evidence.ps_rdy, { out_of_band: false, inferred: true, late: false, worst_ms: 5100 });
  // bits 3..7 of the same byte: the run's port-cut retries
  const cut = new Uint8Array(empty); cut[40] = 4 | (3 << 3); cut[41] = 35;
  assert.deepEqual(P.decodeChargerTest(cut).evidence.ps_rdy, { out_of_band: false, inferred: false, late: true, worst_ms: 700 });
  assert.equal(P.decodeChargerTest(cut).evidence.cut_retries, 3);
  cut[40] = 31 << 3;   // the run's count saturates at 31; older firmware sends this and the D+/D- check stays "unknown"
  assert.equal(P.decodeChargerTest(cut).evidence.cut_retries, 31);
  assert.equal(P.decodeChargerTest(cut).evidence.ps_rdy.late, false);
  assert.equal(P.decodeChargerTest(cut).evidence.dpdm, "unknown");
  // run-selected bits 30..31: the D+/D- check of this attach (0 not read, 1 open, 2 short); the level and the selection read as before
  for (const [bits, word] of [[0, "unknown"], [1, "open"], [2, "short"]]) {
    const d = new Uint8Array(empty); new DataView(d.buffer).setUint32(15, ((bits << 30) | (2 << 28) | 1) >>> 0, true);
    const r = P.decodeChargerTest(d);
    assert.equal(r.evidence.dpdm, word); assert.equal(r.selection.run_level, "deep"); assert.equal(r.selection.run_mask, 1);
  }
  assert.equal(e.evidence.cut_retries, 0);
  assert.equal(e.evidence.origin, "no-run"); assert.equal(e.evidence.source_rmdo, null);
  assert.deepEqual(e.selection.run, []); assert.deepEqual(e.steps, []);
});

// Firmware up to v1.0-400 sends a 40-byte schema-2 header (no ps_rdy timing bytes); the decoder tells the shapes
// apart by length (40/56 old, 42/58 new) and reports ps_rdy as null for the old one.
test("charger-test old 40-byte schema2 header still decodes", () => {
  const old = TEST_HEADER2.slice(0, 40);
  const r = P.decodeChargerTest(old);
  assert.equal(r.schema, 2); assert.equal(r.stage, "review");
  assert.equal(r.evidence.pdo_count, 7); assert.equal(r.evidence.monitor_mv, 36000);
  assert.equal(r.evidence.ps_rdy, null);
  assert.equal(r.evidence.cut_retries, 0);
  const paged = P.decodeChargerTest(testPage(old, 0, [TEST_ROWS[0]]));
  const fresh = P.decodeChargerTest(testPage(TEST_HEADER2, 0, [TEST_ROWS[0]]));
  assert.equal(paged.count, 1);
  assert.deepEqual(paged.steps, fresh.steps);
  assert.equal(fresh.evidence.ps_rdy.worst_ms, 700);
  assert.throws(() => P.decodeChargerTest(TEST_HEADER2.slice(0, 41)), P.FrameError);
});

test("charger-test schema2 pages, error detail keeps algorithm identity", async () => {
  const { remote, sent } = chargerRig([TEST_HEADER2, ...TEST_ROWS.map((r, i) => testPage(TEST_HEADER2, i, [r])), TEST_HEADER2]);
  const r = await remote.chargerTest("results");
  assert.deepEqual(r.steps.map((s) => s.algorithm), ["qc3", "pps", "afc"]);
  assert.deepEqual(r.steps.map((s) => s.group), ["qc3", "pd", "afc"]);
  assert.deepEqual(r.steps.map((s) => s.protocol), ["qc3", "pps", "afc"]);
  assert.equal(r.steps[2].detail_reason, "no response");
  assert.equal(r.steps[2].explanation, "request failed");
  assert.deepEqual(sent, [[0x0B, [2]], ...[0, 1, 2].map((i) => [0x0B, [2, i, 4, 3, 2, 1, 8, 7, 6, 5]]), [0x0B, [2]]]);
  for (const code of [11, 12, 13]) {
    const row = new Uint8Array(TEST_ROWS[0]); row[0] = code;
    assert.match(P.decodeChargerTest(testPage(TEST_HEADER2, 0, [row])).steps[0].protocol, /-5v-handshake$/);
  }
});

// 0x0B req [3] (the charger-test view): the same bytes as tests/test_k2_remote_charger_test.py VIEW.
const TEST_VIEW = [4, 2, 1, 0x03, 0x30, 0xDC, 0x05, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 9, 2, 0, 0, 0, 7, 0, 3, 0, 3, 0x84, 0x32,
  ...[..."Press again to start"].map((c) => c.charCodeAt(0))];
test("charger-test view decodes the screen as data", async () => {
  const v = P.decodeChargerTestView(u8(...TEST_VIEW));
  assert.deepEqual([v.stage, v.cursor, v.rows, v.on_screen, v.confirming, v.confirm_left_ms], ["review", 2, 1, true, true, 1500]);
  assert.equal(v.message, "Press again to start");
  assert.deepEqual(v.preview, { runnable: 9, skipped: 2, refusal: "none", refusal_mv: 0 });
  assert.deepEqual(v.sweep_points, { pps: 7, avs: 3 });
  assert.deepEqual(v.guard, { topology: "direct", run_guard: 0x84 });
  assert.deepEqual(v.wait, { elapsed_ms: 0, total_ms: 0, retry: false, paused: false });
  assert.equal(v.rmdo, "3.2"); assert.equal(v.armed_is_pick, true); assert.equal(v.cable_armed, false);
  assert.equal(v.legacy_units, false);   // the Huawei/Samsung switch: off (hidden) is the fresh K2's default
  const shown = new Uint8Array(TEST_VIEW); shown[4] |= 0x80;   // flags bit 15: shown
  assert.equal(P.decodeChargerTestView(shown).legacy_units, true);
  assert.deepEqual(v.resume, { pending: false, auto: false, gate_ready: false, held: false, behind_cable: false, rd: false });
  const w = new Uint8Array(TEST_VIEW.slice(0, 30));
  w[0] = 13; new DataView(w.buffer).setUint16(3, 0x0C09, true); new DataView(w.buffer).setUint16(7, 4200, true);
  new DataView(w.buffer).setUint16(9, 15000, true); w[20] = 8; new DataView(w.buffer).setUint16(21, 8470, true);
  const d = P.decodeChargerTestView(w);
  assert.equal(d.stage, "waiting"); assert.deepEqual(d.wait, { elapsed_ms: 4200, total_ms: 15000, retry: true, paused: true });
  assert.equal(d.preview.refusal, "load attached"); assert.equal(d.preview.refusal_mv, 8470); assert.equal(d.self_supplied, true);
  assert.equal(d.message, "");
  assert.throws(() => P.decodeChargerTestView(u8(...TEST_VIEW.slice(0, 29))), P.FrameError);
  assert.throws(() => P.decodeChargerTestView(u8(...TEST_VIEW, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41, 0x41)), P.FrameError);
  const badStage = new Uint8Array(TEST_VIEW); badStage[0] = 99;
  assert.throws(() => P.decodeChargerTestView(badStage), P.FrameError);
  const { remote, sent } = chargerRig([TEST_VIEW, TEST_NOW_ROW]);
  assert.equal((await remote.chargerTest("view")).stage, "review");
  assert.deepEqual(sent, [[0x0B, [3]], [0x0B, [10]]]);
});

// 0x0B req [10] (the now): the vectors of tests/test_k2_remote_charger_test.py and test_remote_proto.cpp.
const TEST_NOW_ROW = [0, 0, 0, 0, 0];
const text = (s) => [...s].map((c) => c.charCodeAt(0));
const TEST_NOW_SPEC = [3, 2, 2, 0x54, 0x1F, ...text("PPS 8.02V")];
const TEST_NOW_CEILING = [2, 0, 0, 0, 0, ...text("SVOOC ceiling")];
test("charger-test now names the interlude and the spec point", async () => {
  assert.deepEqual(P.decodeChargerTestNow(u8(...TEST_NOW_SPEC)),
    { interlude: "spec", name: "PPS 8.02V", spec_point: { what: "pps", pos: 2, mv: 8020 }, sweep: null });
  assert.deepEqual(P.decodeChargerTestNow(u8(...TEST_NOW_CEILING)), { interlude: "ceiling", name: "SVOOC ceiling", spec_point: null, sweep: null });
  assert.deepEqual(P.decodeChargerTestNow(u8(...TEST_NOW_ROW)), { interlude: "row", name: null, spec_point: null, sweep: null });   // older firmware too
  // a sweep row in flight: 53 % of its range, 7400 mV out; 0 % at the low end still carries its setpoint
  assert.deepEqual(P.decodeChargerTestNow(u8(0, 0, 53, 0xE8, 0x1C)), { interlude: "row", name: null, spec_point: null, sweep: { pct: 53, set_mv: 7400 } });
  assert.deepEqual(P.decodeChargerTestNow(u8(0, 0, 0, 0xE4, 0x0C)).sweep, { pct: 0, set_mv: 3300 });
  assert.equal((await chargerRig([TEST_HEADER2, [0, 0, 53, 0xE8, 0x1C]]).remote.chargerTest("status")).now.sweep.set_mv, 7400);
  assert.equal(P.decodeChargerTestNow(u8(1, 0, 0, 0, 0, ...text("Charger ID"))).interlude, "probe");
  assert.equal(P.decodeChargerTestNow(u8(3, 4, 0, 0, 0, ...text("Hard Reset"))).spec_point.what, "hard-reset");
  for (const bad of [TEST_NOW_ROW.slice(0, 4), [...TEST_NOW_CEILING, 0x41], [4, 0, 0, 0, 0], [3, 5, 0, 0, 0], [...TEST_NOW_CEILING.slice(0, 17), 0xFF]])
    assert.throws(() => P.decodeChargerTestNow(u8(...bad)), P.FrameError);
  // status and view carry it next to the unchanged index; an older firmware leaves it out
  const a = chargerRig([TEST_HEADER2, TEST_NOW_SPEC]);
  const s = await a.remote.chargerTest("status");
  assert.equal(s.now.spec_point.mv, 8020); assert.equal(s.current, 1);
  assert.deepEqual(a.sent, [[0x0B, [2]], [0x0B, [10]]]);
  assert.equal((await chargerRig([TEST_VIEW, TEST_NOW_CEILING]).remote.chargerTest("view")).now.name, "SVOOC ceiling");
  for (const status of [P.STATUS.BAD_ARG, P.STATUS.BAD_LENGTH]) {
    assert.equal("now" in (await chargerRig([TEST_HEADER2, new P.RemoteError(status, 0x0B)]).remote.chargerTest("status")), false);
    assert.equal("now" in (await chargerRig([TEST_VIEW, new P.RemoteError(status, 0x0B)]).remote.chargerTest("view")), false);
  }
  await assert.rejects(() => chargerRig([TEST_HEADER2, new P.RemoteError(P.STATUS.BUSY, 0x0B)]).remote.chargerTest("status"), P.RemoteError);
});

test("charger-test view on older firmware reports the missing form", async () => {
  for (const status of [P.STATUS.BAD_ARG, P.STATUS.BAD_LENGTH]) {
    const { remote } = chargerRig([new P.RemoteError(status, 0x0B)]);
    await assert.rejects(() => remote.chargerTest("view"), (e) => e instanceof P.FrameError && /older than/.test(e.message));
  }
  const { remote } = chargerRig([new P.RemoteError(P.STATUS.BUSY, 0x0B)]);
  await assert.rejects(() => remote.chargerTest("view"), (e) => e instanceof P.RemoteError);
});

test("charger-test unavailable revisions only SKIP with concrete reasons; UFCS and VIVO run", async () => {
  const meta = new Uint8Array(TEST_HEADER2); meta[11] = meta[12] = 5; meta[9] = 5;
  const skipRows = [16, 17, 18].map((a) => u8(a, 0, 0, 0, 0, 0, 0, 0, 0, 4, 20, 0, 0, 0, 0, 0));
  const runRows = [
    u8(14, 0, 0, 0x88, 0x13, 0, 0, 0, 0, 4, 11, 6, 0, 0, 0, 0),   // UFCS skipped (request failed)
    u8(15, 0, 0, 0, 0, 0, 0, 0, 0, 4, 55, 0, 0, 0, 0, 0)          // VIVO skipped (VID not OPPO/OnePlus/vivo)
  ];
  const rows = [...skipRows, ...runRows];
  const { remote } = chargerRig([meta, ...rows.map((r, i) => testPage(meta, i, [r])), meta]);
  const r = await remote.chargerTest("results");
  assert.deepEqual(r.steps.map((s) => s.result), Array(5).fill("skip"));
  assert.deepEqual(r.steps.slice(0, 3).map((s) => s.explanation), ["No independent PD3.0 test", "No independent PD3.1 test",
    "No independent PD3.2 test"]);
  assert.equal(r.steps[3].reason, "request failed");
  assert.equal(r.steps[4].reason, "VID not OPPO/OnePlus/vivo");
  for (const row of skipRows) {
    const bad = new Uint8Array(row); bad[9] = 2; bad[10] = 0;
    assert.throws(() => P.decodeChargerTest(testPage(meta, 0, [bad])), P.FrameError);
    bad[9] = 4; bad[10] = 4;
    assert.throws(() => P.decodeChargerTest(testPage(meta, 0, [bad])), P.FrameError);
  }
  // a row contradicting the negotiated wire revision only warns (k2proto.js, like k2_remote.py), it still decodes
  const wrongWire = new Uint8Array(TEST_ROWS[0]); wrongWire[0] = 0;
  const warn = console.warn, warned = [];
  console.warn = (...a) => warned.push(a.join(" "));
  try { assert.doesNotThrow(() => P.decodeChargerTest(testPage(meta, 0, [wrongWire]))); } finally { console.warn = warn; }
  assert.ok(warned.length > 0, "the wire mismatch is warned");
});

test("charger-test schema2: every EPR skip names its reason (mirrors ct::explanation)", () => {
  const meta = new Uint8Array(TEST_HEADER2); meta[15] = 4; meta[16] = 0; meta[17] = 8; meta[18] = 0;   // mask: EPR fixed (2) and EPR AVS (19)
  const cases = [[2, 8, 22, 0, "EPR: cable not 50V 5A"], [2, 9, 3, 144, "EPR: above K2's 36V monitor"],
    [2, 9, 3, 145, "EPR: above K2's 48V monitor"], [19, 10, 3, 144, "EPR: above K2's 36V monitor"],
    [2, 0, 27, 139, "no EPR bit in RDO"], [2, 0, 27, 137, "cable not EPR capable"],
    [19, 0, 27, 0, "EPR: entry refused"], [2, 0, 28, 0, "EPR: no PD contract"], [2, 0, 2, 0, "EPR: not offered"]];
  for (const [code, pos, why, detail, text] of cases) {
    const row = u8(code, pos, 0, 0x90, 0x8C, 0, 0, 0, 0, 4, why, detail, 0, 0, 0, 0);
    const step = P.decodeChargerTest(testPage(meta, 0, [row])).steps[0];
    assert.equal(step.explanation, text, JSON.stringify([code, pos, why, detail]));
    if (detail >= 136) assert.equal(step.detail_reason, text);
  }
});

test("charger-test schema2: draft bit 31 is the PPS deep sweep flag, not a test", () => {
  const h = new Uint8Array(TEST_HEADER2);
  const plain = P.decodeChargerTest(h).selection;
  h[22] |= 0x80;   // remote_proto.hpp: draft_selected bit 31 = the PPS deep sweep on
  const sel = P.decodeChargerTest(h).selection;
  assert.equal(sel.pps_sweep, true);
  assert.equal(plain.pps_sweep, false);
  assert.equal(sel.configured_mask, plain.configured_mask);
  assert.deepEqual(sel.configured, plain.configured);
});

test("charger-test schema2: draft bits 28..29 are the level of the next run, not tests", () => {
  const h = new Uint8Array(TEST_HEADER2);
  const plain = P.decodeChargerTest(h).selection;
  assert.equal(plain.level, "medium");   // 0 = Medium, what every older firmware sends
  for (const [bits, name] of [[0x10, "light"], [0x20, "deep"]]) {
    const l = new Uint8Array(TEST_HEADER2); l[22] |= bits;
    const sel = P.decodeChargerTest(l).selection;
    assert.equal(sel.level, name);
    assert.equal(sel.configured_mask, plain.configured_mask);
  }
  assert.equal(P.CMD.CHARGER_LEVEL, 0x5B);
  assert.equal(P.CMD.CHARGER_SWEEP_DEPTH, 0x5D);
  // run_selected bits 28..29: the level the run in hand ran at, apart from the draft's
  assert.equal(plain.run_level, "medium");
  const r = new Uint8Array(TEST_HEADER2); r[18] |= 0x10;
  const rs = P.decodeChargerTest(r).selection;
  assert.equal(rs.run_level, "light");
  assert.equal(rs.level, "medium");
  assert.equal(rs.run_mask, plain.run_mask);
  const bad = new Uint8Array(TEST_HEADER2); bad[18] |= 0x30;
  assert.throws(() => P.decodeChargerTest(bad), P.FrameError);
});

test("charger-test schema2: draft bit 30 is the AVS deep sweep flag, not a test", () => {
  const h = new Uint8Array(TEST_HEADER2);
  const plain = P.decodeChargerTest(h).selection;
  h[22] |= 0x40;   // remote_proto.hpp: draft_selected bit 30 = the AVS deep sweep on
  const sel = P.decodeChargerTest(h).selection;
  assert.equal(sel.avs_sweep, true);
  assert.equal(plain.avs_sweep, false);
  assert.equal(sel.configured_mask, plain.configured_mask);
  assert.deepEqual(sel.configured, plain.configured);
});

test("charger-test schema2: draft bit 27 is the SCP deep sweep flag, not a test", () => {
  const h = new Uint8Array(TEST_HEADER2);
  const plain = P.decodeChargerTest(h).selection;
  h[22] |= 0x08;   // remote_proto.hpp: draft_selected bit 27 = the SCP deep sweep on
  const sel = P.decodeChargerTest(h).selection;
  assert.equal(sel.scp_sweep, true);
  assert.equal(plain.scp_sweep, false);
  assert.equal(sel.configured_mask, plain.configured_mask);
  assert.equal(P.CMD.CHARGER_SCP_SWEEP, 0x5E);
});

test("charger-test sweep row: flags bit 5, the detail byte is the recorded point count", () => {
  // remote_proto.hpp: a deep-sweep row sets flags bit 5; its detail byte is then the point count, not the
  // in-RAM kDetailSweep marker 161. 61 points must read as 61.
  const sweepRow = u8(4, 6, 0x20, 0x88, 0x13, 0x88, 0x13, 0xC2, 0x51, 2, 0, 61, 0x40, 0x32, 0xDC, 0xC0);
  const step = P.decodeChargerTest(testPage(TEST_HEADER2, 0, [sweepRow])).steps[0];
  assert.equal(step.sweep, true);
  assert.equal(step.detail, 61);
  assert.equal(step.detail_reason, "deep sweep (61 points)");
  // the SCP sweep row (group 6) sets bit 5 too: the detail is its point count, not an engine failure code
  const scpRow = u8(10, 0, 0x20, 0x94, 0x11, 0xB8, 0x0B, 0xF8, 0x2A, 2, 0, 71, 0x94, 0x11, 0xF8, 0x2A);
  const scp = P.decodeChargerTest(testPage(TEST_HEADER2, 0, [scpRow])).steps[0];
  assert.deepEqual([scp.sweep, scp.detail_reason], [true, "deep sweep (71 points)"]);
  // a QC3 sweep row (algorithm 6) keeps no cells, so no point count on the wire: no "(0 points)" (Blade H1 bank, 2026-12-16)
  const qc3Row = u8(6, 0, 0x20, 0xE8, 0x35, 0, 0, 0xFC, 0x34, 3, 11, 0, 0x10, 0x0E, 0x20, 0x4E);
  const qc3 = P.decodeChargerTest(testPage(TEST_HEADER2, 0, [qc3Row])).steps[0];
  assert.deepEqual([qc3.sweep, qc3.detail_reason], [true, "deep sweep"]);
  const allFlags = u8(4, 6, 0x3F, 0x88, 0x13, 0x88, 0x13, 0xC2, 0x51, 2, 0, 61, 0x40, 0x32, 0xDC, 0xC0);
  assert.equal(P.decodeChargerTest(testPage(TEST_HEADER2, 0, [allFlags])).steps[0].sweep, true);
  const bit7 = u8(4, 6, 0x80, 0x88, 0x13, 0x88, 0x13, 0xC2, 0x51, 2, 0, 61, 0x40, 0x32, 0xDC, 0xC0);
  assert.throws(() => P.decodeChargerTest(testPage(TEST_HEADER2, 0, [bit7])), /invalid charger-test row/);
  // bit 6: the Xiaomi unit's flag ("mi"; a row without it has no key)
  const mi = u8(4, 6, 0x40, 0x88, 0x13, 0x88, 0x13, 0xC2, 0x51, 2, 0, 0, 0x64, 0x32, 0xDC, 0xC0);
  assert.equal(P.decodeChargerTest(testPage(TEST_HEADER2, 0, [mi])).steps[0].mi, true);
  assert.equal("mi" in step, false);
  // Reason::ProgCheck (53): the detail byte is progcheck's flag bits, never a sink code
  const prog = u8(4, 6, 0x00, 0x88, 0x13, 0x88, 0x13, 0xC2, 0x51, 2, 53, 10, 0x40, 0x32, 0xDC, 0xC0);
  const pc = P.decodeChargerTest(testPage(TEST_HEADER2, 0, [prog])).steps[0];
  assert.equal(pc.reason, "transition check");
  assert.equal(pc.detail_reason, "slow rise, level off");
  assert.equal(pc.explanation, "slow rise");
  // older firmware: no bit 5, the kDetailSweep marker 161 in the detail byte
  const oldRow = u8(0, 6, 0x00, 0x88, 0x13, 0x88, 0x13, 0xC2, 0x51, 2, 0, 161, 0x40, 0x32, 0xDC, 0xC0);
  const legacy = P.decodeChargerTest(testPage(TEST_HEADER, 0, [oldRow])).steps[0];
  assert.equal(legacy.sweep, false);
  assert.equal(legacy.detail_reason, "deep sweep");
});

test("charger-test schema2 rejects malformed shapes, unknown masks and unselected rows", () => {
  const good = testPage(TEST_HEADER2, 0, [TEST_ROWS[0]]);
  for (const [at, value] of [[0, 3], [11, 107], [23, 0x42], [39, 12], [18, 0xC0], [22, 0x30], [22, 0x04],
                            [42, 20], [43, 12], [44, 0x80], [51, 5], [52, 63]]) {   // 63 = one past the last reason (62 = MaxRefused); [22, 0x30] = draft bits 28..29 = 3, no level; [22, 0x04] = draft bit 26, below the SCP sweep's bit 27
    const bad = new Uint8Array(good); bad[at] = value;
    assert.throws(() => P.decodeChargerTest(bad), P.FrameError, "offset " + at);
  }
  const unselected = new Uint8Array(good); unselected[15] &= ~(1 << 6);
  assert.throws(() => P.decodeChargerTest(unselected), P.FrameError);
  for (const bad of [TEST_HEADER2.slice(0, 39), u8(...TEST_HEADER2, 0), u8(...good, ...TEST_ROWS[0]), good.slice(0, -1)])
    assert.throws(() => P.decodeChargerTest(bad), P.FrameError);
});

test("charger-test reason 54 is the open-lines cause: a skip that says so in one cell word", () => {
  const row = new Uint8Array(TEST_ROWS[1]);
  row[9] = 4; row[10] = 54;
  const step = P.decodeChargerTest(testPage(TEST_HEADER2, 0, [row])).steps[0];
  assert.equal(step.result, "skip"); assert.equal(step.reason, "D+/D- open: flip or data cable");
  assert.equal(step.explanation, "lines open");
});

test("charger-test reason 44 is 'needs load': a PPS row skipped with the collapse voltage decodes", () => {
  // pattern pps-off-at-no-load (splitter run 2026-11-10): Reason::NeedsLoad (#44) is a Skip, not a source-lost fail
  const row = new Uint8Array(TEST_ROWS[1]);
  row[7] = 1800 & 0xFF; row[8] = 1800 >> 8;   // measured 1.8 V
  row[9] = 4; row[10] = 44;                   // skip, why 44
  const step = P.decodeChargerTest(testPage(TEST_HEADER2, 0, [row])).steps[0];
  assert.equal(step.result, "skip"); assert.equal(step.reason, "needs load");
  assert.equal(step.explanation, "needs load"); assert.equal(step.measured_mv, 1800);
});

test("charger-test reasons 45/46 (PPS coverage): floor and step resolution decode", () => {
  // ROADMAP "PPS coverage": 45 = Floored (a low edge the source cannot reach), 46 = StepResolution (a +20 mV PPS
  // step not followed; the detail byte is the measured move in mV)
  assert.equal(P.TEST_REASONS[45], "floored above target");
  assert.equal(P.TEST_REASONS[46], "step resolution");
  assert.equal(P.TEST_REASONS[51], "output folds back");   // Folded: a pass on the folded side of a voltage fold
  assert.equal(P.TEST_REASONS[57], "output dips");         // Dips: a sweep's one-point dip it climbed back from
  assert.equal(P.TEST_REASONS[58], "VBUS lost, no handshake");   // CutNoReply: a cut row whose retry got no reply
  const row = new Uint8Array(TEST_ROWS[1]);
  row[3] = 3300 & 0xFF; row[4] = 3300 >> 8;         // target 3.3 V
  row[7] = 5000 & 0xFF; row[8] = 5000 >> 8;          // measured 5.0 V (the floor)
  row[9] = 3; row[10] = 45;                          // fail, why 45
  let step = P.decodeChargerTest(testPage(TEST_HEADER2, 0, [row])).steps[0];
  assert.equal(step.result, "fail"); assert.equal(step.reason, "floored above target");
  assert.equal(step.explanation, "floored above target"); assert.equal(step.measured_mv, 5000);
  row[10] = 46; row[11] = 100;                       // why 46, detail 100 mV
  step = P.decodeChargerTest(testPage(TEST_HEADER2, 0, [row])).steps[0];
  assert.equal(step.reason, "step resolution"); assert.equal(step.explanation, "step resolution 100mV");
  assert.equal(step.detail, 100);
});

test("charger-test evidence, draft and final metadata races abort rather than mix snapshots", async () => {
  for (const at of [15, 19, 23, 24, 25, 26, 28, 30, 32, 33, 37, 39]) {
    const bad = testPage(TEST_HEADER2, 0, [TEST_ROWS[0]]); bad[at] ^= 1;
    const { remote } = chargerRig([TEST_HEADER2, bad]);
    await assert.rejects(remote.chargerTest("results"), P.FrameError, "offset " + at);
  }
  const end = new Uint8Array(TEST_HEADER2); end[19] ^= 1;
  const { remote } = chargerRig([TEST_HEADER2, ...TEST_ROWS.map((r, i) => testPage(TEST_HEADER2, i, [r])), end]);
  await assert.rejects(remote.chargerTest("results"), P.FrameError);
});

test("charger-test schema2 maximum and empty retrieval are bounded", async () => {
  const meta = new Uint8Array(TEST_HEADER2); meta[11] = meta[12] = 106;
  const { remote, sent } = chargerRig([meta, ...Array.from({ length: 106 }, (_, i) => testPage(meta, i, [TEST_ROWS[0]])), meta]);
  assert.equal((await remote.chargerTest("results")).steps.length, 106);
  assert.equal(sent.length, 108);
  const empty = new Uint8Array(42); empty[0] = 2;
  const e = chargerRig([empty, empty]);
  assert.deepEqual((await e.remote.chargerTest("results")).steps, []);
  assert.equal(e.sent.length, 2);
});

test("charger-test schema1 fallback preserves layout and labels missing evidence honestly", async () => {
  for (const status of [P.STATUS.BAD_LENGTH, P.STATUS.BAD_ARG]) {
    const { remote, sent } = chargerRig([new P.RemoteError(status, 0x0B), TEST_HEADER, TEST_NOW_ROW]);
    const r = await remote.chargerTest("status");
    assert.equal(r.schema, 1); assert.equal(r.selection, null); assert.equal(r.stage, null); assert.equal(r.evidence, null);
    assert.deepEqual(sent, [[0x0B, [2]], [0x0B, []], [0x0B, [10]]]);
  }
  const legacyRows = TEST_ROWS.map((r, i) => u8([2, 0, 4][i], ...r.slice(1)));
  const { remote, sent } = chargerRig([TEST_HEADER, testPage(TEST_HEADER, 0, legacyRows.slice(0, 2)),
    testPage(TEST_HEADER, 2, legacyRows.slice(2)), TEST_HEADER]);
  const r = await remote.chargerTest("results");
  assert.deepEqual(r.steps.map((s) => s.protocol), ["qc3", "pd-pps", "afc"]);
  assert.equal(r.evidence, null);
  assert.deepEqual(sent, [[0x0B, [2]], [0x0B, [0, 4, 3, 2, 1, 8, 7, 6, 5]],
    [0x0B, [2, 4, 3, 2, 1, 8, 7, 6, 5]], [0x0B, []]]);
});

test("charger-test never falls back on busy, timeout or corrupt data; no active operations", async () => {
  for (const err of [new P.RemoteError(P.STATUS.BUSY, 0x0B), new P.RemoteTimeout(), u8(1, 2)]) {
    const { remote, sent } = chargerRig([err]);
    await assert.rejects(remote.chargerTest("status"));
    assert.equal(sent.length, 1);
  }
  const { remote, sent } = chargerRig([]);
  for (const op of ["start", "run", "reset", "select", "spoof"])
    await assert.rejects(remote.chargerTest(op), RangeError);
  assert.equal(sent.length, 0);
});

// ---- RLE565 and screenshots -------------------------------------------------------------------

test("rle565 runs and literals", () => {
  assert.deepEqual([...P.rle565Decode(u8(0x02, 0x34, 0x12, 0x81, 0x01, 0x00, 0x02, 0x00), 5)],
    [0x1234, 0x1234, 0x1234, 1, 2]);
});

test("rle565 matches the firmware vector (100 equal pixels)", () => {
  const px = P.rle565Decode(u8(99, 5, 0), 100);
  assert.equal(px.length, 100);
  assert.ok(px.every((v) => v === 5));
});

test("rle565 rejects truncated tokens and wrong counts", () => {
  assert.throws(() => P.rle565Decode(u8(0x05, 0x34), 6), P.FrameError);
  assert.throws(() => P.rle565Decode(u8(0x82, 1, 0, 2, 0), 3), P.FrameError);
  assert.throws(() => P.rle565Decode(u8(0x00, 1, 0), 2), P.FrameError);
});

test("screen info", () => {
  assert.deepEqual(P.decodeScreenInfo(u8(240, 0, 240, 0, 16, 15, 1)),
    { width: 240, height: 240, strip_rows: 16, num_strips: 15 });
  assert.throws(() => P.decodeScreenInfo(u8(240, 0, 240, 0, 16, 14, 1)), P.FrameError);
  assert.throws(() => P.decodeScreenInfo(u8(240, 0, 240, 0, 16, 15, 2)), P.FrameError);
});

test("rgb565 to rgba expansion", () => {
  assert.deepEqual([...P.rgb565ToRgba([0xFFFF, 0x0000, 0xF800, 0x07E0, 0x001F])],
    [255, 255, 255, 255, 0, 0, 0, 255, 255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255]);
});

// ---- link: seq matching, log skipping, bootloader, timeout, busy retry -------------------------

// A transport whose replies are scripted per request: replies(req) -> array of frames to feed.
// Functional rig: every reply is scripted, so the tests count work, not time -- the wall-clock watchdogs
// are off (timeoutMs/streamTimeoutMs 0) and cannot fire on a loaded host; the timeout tests below pass
// their own small values on purpose (they test the watchdog itself).
function rig(replies, opts = {}) {
  const sent = [];
  const logs = [];
  let boot = 0;
  const link = new P.Link({
    send: async (f) => {
      sent.push(f);
      const out = replies(f, sent.length) || [];
      for (const r of out) setImmediate(() => link.feed(r));
    },
  }, { timeoutMs: 0, streamTimeoutMs: 0, busyPollMs: 5, screenshotBusyMs: 20, ...opts });
  link.onLog = (t) => logs.push(t);
  link.onBootloader = () => { boot++; };
  return { link, sent, logs, boots: () => boot };
}

test("link skips log text and stale responses", async () => {
  const { link, sent, logs } = rig((f) => [LOG, rsp(1, 99, 0), LOG, rsp(1, f[3], 0, [1])]);
  const r = await link.call(P.CMD.PING);
  assert.equal(r.seq, 1);
  assert.deepEqual([...sent[0].slice(0, 5)], [0xA5, 0x4B, 0x01, 0x01, 0x00]);
  assert.equal(logs.length, 2);
  assert.equal(logs[0], "[SYS] Heartbeat: up=2s presses=0 page=0\n");
});

test("link seq increments and never hits 0", async () => {
  const { link, sent } = rig((f) => [rsp(1, f[3], 0)]);
  await link.call(P.CMD.PING);
  await link.call(P.CMD.PING);
  assert.deepEqual(sent.map((f) => f[3]), [1, 2]);
  link.seq = 255;
  await link.call(P.CMD.PING);
  assert.equal(sent[2][3], 1);
});

test("a response to another command with the same seq is ignored", async () => {
  const { link } = rig((f) => [rsp(3, f[3], 0, [9]), rsp(1, f[3], 0, [1])]);
  const r = await link.call(P.CMD.PING);
  assert.equal(r.cmd, 1);
});

test("bootloader reply rejects the call and fires onBootloader", async () => {
  const { link, boots } = rig(() => [BOOT]);
  await assert.rejects(link.call(P.CMD.PING), P.BootloaderDetected);
  assert.equal(boots(), 1);
});

test("timeout", async () => {
  const { link } = rig(() => [], { timeoutMs: 30 });
  await assert.rejects(link.call(P.CMD.PING), P.RemoteTimeout);
});

test("error status rejects with RemoteError", async () => {
  const { link } = rig((f) => [rsp(2, f[3], 4)]);
  await assert.rejects(link.call(P.CMD.BUTTON, u8(1, 100, 0)),
    (e) => e instanceof P.RemoteError && e.status === P.STATUS.BUSY);
});

test("busy is retried within the limit, then succeeds", async () => {
  let n = 0;
  const { link, sent } = rig((f) => [rsp(2, f[3], ++n < 3 ? 4 : 0)]);
  // the retry budget is wall-clock by design and covered by the give-up test below; this functional test
  // keeps a budget no host load can exhaust, so it cannot flake under `make gate`
  await link.call(P.CMD.BUTTON, u8(1, 100, 0), { busyMs: 60000 });
  assert.equal(sent.length, 3);
  assert.deepEqual(sent.map((f) => f[3]), [1, 2, 3]);
});

test("busy gives up after the limit", async () => {
  const { link } = rig((f) => [rsp(2, f[3], 4)]);
  await assert.rejects(link.call(P.CMD.BUTTON, u8(1, 100, 0), { busyMs: 20 }),
    (e) => e instanceof P.RemoteError && e.status === P.STATUS.BUSY);
});

test("calls are serialised: the second request waits for the first answer", async () => {
  const order = [];
  const { link } = rig((f) => { order.push(`send${f[3]}`); return [rsp(1, f[3], 0)]; });
  await Promise.all([link.call(P.CMD.PING).then(() => order.push("done1")),
    link.call(P.CMD.PING).then(() => order.push("done2"))]);
  assert.deepEqual(order, ["send1", "done1", "send2", "done2"]);
});

test("feeding frames without a pending call only routes log text", () => {
  const { link, logs } = rig(() => []);
  link.feed(LOG);
  link.feed(new Uint8Array(64));
  link.feed(rsp(1, 5, 0));
  assert.equal(logs.length, 1);
});

test("unsolicited bootloader frame fires onBootloader once per frame", () => {
  const { link, boots } = rig(() => []);
  link.feed(BOOT);
  assert.equal(boots(), 1);
});

// ---- the K2 commands over the link --------------------------------------------------------------

const STATE_PAYLOAD = [1, 2, 2, 4, 1, 2, 1, 1, 0x20, 0x4E, 0, 0, 0x24, 0xFA, 0xFF, 0xFF, 0x45, 0x23, 0x01, 0, 7, 0, 0, 0];

test("K2Remote.state / ping / setPage / debugPdos / button / action / log request bytes", async () => {
  const { link, sent } = rig((f) => [rsp(f[2], f[3], 0, f[2] === 3 ? STATE_PAYLOAD : f[2] === 9 ? [1] : [])]);
  const k = new P.K2Remote(link);
  assert.equal((await k.state()).vbus_mv, 20000);
  await k.setPage(2);
  await k.debugPdos(7);
  await k.button("plus", 700);
  await k.action("energy-reset");
  assert.equal(await k.log(false), true);
  assert.deepEqual([...sent[1].slice(0, 6)], [0xA5, 0x4B, 7, 2, 1, 2]);
  assert.deepEqual([...sent[2].slice(0, 6)], [0xA5, 0x4B, 0x20, 3, 1, 7]);
  assert.deepEqual([...sent[3].slice(0, 8)], [0xA5, 0x4B, 2, 4, 3, 3, 0xBC, 0x02]);   // plus, 700 ms
  assert.deepEqual([...sent[4].slice(0, 6)], [0xA5, 0x4B, 6, 5, 1, 3]);
  assert.deepEqual([...sent[5].slice(0, 6)], [0xA5, 0x4B, 9, 6, 1, 0]);
});

// GET_STATE [1]: the same 33-byte vector as tests/test_remote_proto.cpp and tests/test_k2_remote_state_parts.py.
const SESSION_PAYLOAD = [0x02, 0x01, 0, 0, 0x04, 0x03, 0, 0, 1, 0x88, 0x13, 0x20, 0x4E, 0xB8, 0x0B,
                         4, 1, 3, 2, 1, 0x54, 0x0B, 1, 10, 0xFF, 0xFF, 0x05, 3, 7, 2, 0x14, 2, 4];

test("decodeSession reads every field of GET_STATE part 1", () => {
  const s = P.decodeSession(Uint8Array.from(SESSION_PAYLOAD));
  assert.equal(s.mah, 258);
  assert.equal(s.elapsed_s, 772);
  assert.deepEqual(s.proto, { kind: "pd-fixed", limit_ma: 5000, max_mv: 20000 });
  assert.equal(s.typec_ma, 3000);
  assert.equal(s.busy, "pd-hold");
  assert.equal(s.fc_release, true);
  assert.equal(s.topology, "direct-receptacle");
  assert.equal(s.wait_kind, "charger-waiting");
  assert.equal(s.pd_none_why, "sink-silent-source-offered");
  assert.equal(s.open_cc_mv, 2900);
  assert.deepEqual(s.ui, { stack: ["connection"], tab: "cable", popup: true, details: false, sel: 3, count: 7 });
  assert.equal(s.home_window, "10m");
  assert.deepEqual(Object.keys(s.flags).filter((k) => s.flags[k]), ["em_scanning", "em_quiet"]);
  assert.equal(s.pc_link, "host");
  assert.equal(s.ring_target, "link");
});

test("decodeSession: no ring overlay, and a build before the byte, read null", () => {
  const p = Uint8Array.from(SESSION_PAYLOAD);
  p[32] = 0;
  assert.equal(P.decodeSession(p).ring_target, null);
  assert.equal(P.decodeSession(Uint8Array.from(SESSION_PAYLOAD.slice(0, 32))).ring_target, null);
});

test("decodeSession: pc_link names, and a build before the byte reads none", () => {
  const p = Uint8Array.from(SESSION_PAYLOAD);
  for (const [i, n] of ["none", "power", "host", "shell"].entries()) { p[31] = i; assert.equal(P.decodeSession(p).pc_link, n); }
  assert.equal(P.decodeSession(Uint8Array.from(SESSION_PAYLOAD.slice(0, 31))).pc_link, "none");
});

test("decodeSession: bit 6 is the ring view flag", () => {
  const p = Uint8Array.from(SESSION_PAYLOAD);
  p[30] = 0x40;
  const s = P.decodeSession(p);
  assert.deepEqual(Object.keys(s.flags).filter((k) => s.flags[k]), ["ring_view"]);
});

test("decodeSession: sentinels are null, the tab is for Connection only, short payloads throw", () => {
  const p = Uint8Array.from(SESSION_PAYLOAD);
  p[20] = 0xFF; p[21] = 0xFF; p[27] = 0xFF; p[23] = 1;           // open CC unknown, no cursor, stack [emarker]
  const s = P.decodeSession(p);
  assert.equal(s.open_cc_mv, null);
  assert.equal(s.ui.sel, null);
  assert.equal(s.ui.tab, null);
  assert.throws(() => P.decodeSession(Uint8Array.from(SESSION_PAYLOAD.slice(0, 30))), P.FrameError);
});

test("K2Remote.stateSession sends the part byte; old firmware reads as null", async () => {
  const a = rig((f) => [rsp(3, f[3], 0, SESSION_PAYLOAD)]);
  assert.equal((await new P.K2Remote(a.link).stateSession()).mah, 258);
  assert.deepEqual([...a.sent[0].slice(0, 6)], [0xA5, 0x4B, 3, 1, 1, 1]);
  for (const status of [P.STATUS.BAD_LENGTH, P.STATUS.BAD_ARG]) {
    const b = rig((f) => [rsp(3, f[3], status)]);
    assert.equal(await new P.K2Remote(b.link).stateSession(), null);
  }
  const c = rig((f) => [rsp(3, f[3], P.STATUS.BUSY)]);
  await assert.rejects(new P.K2Remote(c.link).stateSession(), P.RemoteError);
});

// GET_STATE [2]: the same 26-byte vector as test_state_diag_part in tests/test_remote_proto.cpp.
const DIAG_PAYLOAD = [0x91, 0x04, 0x03, 0x02, 0x01, 5, 0, 0, 0, 0x0D, 0x0C, 0x0B, 0x0A, 0x2C, 0x01, 0, 0, 2, 0, 0, 0, 17, 0, 0, 0, 1];

test("decodeDiag reads the Diag page counters and K2Remote.stateDiag asks for part 2", async () => {
  assert.deepEqual(P.decodeDiag(Uint8Array.from(DIAG_PAYLOAD)),
    { fusb_id: 0x91, pd_rx: 0x01020304, usb_resets: 5, usb_isrs: 0x0A0B0C0D, log_sent: 300, log_dropped: 2,
      poll_gap_max_ms: 17, usb_configured: true });
  assert.throws(() => P.decodeDiag(Uint8Array.from(DIAG_PAYLOAD.slice(0, 25))), P.FrameError);
  // The 47-byte form: loop block, then the FUSB302 error counts, the VCONN trips and the FUSB bus errors.
  const full = DIAG_PAYLOAD.concat([0x09, 0x02, 0x01, 3, 0, 0x01, 0x02, 1, 0, 7, 0, 9, 0, 1, 0, 1, 2, 4, 0, 0x05, 0x01]);
  const d = P.decodeDiag(Uint8Array.from(full));
  assert.deepEqual(d.pd_errors, { collisions: 3, alerts: 0x0201, rx_full: 1, retry_fail: 7, tx_timeout: 9, vconn_ocp: 1, vconn_ovrtemp: 0 });
  assert.equal(d.vconn_fault, "overcurrent");
  assert.equal(d.cable_read_fault, "overtemp");
  assert.deepEqual(d.i2c, { nacks: 4, stretch_timeouts: 0x0105 });   // 47 bytes: no bus timing
  assert.deepEqual(P.decodeDiag(Uint8Array.from(full.concat([2]))).i2c, { nacks: 4, stretch_timeouts: 0x0105, speed: "slow" });
  assert.deepEqual(P.decodeDiag(Uint8Array.from(full.concat([1, 0x03, 0x02]))).i2c,
    { nacks: 4, stretch_timeouts: 0x0105, speed: "fast", nack_fail: 0x0203 });
  assert.deepEqual(P.decodeDiag(Uint8Array.from(full.concat([1, 0x03, 0x02, 0x05, 0x04]))).i2c_ina,
    { nacks: 0x0405 });
  assert.throws(() => P.decodeDiag(Uint8Array.from(full.slice(0, 46))), P.FrameError);
  const a = rig((f) => [rsp(3, f[3], 0, DIAG_PAYLOAD)]);
  assert.equal((await new P.K2Remote(a.link).stateDiag()).log_sent, 300);
  assert.deepEqual([...a.sent[0].slice(0, 6)], [0xA5, 0x4B, 3, 1, 1, 2]);
  const b = rig((f) => [rsp(3, f[3], P.STATUS.BAD_ARG)]);
  assert.equal(await new P.K2Remote(b.link).stateDiag(), null);
});

// GET_STATE [3]: the same 57-byte vector as test_state_keys_part in tests/test_remote_proto.cpp.
const KEYS_PAYLOAD = [0x12,
  66, 97, 99, 107, 0, 0, 0,   0, 0, 0, 0, 0, 0, 0,
  45, 0, 0, 0, 0, 0, 0,       80, 114, 101, 118, 0, 0, 0,
  82, 101, 115, 99, 97, 110, 0, 67, 104, 97, 114, 103, 101, 114,
  43, 0, 0, 0, 0, 0, 0,       78, 101, 120, 116, 0, 0, 0];

test("decodeKeys reads the strip words and K2Remote.stateKeys asks for part 3", async () => {
  assert.deepEqual(P.decodeKeys(Uint8Array.from(KEYS_PAYLOAD)),
    { back: { short: "Back", long: "", dim: false }, minus: { short: "-", long: "Prev", dim: true },
      ok: { short: "Rescan", long: "Charger", dim: false }, plus: { short: "+", long: "Next", dim: false }, hidden: true });
  assert.throws(() => P.decodeKeys(Uint8Array.from(KEYS_PAYLOAD.slice(0, 56))), P.FrameError);
  const a = rig((f) => [rsp(3, f[3], 0, KEYS_PAYLOAD)]);
  assert.equal((await new P.K2Remote(a.link).stateKeys()).ok.long, "Charger");
  assert.deepEqual([...a.sent[0].slice(0, 6)], [0xA5, 0x4B, 3, 1, 1, 3]);
  const b = rig((f) => [rsp(3, f[3], P.STATUS.BAD_ARG)]);
  assert.equal(await new P.K2Remote(b.link).stateKeys(), null);
});

test("request ids are unique and match the firmware table", () => {
  const ids = Object.values(P.CMD);
  assert.equal(new Set(ids).size, ids.length);
  assert.equal(P.CMD.DEBUG_FAULT, 0x31);
  assert.equal(P.CMD.FC, 0x32);
});

test("DFU_ENTER sends the confirm magic and nothing else", async () => {
  assert.equal(P.CMD.DFU_ENTER, 0x30);
  assert.deepEqual([...P.DFU_MAGIC], [0x44, 0x46, 0x55, 0x21]);   // "DFU!", u32 0x21554644 little endian
  const { link, sent } = rig((f) => [rsp(f[2], f[3], 0)]);
  await new P.K2Remote(link).dfuEnter();
  assert.equal(sent.length, 1);
  assert.deepEqual([...sent[0].slice(0, 9)], [0xA5, 0x4B, 0x30, 1, 4, 0x44, 0x46, 0x55, 0x21]);
});

test("FACTORY_WIPE sends the WIPE magic, waits long, decodes the reply and raises on a failure", async () => {
  assert.equal(P.CMD.FACTORY_WIPE, 0x33);
  assert.deepEqual([...P.FACTORY_WIPE_MAGIC], [0x57, 0x49, 0x50, 0x45]);   // "WIPE", u32 0x45504957 little endian
  const ok = [0, 152, 0, 152, 0, 152, 0, 0, 0, 0, 0, 0, 0, 0];
  const { link, sent } = rig((f) => [rsp(f[2], f[3], 0, ok)]);
  const r = await new P.K2Remote(link).factoryWipe();
  assert.deepEqual([...sent[0].slice(0, 9)], [0xA5, 0x4B, 0x33, 1, 4, 0x57, 0x49, 0x50, 0x45]);
  assert.deepEqual([r.err, r.sectors, r.erased, r.verified, r.failed, r.first_fail], [0, 152, 152, 152, 0, 0]);
  const bad = [1, 152, 0, 10, 0, 0, 0, 0, 0, 0x00, 0x80, 0x0B, 0x08, 6];   // erase failed at 0x080B8000
  const rig2 = rig((f) => [rsp(f[2], f[3], 0, bad)]);
  await assert.rejects(new P.K2Remote(rig2.link).factoryWipe(), /erase failed at 0x080B8000/);
  const short = rig((f) => [rsp(f[2], f[3], 0, [0, 1, 2])]);
  await assert.rejects(new P.K2Remote(short.link).factoryWipe());
});

test("button validates the press time like the CLI (30..10000 ms)", async () => {
  const { link } = rig((f) => [rsp(2, f[3], 0)]);
  const k = new P.K2Remote(link);
  await assert.rejects(k.button("ok", 29), RangeError);
  await assert.rejects(k.button("ok", 10001), RangeError);
  await assert.rejects(k.button("nope", 100), RangeError);
});

test("pdos asks every index until num_pdos", async () => {
  const pdo = (i) => [1, 2, 2, i, 1, 0x2C, 0x91, 0x01, 0, 0x88, 0x13, 0x88, 0x13, 0xB8, 0x0B, 0x98, 0x3A, 0, 0];
  const { link, sent } = rig((f) => [rsp(4, f[3], 0, pdo(f[5]))]);
  const r = await new P.K2Remote(link).pdos();
  assert.equal(r.pdos.length, 2);
  assert.deepEqual(sent.map((f) => f[5]), [0, 1]);
});

test("emarker reads part 0 and part 1 (part 2 is optional)", async () => {
  const part0 = [1, 1, 0xAC, 0x05, 0x34, 0x12, 0, 0, 0, 0, 2, 3, 5, 50, 240, 0, 1, ...Array.from("Apple\0USB4", (c) => c.charCodeAt(0))];
  const { link, sent } = rig((f) => [f[5] === 2 ? rsp(5, f[3], 3) : rsp(5, f[3], 0, f[5] === 0 ? part0 : [4, 3, 2, 1])]);
  const e = await new P.K2Remote(link).emarker();
  assert.deepEqual(sent.map((f) => f[5]), [0, 1, 2]);   // the core firmware answers BadArg for part 2
  assert.equal(e.detail, null);
  assert.deepEqual(e.vdos, [0x01020304]);
});

test("cable full read decodes TBT3, DP and raw SVIDs on both plugs", () => {
  const le = (v, n) => Array.from({ length: n }, (_, i) => Math.floor(v / 2 ** (8 * i)) & 0xFF);
  const p3 = u8(1, 1, 3, 0b011, ...le(0x8087, 2), ...le(0x02430003, 4), ...le(0xFF01, 2), ...le(0x30000C0C, 4), ...le(0x1234, 2), 0, 0, 0, 0);
  const p4 = u8(1, 2, ...le(0xAAAAAAAA, 4), ...le(0xBBBBBBBB, 4), 1, 0, 0);
  const f = P.decodeCableFull(p3, p4);
  const s = f.sop1.svids;
  assert.deepEqual(s.map((e) => e.svid), [0x8087, 0xFF01, 0x1234]);
  assert.deepEqual(s[0].tbt, { tbt_mode: true, speed: "10/20G", rounded: false, optical: false, retimer: true, uni_training: false, active: true });
  assert.deepEqual(s[1].dp, { rate: "UHBR20", cable: "optical", pins: "CD" });
  assert.equal(s[2].mode_answered, false);
  assert.equal(s[2].tbt, undefined);
  assert.deepEqual([f.sop2.id_ack, f.sop2.id_vdos, f.sop2.svids_ack, f.sop2.svids], [true, [0xAAAAAAAA, 0xBBBBBBBB], true, []]);
  assert.equal(P.decodeCableFull(u8(0, 0, 0, 0), u8(0, 0, 0, 0, 0)), null);          // no read ran
  assert.equal(P.decodeCableFull(p3).sop2, undefined);                                // part 4 missing
  assert.throws(() => P.decodeCableFull(p3.subarray(0, 10)), P.FrameError);
  assert.throws(() => P.decodeCableFull(p3, p4.subarray(0, 6)), P.FrameError);
});

test("active cable VDO 2 extras, reserved bits ignored before VDO 1.3", () => {
  const v = (2 << 12) | (1 << 6) | (1 << 10) | (1 << 9) | (1 << 1);
  const x = P.decodeActiveExtra(v, true);
  assert.deepEqual([x.u3_power_text, x.hub_hops, x.asym, x.optical, x.retimer, x.usb2, x.usb32], ["1-5mW", 1, true, true, true, true, true]);
  const y = P.decodeActiveExtra(v, false);
  assert.deepEqual([y.optical, y.retimer], [false, false]);
  assert.equal(P.decodeActiveExtra(7 << 12, true).u3_power_text, "?");
});

test("emarker asks parts 3 and 4 only when part 2 exists", async () => {
  const part0 = [1, 1, 0xAC, 0x05, 0x34, 0x12, 0, 0, 0, 0, 2, 3, 5, 50, 240, 0, 1, ...Array.from("Apple\0USB4", (c) => c.charCodeAt(0))];
  const p2 = [1, 2, 3, 2, 3, 0, 60, 80, 4, 2];
  const { link, sent } = rig((f) => [rsp(5, f[3], f[5] === 4 ? 3 : 0, f[5] === 0 ? part0 : f[5] === 2 ? p2 : f[5] === 3 ? [1, 1, 1, 1, 0x01, 0xFF, 0x0C, 0x0C, 0, 0x30] : [4, 3, 2, 1])]);
  const e = await new P.K2Remote(link).emarker();
  assert.deepEqual(sent.map((f) => f[5]), [0, 1, 2, 3, 4]);   // an older part-3 firmware answering BadArg to part 4 leaves full null
  assert.equal(e.full, null);
});

// ---- screenshot over the link --------------------------------------------------------------------

function runs(px) {                       // reference encoder: runs only
  const out = [];
  for (let i = 0; i < px.length;) {
    let j = i;
    while (j < px.length && px[j] === px[i] && j - i < 128) j++;
    out.push(j - i - 1, px[i] & 0xFF, px[i] >> 8);
    i = j;
  }
  return out;
}

function screenFrames(seq, screen, { noise = true, abortAt = -1 } = {}) {
  const W = 240, ROWS = 16;
  const frames = [rsp(10, seq, 0, [240, 0, 240, 0, 16, 15, 1])];
  for (let s = 0; s < 15; s++) {
    const enc = runs(screen.slice(s * W * ROWS, (s + 1) * W * ROWS));
    for (let i = 0; i < enc.length; i += 56) {
      const last = i + 56 >= enc.length;
      frames.push(rsp(0x8A, seq, 0, [s, last ? 1 : 0, ...enc.slice(i, i + 56)]));
      if (noise) frames.push(ascii("[LOG] noise\n"));
    }
    if (s === abortAt) frames.push(rsp(0x8A, seq, 0, [s + 1, 0x80]));
  }
  return frames;
}

test("screenshot: chunked strips with log noise decode to the right pixels", async () => {
  const screen = Array.from({ length: 240 * 240 }, (_, i) => ((i * 37) % 7) * 0x1111);
  const { link, sent, logs } = rig((f) => screenFrames(f[3], screen));
  const shot = await new P.K2Remote(link).screenshot();
  assert.deepEqual([sent[0][2], sent[0][4]], [10, 0]);
  assert.deepEqual([shot.width, shot.height], [240, 240]);
  assert.equal(shot.rgba.length, 240 * 240 * 4);
  const want = P.rgb565ToRgba(screen);
  assert.ok(Buffer.from(shot.rgba).equals(Buffer.from(want)), "RGBA differs from the source screen");
  assert.ok(logs.length > 0);
});

test("screenshot: whole strips arriving in reverse order still assemble", async () => {
  const screen = Array.from({ length: 240 * 240 }, (_, i) => (i >> 8) * 0x0101);
  const { link } = rig((f) => {
    const [head, ...rest] = screenFrames(f[3], screen, { noise: false });
    const groups = [[]];
    for (const fr of rest) { groups.at(-1).push(fr); if (fr[7] & 1) groups.push([]); }
    return [head, ...groups.reverse().flat()];
  });
  const shot = await new P.K2Remote(link).screenshot();
  assert.ok(Buffer.from(shot.rgba).equals(Buffer.from(P.rgb565ToRgba(screen))));
});

test("screenshot: abort frame raises busy", async () => {
  const screen = new Array(240 * 240).fill(0);
  const { link } = rig((f) => screenFrames(f[3], screen, { noise: false, abortAt: 2 }));
  await assert.rejects(new P.K2Remote(link).screenshot(),
    (e) => e instanceof P.RemoteError && e.status === P.STATUS.BUSY);
});

test("screenshot: a timing-run refusal is not retried and names the reason", async () => {
  const { link, sent } = rig((f) => [rsp(10, f[3], P.STATUS.BUSY, [P.SHOT_REFUSED_TIMING])], { screenshotBusyMs: 200 });
  await assert.rejects(new P.K2Remote(link).screenshot(),
    (e) => e instanceof P.RemoteError && e.status === P.STATUS.BUSY && /timing run/.test(e.message));
  assert.equal(sent.length, 1);
});

test("screenshot: a bare Busy (a capture in flight) is still retried", async () => {
  const screen = new Array(240 * 240).fill(0);
  const { link, sent } = rig((f, n) => (n === 1 ? [rsp(10, f[3], P.STATUS.BUSY)] : screenFrames(f[3], screen, { noise: false })),
    { screenshotBusyMs: 1000 });
  await new P.K2Remote(link).screenshot();
  assert.equal(sent.length, 2);
});

test("screenshot: a stalled stream times out", async () => {
  const screen = new Array(240 * 240).fill(0);
  const { link } = rig((f) => screenFrames(f[3], screen).slice(0, 5), { streamTimeoutMs: 30 });
  await assert.rejects(new P.K2Remote(link).screenshot(), P.RemoteTimeout);
});

// ---- the inline copy in k2.html must equal k2proto.js ----------------------------------------------

// ---- state with the analog front end and the link flags ---------------------------------------------

const STATE40 = [...STATE_PAYLOAD,
  0x10, 0x0E, 0x20, 0x03, 0x2C, 0x01, 0x90, 0x01, 0xE8, 0x03,    // dp 3600, dm 800, cc1 300, cc2 400, aux 1000
  0xF1, 0x00, 21, 0x0B,                                          // temp 24.1 C, fc 21 (PD), flags 0b1011
  0xC8, 0x01];                                                   // mcu 45.6 C
const LINK49 = [...STATE40, 0x05, 0x3C, 0, 0, 0, 0x0A, 0, 0, 0];  // stale + inline, age 60 s, cable age 10 s

test("state: the 57-byte form carries the charger survey (running, resolved of planned); older forms have none", () => {
  const p = [...LINK49, 0, 0, 0, 0x0C, 5];   // reset flags, inline cause: the 54-byte form
  assert.equal(P.decodeState(u8(...p)).survey, null);
  assert.deepEqual(P.decodeState(u8(...p, 1, 3, 7)).survey, { running: true, due: false, resolved: 3, planned: 7 });
  assert.equal(P.decodeState(u8(...p, 4, 0, 0)).cable_kept_3a, true, "bit 2: the charger kept 3 A after the 5A/EPR ask");
  assert.equal(P.decodeState(u8(...p, 1, 3, 7)).cable_kept_3a, false);
  assert.equal(P.decodeState(u8(...p, 0, 7, 7)).survey.running, false);
  assert.equal(P.decodeState(u8(...p, 2, 0, 0)).survey.due, true);   // the attach's auto read is owed
});

test("state: the 24-byte form has no analog fields", () => {
  const s = P.decodeState(u8(...STATE_PAYLOAD));
  assert.equal(s.dp_mv, undefined);
  assert.equal(s.adc_valid, false);
});

test("state: 40-byte form carries analog lines, temperatures and the fast-charge verdict", () => {
  const s = P.decodeState(u8(...STATE40));
  assert.deepEqual([s.dp_mv, s.dm_mv, s.cc1_mv, s.cc2_mv, s.aux_mv], [3600, 800, 300, 400, 1000]);
  assert.equal(s.temp_c, 24.1);
  assert.equal(s.mcu_temp_c, 45.6);
  assert.equal(s.fc, "PD");
  assert.equal(s.fc_code, 21);
  assert.deepEqual([s.adc_valid, s.temp_valid, s.temp_calibrated, s.mcu_valid], [true, true, false, true]);
  assert.equal(s.link, null);
});

test("state: the heat warning and its injected reading are bits 4 and 5 of the flags byte", () => {
  const off = P.decodeState(u8(...STATE40));
  assert.deepEqual([off.mcu_hot, off.mcu_temp_injected], [false, false]);
  const p = [...STATE40];
  p[37] = 0x3B;
  const s = P.decodeState(u8(...p));
  assert.deepEqual([s.mcu_hot, s.mcu_temp_injected, s.mcu_valid, s.mcu_temp_c], [true, true, true, 45.6]);
});

test("state: the current warnings are bits 6 and 7 of the flags byte", () => {
  const p = [...STATE40];
  const at = (flags) => { p[37] = flags; const s = P.decodeState(u8(...p)); return [s.over_6a, s.over_10a, s.mcu_hot]; };
  assert.deepEqual(at(0x0B), [false, false, false]);
  assert.deepEqual(at(0x4B), [true, false, false]);
  assert.deepEqual(at(0x8B), [false, true, false]);
});

test("state: a 38-byte payload (no MCU temperature) still decodes", () => {
  const s = P.decodeState(u8(...STATE40.slice(0, 38)));
  assert.equal(s.cc2_mv, 400);
  assert.equal(s.mcu_temp_c, undefined);
  assert.equal(s.mcu_valid, false);
});

test("state: 49-byte form adds the link flags and ages", () => {
  const s = P.decodeState(u8(...LINK49));
  assert.deepEqual(s.link, { stale: true, waiting: false, inline: true, cable_stale: false,
                             cable_scanned: false, age_s: 60, cable_age_s: 10 });
});

test("state: unknown fast-charge code is named by number", () => {
  const b = [...STATE40]; b[36] = 99;
  assert.equal(P.decodeState(u8(...b)).fc, "99");
});

// ---- ADC raw -----------------------------------------------------------------------------------------

const ADC_PAYLOAD = [1,
  ...[0, 1, 2, 3, 4, 5, 6, 7, 16, 17].flatMap((c) => [c * 100 & 0xFF, c * 100 >> 8]),
  ...[1, 2, 3, 4, 5, 6, 1500].flatMap((v) => [v & 0xFF, v >> 8])];

test("adc raw: 35 bytes decode to channels and scan slots", () => {
  const r = P.decodeAdcRaw(u8(...ADC_PAYLOAD));
  assert.equal(r.ok, true);
  assert.deepEqual(Object.keys(r.channels).map(Number), [0, 1, 2, 3, 4, 5, 6, 7, 16, 17]);
  assert.equal(r.channels[16], 1600);
  assert.deepEqual(r.scan, { aux: 1, cc1: 2, cc2: 3, dp: 4, dm: 5, ntc: 6, vref: 1500 });
  assert.throws(() => P.decodeAdcRaw(u8(...ADC_PAYLOAD.slice(0, 34))), P.FrameError);
});

test("stop: 6 bytes decode to what was active, VBUS and the FC release flag", () => {
  assert.equal(P.CMD.STOP, 0x4B);
  const r = P.decodeStop(u8(0x0B, 0xA3, 0x23, 0x00, 0x00, 1));
  assert.deepEqual(r.active, ["test", "fc", "spoof"]);
  assert.equal(r.active_mask, 0x0B);
  assert.equal(r.vbus_mv, 9123);
  assert.equal(r.fc_release_busy, true);
  const idle = P.decodeStop(u8(0, 0x8C, 0x13, 0, 0, 0));
  assert.deepEqual(idle.active, []);
  assert.equal(idle.vbus_mv, 5004);
  assert.equal(idle.fc_release_busy, false);
  assert.equal(P.decodeStop(u8(0, 0xFF, 0xFF, 0xFF, 0xFF, 0)).vbus_mv, -1);   // monitor not ready
  assert.throws(() => P.decodeStop(u8(0, 0, 0, 0, 0)), P.FrameError);
});

test("stop: the HTTP transport sends it without confirm=1 (the way back to 5 V is never gated)", async () => {
  const { calls, link } = httpRig((url) => { const f = frameOf(url); return jsonRes({ rsp: toHex(rsp(f[2], f[3], 0, [0, 0x8C, 0x13, 0, 0, 0])) }); });
  const k2 = new P.K2Remote(link);
  const r = await k2.stop();
  assert.equal(r.vbus_mv, 5004);
  assert.equal(calls.length, 1);
  assert.ok(!/confirm/.test(calls[0].url));
});

test("lease: 6 bytes decode to armed, seconds left, length and why the last one ended", () => {
  assert.equal(P.CMD.LEASE, 0x4C);
  const r = P.decodeLease(u8(1, 0x1D, 0x00, 0x1E, 0x00, 0));
  assert.deepEqual(r, { armed: true, left_s: 29, length_s: 30, ended: "none" });
  const e = P.decodeLease(u8(0, 0, 0, 0x58, 0x02, 1));
  assert.deepEqual(e, { armed: false, left_s: 0, length_s: 600, ended: "expired" });
  assert.equal(P.decodeLease(u8(0, 0, 0, 30, 0, 5)).ended, "test running");
  assert.equal(P.decodeLease(u8(0, 0, 0, 30, 0, 9)).ended, "9");   // a newer firmware's reason is shown, not hidden
  assert.throws(() => P.decodeLease(u8(0, 0, 0, 0, 0)), P.FrameError);
});

test("lease: status is [0], set is [1, seconds u16 LE], neither needs confirm over HTTP", async () => {
  const seen = [];
  const { calls, link } = httpRig((url) => {
    const f = frameOf(url); seen.push([...f.slice(5, 5 + f[4])]);
    return jsonRes({ rsp: toHex(rsp(f[2], f[3], 0, [1, 20, 0, 30, 0, 0])) });
  });
  const k2 = new P.K2Remote(link);
  const s = await k2.lease();
  assert.equal(s.left_s, 20);
  const set = await k2.lease(60);
  assert.equal(set.length_s, 30);
  assert.equal(calls.length, 2);
  assert.ok(calls.every((c) => !/confirm/.test(c.url)));
  assert.deepEqual(seen[0], [0]);
  assert.deepEqual(seen[1], [1, 60, 0]);
  assert.equal(calls.length, 2);
  await assert.rejects(() => k2.lease(601), RangeError);
  assert.equal(calls.length, 2);   // refused before it reached the wire
});

test("adc raw over the link: no payload, command 0x21", async () => {
  const { link, sent } = rig((f) => [rsp(f[2], f[3], 0, ADC_PAYLOAD)]);
  const r = await new P.K2Remote(link).adcRaw();
  assert.deepEqual([...sent[0].slice(0, 5)], [0xA5, 0x4B, 0x21, 1, 0]);
  assert.equal(r.scan.vref, 1500);
});

// ---- ripple -----------------------------------------------------------------------------------------

const rippleInfo = (n, code = 3) => [code, 0x10, 0x27, 0, 0, n & 0xFF, n >> 8, 5, 0, 0xF0, 0x0F, 0x00, 0x08];
const rippleFrame = (seq, off, vals) =>
  rsp(0x8B, seq, 0, [off & 0xFF, off >> 8, ...vals.flatMap((v) => [v & 0xFF, v >> 8])]);

test("ripple info decode", () => {
  const i = P.decodeRippleInfo(u8(...rippleInfo(512)));
  assert.deepEqual(i, { code: 3, period_ns: 10000, count: 512, min: 5, max: 4080, mean: 2048 });
  assert.throws(() => P.decodeRippleInfo(u8(1, 2, 3)), P.FrameError);
});

test("ripple: request carries the sample-time code, frames assemble in any order with log noise", async () => {
  const samples = Array.from({ length: 70 }, (_, i) => i * 50);
  const { link, sent } = rig((f) => {
    const frames = [rsp(0x22, f[3], 0, rippleInfo(70))];
    const chunks = [];
    for (let o = 0; o < 70; o += 28) chunks.push(rippleFrame(f[3], o, samples.slice(o, o + 28)));
    return [...frames, chunks[2], ascii("[LOG] x\n"), chunks[0], chunks[1], chunks[1]];   // reordered + duplicate
  });
  const r = await new P.K2Remote(link).ripple(5);
  assert.deepEqual([...sent[0].slice(0, 6)], [0xA5, 0x4B, 0x22, 1, 1, 5]);
  assert.equal(r.count, 70);
  assert.deepEqual(r.samples, samples);
});

test("ripple: Busy answer rejects without frames", async () => {
  const { link } = rig((f) => [rsp(0x22, f[3], 4)]);
  await assert.rejects(new P.K2Remote(link).ripple(0), (e) => e instanceof P.RemoteError && e.status === P.STATUS.BUSY);
});

test("ripple: a missing frame times out instead of hanging", async () => {
  const { link } = rig((f) => [rsp(0x22, f[3], 0, rippleInfo(40)), rippleFrame(f[3], 0, new Array(28).fill(1))],
    { streamTimeoutMs: 40 });
  await assert.rejects(new P.K2Remote(link).ripple(0), P.RemoteTimeout);
});

test("ripple: rejects a bad code before sending", async () => {
  const { link, sent } = rig(() => []);
  await assert.rejects(new P.K2Remote(link).ripple(8), RangeError);
  assert.equal(sent.length, 0);
});

test("ripple: a frame beyond the count is a frame error", async () => {
  const { link } = rig((f) => [rsp(0x22, f[3], 0, rippleInfo(4)), rippleFrame(f[3], 2, [1, 2, 3, 4])]);
  await assert.rejects(new P.K2Remote(link).ripple(0), P.FrameError);
});

// ---- device (DFU, confirm, probes) ------------------------------------------------------------------

test("NeedConfirm status is named and exposed", () => {
  assert.equal(P.STATUS.NEED_CONFIRM, 5);
  assert.match(new P.RemoteError(5, 6).message, /confirm/);
});

test("action: no confirm byte by default, [id, 1] when confirmed", async () => {
  const { link, sent } = rig((f) => [rsp(6, f[3], 0, [f[5]])]);
  const k = new P.K2Remote(link);
  await k.action("pd-rescan");
  await k.action("pd-rescan", true);
  assert.deepEqual([...sent[0].slice(0, 6)], [0xA5, 0x4B, 6, 1, 1, 1]);
  assert.deepEqual([...sent[1].slice(0, 7)], [0xA5, 0x4B, 6, 2, 2, 1, 1]);
});

test("action emarker waits until the stepped read's session flag drops", async () => {
  const scanning = [true, true, false];
  const { link, sent } = rig((f) => {
    if (f[2] !== 3) return [rsp(f[2], f[3], 0, [])];
    const p = new Array(32).fill(0);
    p[30] = scanning.shift() ? 4 : 0;   // bit 2: em_scanning
    return [rsp(3, f[3], 0, p)];
  });
  const k = new P.K2Remote(link);
  await k.action("emarker");
  assert.deepEqual(sent.map((f) => f[2]), [6, 3, 3, 3]);
  await k.action("pd-rescan");                    // other actions do not wait
  assert.equal(sent.length, 5);
});

test("action surfaces the inline-guard refusal as RemoteError NEED_CONFIRM", async () => {
  const { link } = rig((f) => [rsp(6, f[3], 5)]);
  await assert.rejects(new P.K2Remote(link).action("pd-rescan"),
    (e) => e instanceof P.RemoteError && e.status === P.STATUS.NEED_CONFIRM);
});

test("isUnknownCmd tells a missing command from other failures", () => {
  assert.equal(P.isUnknownCmd(new P.RemoteError(1, 0x24)), true);
  assert.equal(P.isUnknownCmd(new P.RemoteError(4, 0x24)), false);
  assert.equal(P.isUnknownCmd(new P.RemoteTimeout()), false);
});

test("probe: true when answered, false on UnknownCmd, other errors propagate", async () => {
  const k = new P.K2Remote(rig((f) => [rsp(f[2], f[3], 1)]).link);
  assert.equal(await k.probe(() => k.identity()), false);
  const ok = new P.K2Remote(rig((f) => [rsp(f[2], f[3], 0, IDENT_PAYLOAD)]).link);
  assert.equal(await ok.probe(() => ok.identity()), true);
  const bad = new P.K2Remote(rig((f) => [rsp(f[2], f[3], 4)]).link);
  await assert.rejects(bad.probe(() => bad.identity()), P.RemoteError);
});

// ---- identity (k2/pd-read, cmd 0x24) ----------------------------------------------------------------

const IDENT_PAYLOAD = [0x05, 1, 0xAC, 0x05, 0x02, 0x17, 0x34, 0x12, 2, 0xAC, 0x05, 0x01, 0xFF,
  ...Array.from("Apple\0Charger 30W", (c) => c.charCodeAt(0))];

test("identity decode: flags, ids, SVIDs, vendor and model", () => {
  const r = P.decodeIdentity(u8(...IDENT_PAYLOAD));
  assert.equal(r.valid, true);
  assert.deepEqual([r.epr, r.epr_partial, r.cuktech, r.xiaomi], [true, false, true, false]);
  assert.deepEqual([r.vid, r.pid, r.bcd], [0x05AC, 0x1702, 0x1234]);
  assert.deepEqual(r.svids, [0x05AC, 0xFF01]);
  assert.deepEqual([r.vendor, r.model], ["Apple", "Charger 30W"]);
  assert.throws(() => P.decodeIdentity(u8(1, 2, 3)), P.FrameError);
  assert.throws(() => P.decodeIdentity(u8(0, 1, 0, 0, 0, 0, 0, 0, 3, 1, 2)), P.FrameError);   // 3 SVIDs announced
});

test("identity decode: the vendor login in flags bits 4..7", () => {
  const p = IDENT_PAYLOAD.slice();
  assert.equal(P.decodeIdentity(u8(...p)).login, "");
  p[0] |= 3 << 4;
  assert.equal(P.decodeIdentity(u8(...p)).login, "rating only, no key in this build");
  assert.equal(P.decodeIdentity(u8(...p)).epr, true);
  p[0] = 9 << 4;
  assert.equal(P.decodeIdentity(u8(...p)).login, "not asked, the K2 runs on this charger");
});

test("identity request: command 0x24 without payload", async () => {
  const { link, sent } = rig((f) => [rsp(f[2], f[3], 0, IDENT_PAYLOAD)]);
  await new P.K2Remote(link).identity();
  assert.deepEqual([...sent[0].slice(0, 5)], [0xA5, 0x4B, 0x24, 1, 0]);
});

// ---- e-marker detail (k2/pd-read, part 2) -----------------------------------------------------------

test("emarker detail decode names the codes", () => {
  const d = P.decodeEmarkerDetail(u8(1, 2, 3, 2, 3, 0b00010101, 60, 80, 4, 2));
  assert.equal(d.sop, "SOP'");
  assert.equal(d.pd_rev, "3.x");
  assert.equal(d.vdo_version, 3);
  assert.equal(d.latency, "10-20 ns (~2 m)");
  assert.equal(d.termination, "Active (both ends powered)");
  assert.deepEqual([d.type_c_plug, d.vconn_required, d.epr_cable, d.vdo2_valid, d.usb4, d.usb_gen2, d.optical, d.thunderbolt],
    [true, false, true, false, true, false, false, false]);
  assert.deepEqual([d.max_temp_c, d.shutdown_temp_c, d.u3_power, d.usb_lanes], [60, 80, 4, 2]);
  assert.throws(() => P.decodeEmarkerDetail(u8(1, 2, 3)), P.FrameError);
});

test("emarker detail names the answered orientation and query combination, null on older firmware", () => {
  const base = [1, 2, 3, 2, 3, 0, 60, 80, 4, 2];
  let d = P.decodeEmarkerDetail(u8(...base, 2, 2, 1, 2));   // Baseus: orientation B, PD 3.x header, SVDM 1.0, attempt 2
  assert.deepEqual([d.orientation, d.header_rev, d.svdm, d.attempt], ["B", "PD 3.x", "1.0", 2]);
  d = P.decodeEmarkerDetail(u8(...base, 1, 2, 2, 1));       // CUKTECH: A, PD 3.x, SVDM 2.0, first attempt
  assert.deepEqual([d.orientation, d.header_rev, d.svdm, d.attempt], ["A", "PD 3.x", "2.0", 1]);
  d = P.decodeEmarkerDetail(u8(...base, 1, 1, 1, 3));       // the PD 2.0 row
  assert.deepEqual([d.orientation, d.header_rev, d.svdm, d.attempt], ["A", "PD 2.0", "1.0", 3]);
  for (const old of [u8(...base), u8(...base, 0, 0, 0, 0)]) {
    d = P.decodeEmarkerDetail(old);
    assert.deepEqual([d.orientation, d.header_rev, d.svdm, d.attempt], [null, null, null, null]);
    assert.equal(d.usb_lanes, 2);
  }
});

test("emarker detail reports the read mode: attached, alone, unknown on older firmware", () => {
  const base = [1, 2, 3, 2, 3, 0, 60, 80, 4, 2];
  let d = P.decodeEmarkerDetail(u8(...base, 2, 2, 1, 2, 2, 1));
  assert.deepEqual([d.read_mode, d.attached, d.acks], ["attached", true, 1]);
  d = P.decodeEmarkerDetail(u8(...base, 1, 2, 2, 1, 1, 0));
  assert.deepEqual([d.read_mode, d.attached, d.acks], ["alone", false, 0]);
  d = P.decodeEmarkerDetail(u8(...base, 0, 0, 0, 0, 2, 1));   // nothing answered, chip acknowledged, source attached
  assert.deepEqual([d.orientation, d.attached, d.acks], [null, true, 1]);
  for (const old of [u8(...base), u8(...base, 2, 2, 1, 2)]) {
    d = P.decodeEmarkerDetail(old);
    assert.deepEqual([d.attached, d.acks], [null, null]);
  }
  d = P.decodeEmarkerDetail(u8(...base, 0, 0, 0, 0, 0, 0));   // no read ran yet: not "alone"
  assert.deepEqual([d.read_mode, d.attached], ["none", null]);
});

test("emarker detail reports the pull-down verdict: named, unknown codes kept, null on older firmware", () => {
  const base = [1, 2, 3, 2, 3, 0, 60, 80, 4, 2];
  const names = ["not-probed", "none", "cc1", "cc2", "unclear"];
  names.forEach((n, code) => {
    assert.equal(P.decodeEmarkerDetail(u8(...base, 0, 0, 0, 0, 1, 1, code)).pull_down, n);
  });
  assert.equal(P.decodeEmarkerDetail(u8(...base, 0, 0, 0, 0, 1, 1, 9)).pull_down, "9");
  for (const old of [u8(...base), u8(...base, 2, 2, 1, 2), u8(...base, 0, 0, 0, 0, 2, 1)]) {
    assert.equal(P.decodeEmarkerDetail(old).pull_down, null);
  }
});

test("emarker over the link attaches the detail when part 2 answers", async () => {
  const part0 = [1, 1, 0xAC, 0x05, 0x34, 0x12, 0, 0, 0, 0, 2, 3, 5, 50, 240, 0, 1, ...Array.from("Apple\0USB4", (c) => c.charCodeAt(0))];
  const { link } = rig((f) => [rsp(5, f[3], 0, f[5] === 0 ? part0 : f[5] === 1 ? [4, 3, 2, 1] : [1, 2, 3, 2, 3, 0, 60, 80, 4, 2])]);
  const e = await new P.K2Remote(link).emarker();
  assert.equal(e.detail.sop, "SOP'");
});

// ---- fast-charge trigger (k2/fc-trigger, cmd 0x32) --------------------------------------------------

const FC_PAYLOAD = [2, 1, 0, 0b10, 3, 0x28, 0x23, 0x10, 0x27, 2,   // active qc3, scan done step 3, target 9000, vbus 10000, 2 results
  0, 1, 0x28, 0x23,  5, 2, 0, 0];

test("fc decode: seventh QC3+ result survives", () => {
  const payload = [0, 0, 0, 2, 7, 0, 0, 0x88, 0x13, 7];
  for (let i = 0; i < 6; i++) payload.push(4, 2, 0, 0);
  payload.push(2, 1, 0x70, 0x17);
  const f = P.decodeFc(u8(...payload));
  assert.equal(f.scan.results.length, 7);
  assert.deepEqual(f.scan.results[6], { proto: "QC3+", outcome: "accepted", mv: 6000 });
});

test("fc decode: state, protocol, scan results", () => {
  const f = P.decodeFc(u8(...FC_PAYLOAD));
  assert.deepEqual([f.state, f.proto, f.fail], ["active", "QC3", "none"]);
  assert.deepEqual([f.scan.running, f.scan.done, f.scan.step], [false, true, 3]);
  assert.deepEqual([f.target_mv, f.vbus_mv], [9000, 10000]);
  assert.deepEqual(f.scan.results, [{ proto: "QC2", outcome: "accepted", mv: 9000 }, { proto: "SCP", outcome: "rejected", mv: 0 }]);
  assert.throws(() => P.decodeFc(u8(...FC_PAYLOAD.slice(0, 12))), P.FrameError);
});

test("fc decode: an accepted VOOC result reads detected (no voltage was asked of it)", () => {
  const f = P.decodeFc(u8(0, 0, 0, 2, 7, 0, 0, 0x88, 0x13, 2, 6, 1, 0x88, 0x13, 3, 1, 0x32, 0x23));
  assert.deepEqual(f.scan.results, [{ proto: "VOOC", outcome: "detected", mv: 5000 }, { proto: "AFC", outcome: "accepted", mv: 9010 }]);
});

// vooc-monitor (fc op 4, passive): page 0 is 57 bytes, pages 1/2 are n { cmd, count(2), last(2) }
function voocSummary() {
  const p = new Array(57).fill(0);
  p[0] = 0b101011;                                  // enabled, running, handshake, stalled
  p[1] = 3; p[3] = 5; p[5] = 1;                      // sessions 3, wakes 5, partials 1
  p[7] = 0x10; p[8] = 0x27;                          // edges 10000
  p[11] = 20; p[15] = 9; p[19] = 4; p[20] = 0x86;    // frames 20, pairs 9, hs_pairs 4, ident 0x86
  p[21] = 0x2A; p[22] = 0x01;                        // ident reply 0x012A
  p[23] = 0xFF; p[24] = 0xFF;                        // r82 last: none
  p[29] = 7; p[41] = 2; p[44] = 1;                   // r82 n 7, ncmds 2, storms 1
  p[54] = 0x82; p[55] = 6;                           // stall cmd 0x82, 6 silent
  return p;
}

test("vooc monitor decode: summary flags, counters, reply words", () => {
  const v = P.decodeVoocSummary(u8(...voocSummary()));
  assert.deepEqual([v.enabled, v.running, v.session_active, v.handshake, v.paused, v.stalled], [true, true, false, true, false, true]);
  assert.deepEqual([v.sessions, v.wakes, v.partials, v.edges, v.frames, v.pairs], [3, 5, 1, 10000, 20, 9]);
  assert.equal(v.ident_reply, "0x12A");
  assert.equal(v.r82.last, null, "0xFFFF means no reply");
  assert.deepEqual([v.r82.n, v.ncmds, v.storms, v.stall.cmd, v.stall.silent], [7, 2, 1, "0x82", 6]);
  assert.throws(() => P.decodeVoocSummary(u8(...voocSummary().slice(0, 40))), P.FrameError);
});

test("vooc monitor decode: command rows", () => {
  const rows = P.decodeVoocRows(u8(2, 0x82, 3, 0, 0x2A, 0x01, 0x20, 1, 0, 0xFF, 0xFF));
  assert.deepEqual(rows, [{ cmd: "0x82", count: 3, last: "0x12A" }, { cmd: "0x20", count: 1, last: null }]);
  assert.throws(() => P.decodeVoocRows(u8(2, 0x82, 3, 0, 0x2A, 0x01)), P.FrameError);
});

test("vooc monitor client: reads page 0 (and the rows) without ever sending the switch unless asked", async () => {
  const sent = [];
  const remote = new P.K2Remote({ call: async (cmd, payload = []) => {
    sent.push([cmd, [...payload]]);
    return { payload: payload[1] === 0 ? u8(...voocSummary()) : u8(2, 0x82, 3, 0, 0x2A, 0x01, 0x20, 1, 0, 0xFF, 0xFF) };
  } });
  const v = await remote.voocMonitor();
  assert.deepEqual(sent[0], [P.CMD.FC, [4, 0]], "a plain read carries no on byte");
  assert.equal(v.cmds.length, 2);
  await remote.voocMonitor(true);
  assert.deepEqual(sent.find((s) => s[1].length === 3), [P.CMD.FC, [4, 0, 1]]);
  await remote.voocMonitor(false);
  assert.deepEqual(sent.filter((s) => s[1].length === 3)[1], [P.CMD.FC, [4, 0, 0]]);
});

test("cable-r is retired in 1.4: removed, nothing sent, 0x50 stays reserved", async () => {
  assert.equal(P.decodeCableR, undefined);
  const { link, sent } = rig((f) => [rsp(0x50, f[3], 1, [])]);
  const k = new P.K2Remote(link);
  await assert.rejects(k.cableR("status"), /removed in 1\.4/);
  assert.equal(sent.length, 0);
  assert.equal(P.CMD.CABLE_R, 0x50);
});

test("fc requests: status, reset, scan, trigger bytes", async () => {
  const { link, sent } = rig((f) => [rsp(0x32, f[3], 0, FC_PAYLOAD)]);
  const k = new P.K2Remote(link);
  await k.fc("status");
  await k.fc("reset");
  await k.fc("scan", { confirm: true });
  await k.fc("trigger", { proto: "qc3", mv: 9000, confirm: true });
  assert.deepEqual([...sent[0].slice(0, 6)], [0xA5, 0x4B, 0x32, 1, 1, 0]);
  assert.deepEqual([...sent[1].slice(0, 6)], [0xA5, 0x4B, 0x32, 2, 1, 1]);
  assert.deepEqual([...sent[2].slice(0, 7)], [0xA5, 0x4B, 0x32, 3, 2, 2, 1]);
  assert.deepEqual([...sent[3].slice(0, 10)], [0xA5, 0x4B, 0x32, 4, 5, 3, 1, 0x28, 0x23, 1]);
});

test("fc: above 5 V without confirm is refused locally, like the CLI", async () => {
  const { link, sent } = rig(() => []);
  const k = new P.K2Remote(link);
  await assert.rejects(k.fc("trigger", { proto: "qc3", mv: 9000 }), RangeError);
  await assert.rejects(k.fc("scan", {}), RangeError);
  await assert.rejects(k.fc("trigger", { proto: "nope", mv: 5000 }), RangeError);
  assert.equal(sent.length, 0);
});

test("fc: allowInline sets flag bit 1 on scan and trigger, never on its own", async () => {
  const { link, sent } = rig((f) => [rsp(0x32, f[3], 0, FC_PAYLOAD)]);
  const k = new P.K2Remote(link);
  await k.fc("scan", { confirm: true, allowInline: true });
  await k.fc("trigger", { proto: "qc2", mv: 5000, allowInline: true });
  await k.fc("trigger", { proto: "qc2", mv: 9000, confirm: true, allowInline: true });
  assert.deepEqual([...sent[0].slice(4, 7)], [2, 2, 3]);       // confirm | allow-inline
  assert.deepEqual([...sent[1].slice(4, 10)], [5, 3, 0, 0x88, 0x13, 2]);
  assert.equal(sent[2][9], 3);
});

test("fc levels mirror the on-device trigger page (include/k2/ui/ui_trigger.hpp)", () => {
  assert.deepEqual(Object.keys(P.FC_LEVELS), P.FC_PROTOS);
  assert.deepEqual(P.FC_LEVELS.qc2.mv, [5000, 9000, 12000, 20000]);
  assert.equal(P.FC_LEVELS.qc2.def, 1);
  assert.deepEqual(P.FC_LEVELS.afc.mv, [9000, 12000]);
  assert.deepEqual(P.FC_LEVELS.scp.mv, [5000, 9000, 11000]);
  assert.deepEqual(P.FC_LEVELS.svooc65.mv, [5000]);
  assert.equal(P.FC_LEVELS.qc3.def, 2);
});

test("core ids: pages and the extended fast-charge names", () => {
  // 7 rotation pages since the Tools page left the ring (ui_types.hpp Page); tests/test_page_names.py checks the enum itself
  assert.deepEqual(P.PAGES, ["home", "detail", "chargertest", "lines", "settings", "graphs", "ripple"]);
  const st = (i) => P.decodeState(u8(i, 0, 0, 0, 0, 0, 0, 0, ...new Array(16).fill(0))).page_name;
  assert.equal(st(4), "settings");
  assert.equal(st(5), "graphs");
  assert.equal(st(6), "ripple");
  assert.equal(st(7), "tools/trigger");
  assert.equal(st(8), "tools/emarker");
  assert.equal(P.pageName(13), "settings/usblink");
  assert.equal(P.pageName(14), "settings/autorotate");
  assert.equal(P.pageName(15), "tools/cards");
  assert.equal(P.pageName(17), "tools/connection");
  assert.equal(P.pageName(18), "tools/diag");
  assert.equal(P.pageName(99), "99");
  assert.equal(P.decodeState(u8(0, 0, 0, 0, 0, 0, 0, 0, ...new Array(16).fill(0), ...new Array(14).fill(0).map((_, i) => i === 12 ? 22 : 0))).fc, "USB DATA");
});

// ---- device stats come from log lines (no command exists) --------------------------------------------

test("log stats: [USB] line", () => {
  assert.deepEqual(P.parseLogStats("[USB] gap=12ms isr=3456 rst=2 sent=100 drop=1\n"),
    { kind: "usb", gap_ms: 12, isr: 3456, resets: 2, sent: 100, dropped: 1 });
});

test("log stats: [RST] line", () => {
  assert.deepEqual(P.parseLogStats("[RST] CTRLSTS=14000000 PIN POR\n"),
    { kind: "rst", ctrlsts: 0x14000000, flags: "PIN POR" });
});

test("log stats: heartbeat", () => {
  assert.deepEqual(P.parseLogStats("[SYS] Heartbeat: up=125s presses=4 page=1\n"),
    { kind: "heartbeat", up_s: 125, presses: 4, page: 1 });
});

test("log stats: other lines and faults", () => {
  assert.equal(P.parseLogStats("[LCD] ok\n"), null);
  assert.equal(P.parseLogStats("[FAULT] HF PC=08004444 LR=08004445 CFSR=00000001 BFAR=00000000\n").kind, "fault");
});

// ---- formatting helpers the page uses ------------------------------------------------------------------

test("formatAgo", () => {
  assert.equal(P.formatAgo(0), "just now");
  assert.equal(P.formatAgo(45), "45 s ago");
  assert.equal(P.formatAgo(125), "2 min ago");
  assert.equal(P.formatAgo(7300), "2 h ago");
});

test("formatUptime", () => {
  assert.equal(P.formatUptime(5000), "5 s");
  assert.equal(P.formatUptime(3725000), "1 h 02 min 05 s");
  assert.equal(P.formatUptime(90061000), "1 d 01 h 01 min");
});

test("k2.html embeds k2proto.js byte for byte", () => {
  const html = readFileSync(path.join(here, "../tools/web/k2.html"), "utf8");
  const m = html.match(/<script id="k2proto">\n([\s\S]*?)<\/script>/);
  assert.ok(m, "k2.html has no <script id=\"k2proto\"> block");
  assert.equal(m[1], readFileSync(path.join(here, "../tools/web/k2proto.js"), "utf8"));
});


// ---- active PD (0x40-0x44) --------------------------------------------------------------------

test("match decodes the verdict, flags and row states", () => {
  const r = P.decodeMatch(u8(1, 1, 0, 2, 3, 2, 2, 0xE0, 0x2E, 0xB8, 0x0B, 0xB8, 0x0B, 0x84, 0x03, 0x98, 0x3A, 0x64, 0, 3, 1));
  assert.equal(r.verdict, "wants-higher-v");
  assert.deepEqual(r.flags, ["wants-higher-v"]);
  assert.deepEqual(r.rows, ["ok", "selected"]);
  assert.equal(r.want_mv, 12000); assert.equal(r.have_ma, 900); assert.equal(r.src_max_w, 100);
  assert.throws(() => P.decodeMatch(u8(1, 1, 0)), P.FrameError);
  assert.throws(() => P.decodeMatch(u8(1, 1, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1)), P.FrameError);
});

test("pd trigger status decodes 13 bytes", () => {
  const t = P.decodePdTrigger(u8(5, 1, 1, 0, 4, 0x20, 0x4E, 0xB8, 0x0B, 1, 0, 0, 0));
  assert.deepEqual(t, { state: "ready", result: "ok", held: true, epr: false, pos: 4, mv: 20000, ma: 3000, hard_resets: 1, pin: 0, auto_hold: false,
                       observed: false, obs_pos: 0, obs_mv: 0, obs_ma: 0, contract: null, asked_mv: 0, asked_ma: 0, offered_ma: 0 });
  // bytes 27..31 (32-byte frame): the negotiated contract, 9 V 2 A
  const c = P.decodePdTrigger(u8(5, 1, 1, 0, 2, 0x28, 0x23, 0xD0, 0x07, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                 1, 0x28, 0x23, 0xD0, 0x07));
  assert.deepEqual(c.contract, { mv: 9000, ma: 2000 });
  // byte 20 (21-byte frame): the hold is the K2's own PDO 1 answer
  const a = P.decodePdTrigger(u8(5, 1, 1, 0, 1, 0x88, 0x13, 0xB8, 0x0B, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1));
  assert.equal(a.held, true); assert.equal(a.auto_hold, true);
  // bytes 21..26 (27-byte frame): the contract observed inline, 12 V 3 A at position 3
  const o = P.decodePdTrigger(u8(0, 6, 0, 0, 0, 0x88, 0x13, 0xB8, 0x0B, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 3, 0xE0, 0x2E, 0xB8, 0x0B));
  assert.equal(o.observed, true); assert.equal(o.obs_pos, 3); assert.equal(o.obs_mv, 12000); assert.equal(o.obs_ma, 3000);
  assert.throws(() => P.decodePdTrigger(u8(1, 2)), P.FrameError);
});

test("pd trigger status names the pinned Rd of a K2 powered from the port", () => {
  const p = new Uint8Array(18);
  assert.equal(P.decodePdTrigger(p).pin, 0);
  p[17] = 2;
  assert.equal(P.decodePdTrigger(p).pin, 2);
});

test("identify progress decodes masks and sink PDOs", () => {
  const p = P.decodeIdentifyProgress(u8(2, 6, 0x0B, 0x24, 1, 1, 0, 0, 0x20, 0x31, 0x2C, 0x91, 0x01, 0x00));
  assert.equal(p.state, "done");
  assert.deepEqual(p.answered, ["identity", "svids", "sink-cap"]);
  assert.deepEqual(p.no_answer, ["modes", "revision"]);
  assert.deepEqual(p.sink_pdos, [0x0001912C]);
  assert.equal(p.revision, 0x31200000);
});

test("identify op 3 decodes the full masks, dual-role reasons and the SKEDB", () => {
  const x = P.decodeIdentifyExt(u8(0x0B, 0x04, 0x24, 0x00, 3, 3, 0x16, 0x07, 0x60));
  assert.deepEqual(x.answered, ["identity", "svids", "sink-cap", "sink-cap-ext"]);
  assert.deepEqual(x.no_answer, ["modes", "revision"]);
  assert.equal(x.dual_role, true);
  assert.deepEqual(x.dual_role_why, ["cc-toggle", "sink-pdo"]);
  assert.equal(x.sink_ext, "160760");
  assert.equal(P.decodeIdentifyExt(u8(0, 0, 0, 0, 0, 0)).sink_ext, null);
  assert.throws(() => P.decodeIdentifyExt(u8(0, 0, 0, 0, 0, 2, 1)), P.FrameError);
});

test("RemoteError names the pd::Err byte of a PD command", () => {
  const e = new P.RemoteError(P.STATUS.BAD_ARG, P.CMD.PD_REQUEST, u8(5));
  assert.match(e.message, /inline/);
  assert.equal(new P.RemoteError(P.STATUS.NEED_CONFIRM, P.CMD.PD_REQUEST, u8(0)).message.includes("confirmation"), true);
  assert.equal(P.ACTIONS.identify, 6);
  assert.equal(P.ACTIONS["twin-save"], 7);   // remote::kActionTwinSave
  assert.equal(P.ACTIONS["fc-scan"], 4);
  assert.equal(P.ACTIONS["fc-reset"], 5);
});

test("pdRequest sends the 6-byte payload and reads the trigger status", async () => {
  const sent = [];
  const link = { call: async (cmd, payload) => { sent.push([cmd, Array.from(payload || [])]);
    return { payload: cmd === P.CMD.PD_TRIGGER_STATUS ? u8(5, 1, 1, 0, 4, 0x20, 0x4E, 0xB8, 0x0B, 0, 0, 0, 0) : u8(0) }; } };
  const k = new P.K2Remote(link);
  const t = await k.pdRequest(4, { mv: 20000, ma: 3000, confirm: true });
  assert.deepEqual(sent[0], [P.CMD.PD_REQUEST, [4, 1, 0x20, 0x4E, 0xB8, 0x0B]]);
  assert.equal(t.mv, 20000);
});

test("pdAttach defaults to 5 V and sends the confirm flag only when asked", async () => {
  const sent = [];
  const link = { call: async (cmd, payload) => { sent.push([cmd, Array.from(payload || [])]);
    return { payload: u8(5, 1, 1, 0, 4, 0x88, 0x13, 0xB8, 0x0B, 0, 0, 0, 0) }; } };
  const k = new P.K2Remote(link);
  await k.pdAttach();                                         // no target = 5000 mV, no flag byte
  assert.deepEqual(sent[0], [P.CMD.PD_ATTACH, [0x88, 0x13]]);
  await k.pdAttach(9000, 0);                                  // above 5 V, not confirmed: the K2 answers NEED_CONFIRM
  assert.deepEqual(sent[1], [P.CMD.PD_ATTACH, [0x28, 0x23]]);
  await k.pdAttach(9000, 3000, { confirm: true });            // [mv, ma, flags]
  assert.deepEqual(sent[2], [P.CMD.PD_ATTACH, [0x28, 0x23, 0xB8, 0x0B, 1]]);
  await k.pdAttach(9000, 0, { confirm: true });               // ma rides along as 0
  assert.deepEqual(sent[3], [P.CMD.PD_ATTACH, [0x28, 0x23, 0, 0, 1]]);
});

test("pdAttach sends the asked level as it is: the K2 refuses what it cannot give, and names it", async () => {
  const sent = [];
  const reply = new Uint8Array(42);
  reply.set([5, 12, 1, 0, 1, 0x88, 0x13]);                    // result 12: not-offered
  reply.set([0x50, 0xC3, 0xB8, 0x0B, 0xD0, 0x07], 36);        // 50000 mV, 3000 mA asked, 2000 mA offered
  const link = { call: async (cmd, payload) => { sent.push([cmd, Array.from(payload || [])]); return { payload: reply }; } };
  const k = new P.K2Remote(link);
  const st = await k.pdAttach(50000, 0, { confirm: true });
  assert.deepEqual(sent, [[P.CMD.PD_ATTACH, [0x50, 0xC3, 0, 0, 1]]]);
  assert.deepEqual([st.result, st.asked_mv, st.asked_ma, st.offered_ma], ["not-offered", 50000, 3000, 2000]);
  await assert.rejects(() => k.pdAttach(70000, 0, { confirm: true }), RangeError);
  assert.equal(P.requestCeilingMv("INA237"), 48000); assert.equal(P.requestCeilingMv("INA226"), 36000); assert.equal(P.requestCeilingMv(undefined), 36000);
});

test("RemoteError names the pd::Err byte of PD_ATTACH", () => {
  assert.match(new P.RemoteError(P.STATUS.BAD_ARG, P.CMD.PD_ATTACH, u8(5)).message, /inline/);
  assert.match(new P.RemoteError(P.STATUS.BUSY, P.CMD.PD_ATTACH, u8(6)).message, /busy/);
});

// ---- PD black box ---------------------------------------------------------------------------

const bbRec = (type, ts, ...pl) => [6 + pl.length, type, ts & 255, (ts >> 8) & 255, (ts >> 16) & 255, (ts >>> 24) & 255, ...pl];

test("black box capture list skips empty slots", () => {
  const p = u8(0x10, 0x27, 0, 0,  2, 0x20, 0x01, 0xE8, 0x03, 0, 0,  0, 0, 0, 0, 0, 0, 0,  4, 0x00, 0x02, 0x05, 0, 0, 0);
  const r = P.decodeBbCaps(p);
  assert.equal(r.now_ms, 10000);
  assert.deepEqual(r.captures, [{ slot: 0, trigger: "hard reset", bytes: 288, age_ms: 1000, previous_boot: false },
                                { slot: 2, trigger: "detach", bytes: 512, age_ms: 5, previous_boot: false }]);
  assert.equal(r.noinit, null);   // older firmware: no flags, no boot readout
  assert.throws(() => P.decodeBbCaps(u8(1, 2, 3)), /too short/);
});

test("black box download file: k2-blackbox v1 with the raw records", () => {
  const data = u8(...bbRec(14, 1000, 1, 0, 0, 0), ...bbRec(14, 2000, 2, 0, 0, 0));
  const ev = P.parseBbRecords(data);
  const j = JSON.parse(P.bbFile({ kind: "capture", slot: 1, trigger: "reboot", previous_boot: true, age_ms: 0 }, data, ev));
  assert.equal(j.format, "k2-blackbox"); assert.equal(j.version, 1); assert.equal(j.kind, "capture");
  assert.equal(j.previous_boot, true); assert.equal(j.bytes, data.length);
  assert.deepEqual(Array.from(Buffer.from(j.records_b64, "base64")), Array.from(data));
  const l = JSON.parse(P.bbFile({ kind: "live", head: 4096, overwritten: false }, data, ev));
  assert.equal(l.kind, "live"); assert.equal(l.head, 4096); assert.equal(l.slot, undefined);
});

test("black box capture list: previous-boot flags and the boot's noinit readout", () => {
  const p = u8(0x10, 0x27, 0, 0,  7, 0x00, 0x06, 0, 0, 0, 0,  0, 0, 0, 0, 0, 0, 0,  1, 0x10, 0x00, 0x05, 0, 0, 0,
               1, 0, 0,  5, 1, 0x00, 0x06);
  const r = P.decodeBbCaps(p);
  assert.deepEqual(r.captures, [{ slot: 0, trigger: "reboot", bytes: 1536, age_ms: 0, previous_boot: true },
                                { slot: 2, trigger: "contract", bytes: 16, age_ms: 5, previous_boot: false }]);
  assert.deepEqual(r.noinit, { result: "kept", kept: 1, tail_bytes: 1536 });
});

test("black box capture read header", () => {
  const r = P.decodeBbCapRead(u8(8, 0x10, 0, 0, 0, 0x40, 0, 0, 0, 9, 9));
  assert.equal(r.filling, true); assert.equal(r.next, 16); assert.equal(r.len, 64);
  assert.deepEqual(Array.from(r.data), [9, 9]);
});

test("black box records decode to messages, VBUS, resets and CC events", () => {
  const bytes = Uint8Array.from([
    ...bbRec(1, 5000, 0xE0, 0x81, 0x11, 0x2C, 0x91, 0x01, 0x27, 0, 0, 0, 0),   // Rx Source_Capabilities, 1 object, crc
    ...bbRec(3, 14800, 0x82, 0x12, 0x00, 0x00, 0x00, 0x00),                   // Tx header 0x1282 = Request, no object bytes kept
    ...bbRec(12, 15000, 0x88, 0x13, 0x9C, 0xFF),                              // 5000 mV, -100 mA
    ...bbRec(5, 20000, 0),                                                    // hard reset rx
    ...bbRec(6, 21000, 0, 0, 0),                                              // detach
    ...bbRec(4, 22000, 1, 5, 0x10),                                           // TX no GoodCRC
    6, 1, 0,                                                                  // truncated tail
  ]);
  const ev = P.parseBbRecords(bytes);
  assert.equal(ev.length, 6);
  assert.equal(ev[0].kind, "msg"); assert.equal(ev[0].dir, "rx"); assert.equal(ev[0].name, "Source_Capabilities");
  assert.deepEqual(ev[0].objects, [0x2701912C]); assert.equal(ev[0].t_us, 0);
  assert.equal(ev[1].name, "Request"); assert.equal(ev[1].dir, "tx"); assert.equal(ev[1].t_us, 9800);
  assert.equal(ev[2].mv, 5000); assert.equal(ev[2].ma, -100);
  assert.equal(ev[3].name, "hard reset rx");
  assert.equal(ev[4].kind, "cc"); assert.equal(ev[4].attach, false);
  assert.equal(ev[5].name, "TX no GoodCRC (retries)");
  assert.equal(P.formatBbDelta(9800), "9.8 ms"); assert.equal(P.formatBbDelta(500000), "500 ms"); assert.equal(P.formatBbDelta(2000000), "2.00 s");
  assert.equal(JSON.parse(P.bbJson({ slot: 1, trigger: "detach", age_ms: 5, bytes: 9 }, ev)).events.length, 6);
  assert.equal(P.parseBbRecords(Uint8Array.from(bbRec(4, 0, 4, 4, 0)))[0].name, "TX sent inline (acks collide)");
});

test("black box JSON carries the device identity and the caps fingerprint", () => {
  const le = (v) => [v & 255, (v >> 8) & 255, (v >> 16) & 255, (v >>> 24) & 255];
  const bytes = Uint8Array.from([
    // Rx Source_Capabilities from a source (header 0x2101): 5 V 3 A fixed, PPS 2.1-11 V 3 A
    ...bbRec(1, 1000, 0xE0, 0x01, 0x21, ...le(0x0001912C), ...le(0xC0DC213C), 0, 0, 0, 0),
    // Rx Discover Identity ACK on SOP from a sink-role device (0x400F): VID 18D1, PID 4EE1
    ...bbRec(1, 2000, 0xE0, 0x0F, 0x40, ...le(0xFF008041), ...le(0x000018D1), ...le(0), ...le(0x4EE10000), 0, 0, 0, 0),
    // the same from the source role (0x410F): Apple 05AC:1234
    ...bbRec(1, 3000, 0xE0, 0x0F, 0x41, ...le(0xFF008041), ...le(0x000005AC), ...le(0), ...le(0x12340000), 0, 0, 0, 0),
  ]);
  const ev = P.parseBbRecords(bytes);
  const id = P.bbIdentity(ev);
  assert.equal(id.fp, "33W 1PDO+1PPS");
  assert.equal(id.dev, "18D1:4EE1");
  assert.equal(id.src, "05AC:1234");
  assert.equal(id.key, "18D1:4EE1");
  const j = JSON.parse(P.bbJson({ slot: 0, trigger: "contract", age_ms: 1, bytes: 9 }, ev));
  assert.equal(j.identity.key, "18D1:4EE1"); assert.equal(j.identity.fp, "33W 1PDO+1PPS");
  assert.equal(P.bbIdentity([]).key, "?");
});

test("black box JSON carries the negotiated link, as the firmware decodes it", () => {
  const le = (v) => [v & 255, (v >> 8) & 255, (v >> 16) & 255, (v >>> 24) & 255];
  const eudo = (2 << 28 | 4 << 21 | 3 << 19 | 3 << 17) >>> 0;
  const bytes = Uint8Array.from([
    ...bbRec(3, 10, 0x08, 0x11, ...le(eudo)),                                                   // Tx Enter_USB: USB4 Gen4, optical, 5 A
    ...bbRec(1, 20, 0xE0, 0x0F, 0x21, ...le(0x80878104), ...le(3 << 16 | 1 << 24), 0, 0, 0, 0), // Enter Mode TBT3 request
    ...bbRec(1, 30, 0xE0, 0x0F, 0x10, ...le(0x80878144), 0, 0, 0, 0),                           // ACK
    ...bbRec(1, 40, 0xE0, 0x0F, 0x11, ...le(0xFF018144), 0, 0, 0, 0),                           // DP Enter Mode ACK
    ...bbRec(1, 50, 0xE0, 0x0F, 0x21, ...le(0xFF018111), ...le(1 << 10), 0, 0, 0, 0),           // DP Configure: pin C
    ...bbRec(1, 60, 0xE0, 0x0F, 0x10, ...le(0xFF018151), 0, 0, 0, 0),                           // ACK
    ...bbRec(1, 70, 0xC0, 0x0F, 0x50, ...le(0xFF008041), ...le(4 << 27), ...le(0), ...le(0), ...le(4 | 2 << 5), 0, 0, 0, 0), // e-marker
    ...bbRec(1, 80, 0xE0, 0x0F, 0x40, ...le(0xFF008041), ...le((1 << 31 | 1 << 30) >>> 0), ...le(0), ...le(0), 0, 0, 0, 0),  // partner
  ]);
  const ev = P.parseBbRecords(bytes);
  const l = P.bbLink(ev);
  assert.equal(l.usb, "USB4 Gen4 80G"); assert.equal(l.tbt, "TBT3 40G act"); assert.equal(l.dp, "C");
  assert.equal(l.cable, "80G 5A act"); assert.equal(l.peer, "host+dev");
  assert.equal(l.text, "USB4 Gen4 80G | TBT3 40G act | DP alt C | cable 80G 5A act | partner USB host+dev");
  const j = JSON.parse(P.bbJson({ slot: 0, trigger: "contract", age_ms: 1, bytes: 9 }, ev));
  assert.equal(j.link.dp, "C"); assert.equal(j.link.text, l.text);
  const none = P.bbLink([]);
  assert.equal(none.text, "not seen"); assert.equal(none.usb, undefined);
  // a TBT3 request that was never acknowledged is not a negotiated link
  const nak = P.parseBbRecords(Uint8Array.from([...bbRec(1, 20, 0xE0, 0x0F, 0x21, ...le(0x80878104), ...le(3 << 16), 0, 0, 0, 0),
                                                ...bbRec(1, 30, 0xE0, 0x0F, 0x10, ...le(0x80878184), 0, 0, 0, 0)]));
  assert.equal(P.bbLink(nak).text, "not seen");
});

const emget = (seq, name, vid, pid) =>
  [0, seq & 255, seq >> 8, ...Array.from(name.padEnd(24, "\0"), (c) => c.charCodeAt(0)), vid & 255, vid >> 8, pid & 255, pid >> 8];

test("saved cables: list pages through the library and reads each name", async () => {
  const { link, sent } = rig((f) => [f[5] === 0 ? rsp(0x61, f[3], 0, [0, 2, 2, 5, 0, 9, 0])
    : rsp(0x61, f[3], 0, emget(f[6] | (f[7] << 8), f[6] === 5 ? "Apple-USB2-60W" : "b", 0x5AC, 2))]);
  const l = await new P.K2Remote(link).emList();
  assert.deepEqual(l.map((c) => c.seq), [5, 9]);
  assert.equal(l[0].name, "Apple-USB2-60W");
  assert.equal(l[0].vid, 0x5AC);
  assert.deepEqual(Array.from(sent[0].slice(5, 7)), [0, 0]);
});

test("saved cables: rename, delete confirm byte and spoof arm", async () => {
  const { link, sent } = rig((f) => [f[5] === 4 ? rsp(0x61, f[3], 0, [0, 7, 0])
    : f[5] === 1 ? rsp(0x61, f[3], 0, emget(7, "My cable", 0, 0))
    : f[5] === 3 ? rsp(0x61, f[3], 0, [0])
    : rsp(0x61, f[3], 0, [0, 1, 3, 0, 2, 0, 7, 0])]);
  const k = new P.K2Remote(link);
  assert.equal((await k.emRename(7, "My cable")).name, "My cable");
  assert.deepEqual(Array.from(sent[0].slice(5, 8)), [4, 7, 0]);
  await k.emDelete(7);
  assert.deepEqual(Array.from(sent[2].slice(5, 9)), [3, 7, 0, 1]);
  const s = await k.emSpoof(7);
  assert.deepEqual([s.active, s.requests, s.replies, s.seq], [true, 3, 2, 7]);
  assert.deepEqual(Array.from(sent[3].slice(5, 9)), [5, 1, 7, 0]);
  await assert.rejects(() => k.emRename(7, "bad/name"), RangeError);
});

test("saved cables: spoof a built-in cable with builtin:N", async () => {
  const { link, sent } = rig((f) => [rsp(0x61, f[3], 0, [0, 1, 3, 0, 2, 0, 0, 0])]);
  const k = new P.K2Remote(link);
  await k.emSpoof("builtin:3");
  assert.deepEqual(Array.from(sent[0].slice(5, 8)), [5, 3, 3]);
  await k.emSpoof("builtin:0");
  assert.deepEqual(Array.from(sent[1].slice(5, 8)), [5, 3, 0]);
  for (const id of [8, 9, 10, 11]) {
    await k.emSpoof(`builtin:${id}`);
    assert.deepEqual(Array.from(sent.at(-1).slice(5, 8)), [5, 3, id]);
  }
  await assert.rejects(() => k.emSpoof("builtin:12"), RangeError);
  await assert.rejects(() => k.emSpoof("builtin:x"), RangeError);
});

test("saved cables: library error codes surface by name", async () => {
  const { link } = rig((f) => [rsp(0x61, f[3], 0, [6, 0, 0, 0, 0, 0, 0, 0])]);
  await assert.rejects(() => new P.K2Remote(link).emSpoof(7), /live sink/);
});

test("e-marker learn: run sends the options, then reads every transcript entry", async () => {
  const sum = [0, 1, 1, 4, 0, 0, 1, 2, 0, 0xD9, 0x22, 0x16, 0x61];
  const ent = [0, 0, 3, 2, 1, 1, 3, 0x4F, 0x01, 0x1F, 0xA0, 0xD9, 0x22, 0x5F, 0xA0, 0xD9, 0x22, 0x02, 0xCD, 0x01, 0xAB, 7, 0, 0, 0];
  const { link, sent } = rig((f) => [rsp(0x61, f[3], 0, f[6] === 1 ? sum : ent)]);
  const k = new P.K2Remote(link);
  const r = await k.emLearn([{ svid: 0x22D9, cmd: 31, vdos: [] }], true, false);
  assert.deepEqual(Array.from(sent[0].slice(5, 13)), [6, 1, 1, 1, 0xD9, 0x22, 31, 0]);
  assert.deepEqual(Array.from(sent[1].slice(5, 8)), [6, 2, 0]);
  assert.equal(r.summary.outcome, "learned");
  assert.equal(r.summary.pid, 0x6116);
  assert.equal(r.entries[0].step, "seed");
  assert.deepEqual(r.entries[0].request, [0x22D9A01F]);
  assert.deepEqual(r.entries[0].reply, [0x22D9A05F, 0xAB01CD02, 7]);
  await assert.rejects(() => k.emLearn([1, 2, 3, 4, 5].map(() => ({ svid: 1, cmd: 1 }))), RangeError);
  await assert.rejects(() => k.emLearn([{ svid: 1, cmd: 32 }]), RangeError);
});

test("e-marker learn: a raw seed sends the exact header and up to six VDOs; a big entry arrives in chunks", async () => {
  const sum = [0, 1, 1, 4, 0, 0, 1, 2, 0, 0xD9, 0x22, 0x16, 0x61];
  const w = (x) => [x & 255, (x >>> 8) & 255, (x >>> 16) & 255, (x >>> 24) & 255];
  const req = [0x22D9A11F, 0, 0, 0x0E4AD139, 0x2F2DF86F, 0x50111FA6, 0x70F446DC];
  const rep = [0x22D9A15F, 0xA0000001, 0xA0000002, 0xA0000003, 0xA0000004, 0xA0000005, 0xA0000006];
  const words = [...req, ...rep];
  const head = [0, 0, 3, 2, 7, 1, 7, 0x5F, 0xA1];
  const { link, sent } = rig((f) => {
    if (f[6] === 1) return [rsp(0x61, f[3], 0, sum)];
    const first = f[8];   // [6, 2, i] or [6, 2, i, first]: the frame is zero padded, so no first word reads 0
    return [rsp(0x61, f[3], 0, [...head, ...words.slice(first, first + 12).flatMap(w)])];
  });
  const k = new P.K2Remote(link);
  const r = await k.emLearn([{ hdr: 0x22D9A11F, vdos: req.slice(1, 7) }], false, false);
  assert.deepEqual(Array.from(sent[0].slice(5, 13)), [6, 1, 0, 1, 0xD9, 0x22, 0xFF, 6]);
  assert.deepEqual(Array.from(sent[0].slice(13, 15)), [0x1F, 0xA1]);
  assert.deepEqual(Array.from(sent[0].slice(15, 19)), [0, 0, 0, 0]);   // VDO 1
  assert.deepEqual(Array.from(sent[0].slice(23, 27)), [0x39, 0xD1, 0x4A, 0x0E]);   // VDO 3
  assert.deepEqual(r.entries[0].request, req);
  assert.deepEqual(r.entries[0].reply, rep);
  assert.deepEqual(Array.from(sent[2].slice(5, 9)), [6, 2, 0, 12]);   // the second chunk asks from word 12
  await assert.rejects(() => k.emLearn([{ hdr: 0x22D9A11F, vdos: [1, 2, 3, 4, 5, 6, 7] }]), RangeError);
  await assert.rejects(() => k.emLearn([0, 1].map(() => ({ hdr: 0x22D9A11F, vdos: req.slice(1, 7) }))), RangeError);
});

test("e-marker learn: the summary carries the answered combination when the firmware sends it", async () => {
  const sum = [0, 1, 1, 4, 0, 0, 0, 2, 0, 0xD9, 0x22, 0x16, 0x61];
  let { link } = rig((f) => [rsp(0x61, f[3], 0, [...sum, 2, 2, 1, 2])]);
  let r = await new P.K2Remote(link).emLearned();
  assert.deepEqual([r.summary.orientation, r.summary.header_rev, r.summary.svdm, r.summary.attempt], ["B", "PD 3.x", "1.0", 2]);
  ({ link } = rig((f) => [rsp(0x61, f[3], 0, sum)]));
  r = await new P.K2Remote(link).emLearned();
  assert.deepEqual([r.summary.orientation, r.summary.header_rev, r.summary.svdm, r.summary.attempt], [null, null, null, null]);
  assert.equal(r.summary.pid, 0x6116);
});

test("e-marker learn: the summary carries the read mode and the acked-no-answer outcome", async () => {
  const sum = [0, 1, 1, 4, 0, 0, 0, 2, 0, 0xD9, 0x22, 0x16, 0x61];
  let { link } = rig((f) => [rsp(0x61, f[3], 0, [...sum, 2, 2, 1, 2, 2, 1])]);
  let r = await new P.K2Remote(link).emLearned();
  assert.deepEqual([r.summary.read_mode, r.summary.attached, r.summary.acks], ["attached", true, 1]);
  ({ link } = rig((f) => [rsp(0x61, f[3], 0, [0, 4, ...sum.slice(2), 0, 0, 0, 0, 2, 1])]));
  r = await new P.K2Remote(link).emLearned();
  assert.equal(r.summary.outcome, "acked-no-answer");
  for (const old of [sum, [...sum, 2, 2, 1, 2]]) {
    ({ link } = rig((f) => [rsp(0x61, f[3], 0, old)]));
    r = await new P.K2Remote(link).emLearned();
    assert.deepEqual([r.summary.attached, r.summary.acks], [null, null]);
    assert.equal(r.summary.pull_down, null);
  }
  ({ link } = rig((f) => [rsp(0x61, f[3], 0, [0, 2, ...sum.slice(2), 0, 0, 0, 0, 1, 0, 3])]));
  r = await new P.K2Remote(link).emLearned();
  assert.equal(r.summary.pull_down, "cc2");
});

test("e-marker learn: a busy refusal and the unmatched log", async () => {
  const bz = rig((f) => [rsp(0x61, f[3], 0, [7])]);
  await assert.rejects(() => new P.K2Remote(bz.link).emLearn([]), /busy/);
  const { link, sent } = rig((f) => [rsp(0x61, f[3], 0, f[6] === 255 ? [0, 5, 0, 1]
    : [0, 5, 0, 1, 2, 1, 0x8F, 0x14, 0x11, 0xA0, 0xD9, 0x22])]);
  const u = await new P.K2Remote(link).emUnmatched();
  assert.deepEqual(Array.from(sent[1].slice(5, 7)), [7, 0]);
  assert.equal(u.total, 5);
  assert.equal(u.entries[0].sop, "SOP''");
  assert.deepEqual(u.entries[0].words, [0x22D9A011]);
});

// ---- HTTP transport (the K2's own web server over USB networking) ---------------------------

const toHex = (b) => Buffer.from(b).toString("hex");
function httpRig(answer) {
  const calls = [];
  const fetch = async (url, init = {}) => {
    calls.push({ url, method: init.method || "GET", headers: init.headers || {} });
    return answer(url, calls[calls.length - 1]);
  };
  const t = P.httpTransport("", { fetch });
  const link = new P.Link(t, { timeoutMs: 0 });   // the fetch mock answers immediately; no wall-clock watchdog
  return { calls, link, t };
}
const jsonRes = (obj, status = 200) => ({ ok: status === 200, status, json: async () => obj, arrayBuffer: async () => new ArrayBuffer(0) });
const frameOf = (url) => Uint8Array.from(Buffer.from(new URL(url, "http://k2").searchParams.get("hex"), "hex"));

test("http: a request goes to /api/frame as hex with the X-K2 header and the response feeds the link", async () => {
  const { calls, link } = httpRig((url) => jsonRes({ rsp: toHex(rsp(3, frameOf(url)[3], 0, [1, 2, 3])) }));
  const r = await link.call(P.CMD.GET_STATE);
  assert.deepEqual(Array.from(r.payload), [1, 2, 3]);
  assert.equal(calls.length, 1);
  assert.equal(calls[0].method, "POST");
  assert.equal(calls[0].headers["X-K2"], "1");
  assert.match(calls[0].url, /^\/api\/frame\?hex=a54b03[0-9a-f]{122}$/);
  assert.ok(!/confirm/.test(calls[0].url));
});

test("http: VBUS-changing commands carry confirm=1, status reads do not", async () => {
  const { calls, link } = httpRig((url) => { const f = frameOf(url); return jsonRes({ rsp: toHex(rsp(f[2], f[3], 0, [0])) }); });
  const k2 = new P.K2Remote(link);
  await link.call(P.CMD.PD_RESET);
  await link.call(P.CMD.PD_RELEASE);
  await link.call(P.CMD.PD_REQUEST, [1, 1, 0x88, 0x13, 0xB8, 0x0B]);
  await link.call(P.CMD.FC, [0]);
  await link.call(P.CMD.FC, [2, 1]);
  await link.call(P.CMD.FC, [3, 0, 0x88, 0x13, 1]);
  await link.call(P.CMD.FC, [1]);
  await link.call(P.CMD.PING);
  await link.call(P.CMD.PD_ATTACH, [0x88, 0x13]);   // takes the Rd and asks for a contract: same gate as PD_REQUEST
  await link.call(P.CMD.ACTION, [P.ACTIONS["fc-scan"], 1]);   // the scan walks VBUS up: the same gate
  await link.call(P.CMD.ACTION, [P.ACTIONS["pd-rescan"]]);    // an action that never raises VBUS: no flag
  await link.call(P.CMD.GUARD, [6, 1, 0x88, 0x13, 0xD0, 0x07]);   // supply-set switches the bench supply on
  await link.call(P.CMD.GUARD, [7]);                           // supply off: toward safe
  await link.call(P.CMD.GUARD, [0, 2]);                        // status
  assert.deepEqual(calls.map((c) => /&confirm=1$/.test(c.url)), [true, true, true, false, true, true, true, false, true, true, false, true, false, false]);
  assert.ok(k2);
});

test("http: a 403 from the device rejects the call with the HTTP status", async () => {
  const { link } = httpRig(() => jsonRes({ error: "confirm required" }, 403));
  await assert.rejects(() => link.call(P.CMD.PD_RESET), /HTTP 403/);
});

test("http: a network failure rejects the call", async () => {
  const { link } = httpRig(() => { throw new Error("offline"); });
  await assert.rejects(() => link.call(P.CMD.PING), /offline/);
});

test("http: a refused screenshot names the device's reason", async () => {
  const { t } = httpRig(() => jsonRes({ error: "busy: a PD timing run is on the wire; screenshot after it" }, 503));
  await assert.rejects(() => t.screenshot(), /HTTP 503: busy: a PD timing run/);
});

test("http: screenshot decodes the BMP (RGB565 top-down) into rgba", async () => {
  const w = 2, h = 2, hdr = new Uint8Array(66), dv = new DataView(hdr.buffer);
  hdr[0] = 0x42; hdr[1] = 0x4D; dv.setUint32(10, 66, true); dv.setUint32(18, w, true); dv.setInt32(22, -h, true); dv.setUint16(28, 16, true);
  const px = new Uint16Array([0xF800, 0x07E0, 0x001F, 0xFFFF]);
  const body = new Uint8Array(66 + 8); body.set(hdr); body.set(new Uint8Array(px.buffer), 66);
  const { calls, t } = httpRig(() => ({ ok: true, status: 200, arrayBuffer: async () => body.buffer }));
  const shot = await t.screenshot();
  assert.equal(calls[0].url, "/api/screenshot.bmp");
  assert.equal(shot.width, 2); assert.equal(shot.height, 2);
  assert.deepEqual(Array.from(shot.rgba.slice(0, 4)), [255, 0, 0, 255]);
  assert.deepEqual(Array.from(shot.rgba.slice(4, 8)), [0, 255, 0, 255]);
  assert.deepEqual(Array.from(shot.rgba.slice(8, 12)), [0, 0, 255, 255]);
  assert.deepEqual(Array.from(shot.rgba.slice(12, 16)), [255, 255, 255, 255]);
});

test("http: K2Remote.screenshot uses the transport's own path", async () => {
  const { link, t } = httpRig(() => jsonRes({}));
  t.screenshot = async () => ({ width: 1, height: 1, rgba: new Uint8ClampedArray(4) });
  assert.equal((await new P.K2Remote(link).screenshot()).width, 1);
});

test("http: the dashboard embeds the HTTP transport and picks it when served by the device", () => {
  const html = readFileSync(path.join(here, "../tools/web/k2.html"), "utf8");
  assert.match(html, /httpTransport/);
  assert.match(html, /\/api\/ping/);
});

test("report cards: list reads each card in three chunks and counts the verdicts", async () => {
  const payload = Uint8Array.from(Buffer.from(
    readFileSync(path.join(here, "fixtures", "report_card_sample.hex"), "utf8").trim(), "hex"));
  const { link, sent } = rig((f) => [f[5] === 0 ? rsp(0x62, f[3], 0, [0, 1, 1, 3, 0])
    : rsp(0x62, f[3], 0, [0, f[8], ...payload.slice(48 * f[8], 48 * f[8] + 48)])]);
  const l = await new P.K2Remote(link).cardsList();
  assert.equal(l.length, 1);
  assert.deepEqual([l[0].no, l[0].name, l[0].vid, l[0].pid, l[0].runs, l[0].pdos, l[0].state],
                   [3, "Desk 65W", 0x5AC, 0x1234, 2, 5, "Complete"]);
  assert.deepEqual([l[0].pass, l[0].fail, l[0].skip], [1, 2, 1]);
  assert.deepEqual(l[0].groups, ["PD", "AFC", "SCP"], "the groups that ran (pass or fail), payload order");
  assert.deepEqual(Array.from(sent[3].slice(5, 9)), [1, 3, 0, 2]);
  assert.equal(l[0].level, undefined, "a format 4 card has no run level");
});

test("report cards: the list carries the run level as k2_remote names it (Publish takes Deep runs only)", async () => {
  const base = Buffer.from(readFileSync(path.join(here, "fixtures", "report_card_sample.hex"), "utf8").trim(), "hex");
  for (const [byte, want] of [[0, undefined], [1, "light"], [2, "deep"], [3, "old"]]) {
    const b = new Uint8Array(250); b.set(base); b[33] = 10; b[197] = byte;
    const { link } = rig((f) => [f[5] === 0 ? rsp(0x62, f[3], 0, [0, 1, 1, 3, 0])
      : rsp(0x62, f[3], 0, [0, f[8], ...b.slice(48 * f[8], 48 * f[8] + 48)])]);
    assert.equal((await new P.K2Remote(link).cardsList())[0].level, want, String(byte));
  }
});

test("report cards: a device error is reported by name", async () => {
  const { link } = rig((f) => [rsp(0x62, f[3], 0, [2])]);
  await assert.rejects(() => new P.K2Remote(link).cardsList(), /cards list: not found/);
});

// ---- WebUSB transport (the vendor interface; the replacement for WebHID on Android and desktop) ---------

function usbConfig({ vendor = true, hid = true, vendorClass = 0xFF, vendorType = "bulk" } = {}) {
  const interfaces = [];
  if (hid) interfaces.push({ interfaceNumber: 0, alternates: [{ alternateSetting: 0, interfaceClass: 3,
    endpoints: [{ endpointNumber: 1, direction: "in", type: "interrupt", packetSize: 64 }] }] });
  if (vendor) interfaces.push({ interfaceNumber: 2, alternates: [
    { alternateSetting: 1, interfaceClass: 0xFF, endpoints: [] },
    { alternateSetting: 0, interfaceClass: vendorClass, endpoints: [
      { endpointNumber: 3, direction: "out", type: vendorType, packetSize: 64 },
      { endpointNumber: 3, direction: "in", type: vendorType, packetSize: 64 }] }] });
  return { configurationValue: 1, interfaces };
}

// A WebUSB device whose IN endpoint is fed by the test (push) and whose OUT writes are recorded.
function fakeUsb(cfgOpts = {}) {
  const cfg = usbConfig(cfgOpts);
  const inq = [], waiters = [];
  const d = {
    vendorId: 0x0716, productId: 0x5060, opened: false, configuration: null, configurations: [cfg],
    log: [], out: [], readLens: [], onOut: null, outStatus: "ok",
    async open() { d.opened = true; d.log.push("open"); },
    async close() { d.opened = false; d.log.push("close"); d.fail(new Error("closed")); },
    async selectConfiguration(v) { d.configuration = cfg; d.log.push("select" + v); },
    async claimInterface(n) { d.log.push("claim" + n); },
    async releaseInterface(n) { d.log.push("release" + n); },
    async clearHalt(dir, ep) { d.log.push("halt:" + dir + ep); },
    async transferOut(ep, data) {
      const b = Uint8Array.from(data);
      d.out.push({ ep, b });
      if (d.outStatus !== "ok") return { status: d.outStatus, bytesWritten: 0 };
      if (d.onOut) setImmediate(() => d.onOut(b));
      return { status: "ok", bytesWritten: b.length };
    },
    transferIn(ep, len) {
      d.readLens.push([ep, len]);
      return new Promise((res, rej) => {
        const item = inq.shift();
        if (item) return item.err ? rej(item.err) : res(item.r);
        waiters.push({ res, rej });
      });
    },
    push(bytes, status = "ok") {
      const r = { status, data: bytes === null ? undefined : new DataView(Uint8Array.from(bytes).buffer) };
      const w = waiters.shift();
      if (w) w.res(r); else inq.push({ r });
    },
    fail(err) { const w = waiters.splice(0); w.forEach((x) => x.rej(err)); inq.push({ err }); },
  };
  return d;
}
const tick = () => new Promise((r) => setImmediate(r));

test("webusb: the vendor interface is found by class 0xFF with a bulk pair, alternate 0 only", () => {
  const f = P.usbVendorInterface(fakeUsb());
  assert.deepEqual(f, { configuration: 1, iface: 2, alt: 0, epIn: 3, epOut: 3, packetSize: 64 });
});

test("webusb: no vendor interface (HID only, interrupt endpoints, wrong class) gives null", () => {
  assert.equal(P.usbVendorInterface(fakeUsb({ vendor: false })), null);
  assert.equal(P.usbVendorInterface(fakeUsb({ vendorType: "interrupt" })), null);
  assert.equal(P.usbVendorInterface(fakeUsb({ vendorClass: 3 })), null);
});

test("webusb: open selects the configuration and claims the vendor interface", async () => {
  const d = fakeUsb();
  await P.webusbTransport(d).open();
  assert.deepEqual(d.log, ["open", "select1", "claim2"]);
});

test("webusb: open on a device without the interface fails with a clear error", async () => {
  await assert.rejects(P.webusbTransport(fakeUsb({ vendor: false })).open(), /vendor interface/);
});

test("webusb: a Link request is one raw 64-byte bulk OUT and the bulk IN answer completes it", async () => {
  const d = fakeUsb();
  const t = P.webusbTransport(d);
  await t.open();
  d.onOut = (f) => d.push(rsp(f[2], f[3], 0, [9]));
  const link = new P.Link(t, { timeoutMs: 0 });
  const r = await link.call(P.CMD.PING);
  assert.deepEqual([...r.payload], [9]);
  assert.equal(d.out.length, 1);
  assert.equal(d.out[0].ep, 3);
  assert.deepEqual([...d.out[0].b.slice(0, 5)], [0xA5, 0x4B, 0x01, 0x01, 0x00]);
  assert.equal(d.out[0].b.length, 64);
  assert.deepEqual(d.readLens[0], [3, 64]);
  await t.close();
});

test("webusb: zero-length packets are skipped, log frames reach onLog", async () => {
  const d = fakeUsb();
  const t = P.webusbTransport(d);
  await t.open();
  d.onOut = (f) => { d.push([]); d.push(rsp(f[2], f[3], 0)); };
  const link = new P.Link(t, { timeoutMs: 0 });
  const logs = [];
  link.onLog = (s) => logs.push(s);
  d.push(LOG);
  await link.call(P.CMD.PING);
  assert.equal(logs.length, 1);
  await t.close();
});

test("webusb: short chunks are reassembled and a double frame is split", async () => {
  const d = fakeUsb();
  const t = P.webusbTransport(d);
  await t.open();
  const seen = [];
  t.attach({ feed: (f) => seen.push(Uint8Array.from(f)) });
  const a = rsp(3, 1, 0, [1]), b = rsp(3, 2, 0, [2]);
  d.push(a.slice(0, 20)); d.push(a.slice(20)); d.push(new Uint8Array([...b, ...rsp(3, 3, 0, [3])]));
  for (let i = 0; i < 5; i++) await tick();
  assert.equal(seen.length, 3);
  assert.deepEqual([...seen[0]], [...a]);
  assert.equal(seen[2][3], 3);
  await t.close();
});

test("webusb: a stalled IN endpoint is cleared and reading continues", async () => {
  const d = fakeUsb();
  const t = P.webusbTransport(d);
  await t.open();
  const seen = [];
  t.attach({ feed: (f) => seen.push(f), abort: () => {} });
  d.push(null, "stall");
  d.push(rsp(3, 1, 0));
  for (let i = 0; i < 5; i++) await tick();
  assert.ok(d.log.includes("halt:in3"));
  assert.equal(seen.length, 1);
  await t.close();
});

test("webusb: an unplugged device (transferIn rejects) aborts the pending request and reports", async () => {
  const d = fakeUsb();
  const t = P.webusbTransport(d);
  await t.open();
  let reported = null;
  t.onClose = (e) => { reported = e; };
  const link = new P.Link(t, { timeoutMs: 0 });
  const p = link.call(P.CMD.PING);
  await tick();
  d.fail(new Error("NetworkError: device unplugged"));
  await assert.rejects(p, /unplugged/);
  assert.match(reported.message, /unplugged/);
});

test("webusb: a failed bulk OUT throws and the call rejects", async () => {
  const d = fakeUsb();
  const t = P.webusbTransport(d);
  await t.open();
  d.outStatus = "stall";
  const link = new P.Link(t, { timeoutMs: 0 });
  await assert.rejects(link.call(P.CMD.PING), /USB write failed/);
  assert.ok(d.log.includes("halt:out3"));
  await t.close();
});

test("webusb: close releases the interface and stops the read loop without reporting", async () => {
  const d = fakeUsb();
  const t = P.webusbTransport(d);
  await t.open();
  let reported = false;
  t.onClose = () => { reported = true; };
  t.attach({ feed() {}, abort() {} });
  await tick();
  await t.close();
  await tick();
  assert.deepEqual(d.log.slice(-2), ["release2", "close"]);
  assert.equal(reported, false);
});

test("webusb: the screenshot stream (many frames back to back) arrives in order", async () => {
  const d = fakeUsb();
  const t = P.webusbTransport(d);
  await t.open();
  const seen = [];
  t.attach({ feed: (f) => seen.push(f[3]), abort() {} });
  for (let i = 1; i <= 40; i++) d.push(rsp(0x0A, i, 0));
  for (let i = 0; i < 60; i++) await tick();
  assert.deepEqual(seen, Array.from({ length: 40 }, (_, i) => i + 1));
  await t.close();
});

test("webhid: hidTransport sends report 0 and feeds input reports to the link", async () => {
  const sent = [];
  const dev = { opened: true, sendReport: async (id, f) => { sent.push([id, f]); }, oninputreport: null, close: async () => {} };
  const t = P.hidTransport(dev);
  const got = [];
  t.attach({ feed: (f) => got.push([...f]) });
  await t.send(P.packRequest(P.CMD.PING, 1));
  const r = rsp(1, 1, 0);
  dev.oninputreport({ data: new DataView(r.buffer, r.byteOffset, r.byteLength) });
  assert.equal(sent[0][0], 0);
  assert.deepEqual(got[0], [...r]);
});

test("webusb: the dashboard picks WebUSB when WebHID is missing and keeps WebHID otherwise", () => {
  const html = readFileSync(path.join(here, "../tools/web/k2.html"), "utf8");
  assert.match(html, /navigator\.usb\.requestDevice/);
  assert.match(html, /webusbTransport/);
  assert.match(html, /hidTransport/);
  assert.match(html, /"hid" in navigator/);
  assert.match(html, /connect-usb/);
});

// 2026-11-14: the dashboard auto-opened the bootloader (same VID:PID) the moment it enumerated and sent an app PING;
// the bootloader re-arms its OUT endpoint only after answering a frame it understands, so it stayed deaf to the
// flasher until a USB bus reset. The bootloader is told apart by its product string and gets no app frames.
test("hidRole: the bootloader's product string is not the app", () => {
  assert.equal(P.hidRole({ productName: "WITRN.K2" }), "bootloader");
  assert.equal(P.hidRole({ productName: "Open-K2 Logger" }), "app");
  assert.equal(P.hidRole({ productName: "" }), "unknown");
  assert.equal(P.hidRole({}), "unknown");
});

test("dashboard: open() refuses a bootloader before opening it (no app frame reaches the bootloader)", () => {
  const html = readFileSync(path.join(here, "../tools/web/k2.html"), "utf8");
  const body = html.slice(html.indexOf("async function open(dev)"));
  const guard = body.search(/P\.hidRole\(dev\) === "bootloader"/);
  assert.ok(guard > 0, "open(dev) checks P.hidRole");
  assert.ok(guard < body.indexOf("dev.open()"), "the check comes before dev.open()");
});

// ---- charger test from the host: units, cable, START / CANCEL (0x0B ops 4 and 5, k2/web-ct) ------------------------------
// Any command, scripted by a handler (cmd, payload, n) -> payload bytes or an Error.
function ctRig(handler) {
  const sent = [];
  const remote = new P.K2Remote({ call: async (cmd, payload = []) => {
    sent.push([cmd, [...payload]]);
    const p = handler(cmd, [...payload], sent.length);
    if (p instanceof Error) throw p;
    return { payload: u8(...p) };
  } });
  return { remote, sent };
}
const withRunId = (id, reason = 0) => { const m = new Uint8Array(TEST_HEADER2); new DataView(m.buffer).setUint32(1, id, true); m[10] = reason; return [...m]; };
const viewAt = (stage, confirming, message = "") => {
  const v = new Uint8Array(30); v[0] = P.TEST_STAGES.indexOf(stage); v[3] = 1 | (confirming ? 2 : 0);
  return [...v, ...[...message].map((c) => c.charCodeAt(0))];
};

test("charger-test start: confirm bit, preset bit, reply decode, busy and older firmware", async () => {
  let { remote, sent } = ctRig(() => [0, 0, 0, 0]);
  assert.deepEqual(await remote.chargerTestStart({ confirm: true }), { accepted: true, busy: false, refusal: null, refusal_mv: 0 });
  await remote.chargerTestStart({ confirm: true, allTests: false });
  await remote.chargerTestStart({});
  assert.deepEqual(sent, [[0x0B, [4, 3]], [0x0B, [4, 1]], [0x0B, [4, 2]]]);
  ({ remote } = ctRig(() => [1, 8, 0x34, 0x12]));
  assert.deepEqual(await remote.chargerTestStart({ confirm: true }),
    { accepted: false, busy: false, refusal: "load attached", refusal_mv: 0x1234 });
  ({ remote } = ctRig(() => new P.RemoteError(P.STATUS.BUSY, 0x0B)));
  const busy = await remote.chargerTestStart({ confirm: true });
  assert.equal(busy.accepted, false); assert.equal(busy.busy, true); assert.match(busy.refusal, /already holds/);
  for (const status of [P.STATUS.BAD_ARG, P.STATUS.BAD_LENGTH]) {
    ({ remote } = ctRig(() => new P.RemoteError(status, 0x0B)));
    await assert.rejects(() => remote.chargerTestStart({ confirm: true }), (e) => e instanceof P.FrameError && /older than/.test(e.message));
  }
  ({ remote } = ctRig(() => new P.RemoteError(P.STATUS.NEED_CONFIRM, 0x0B)));
  await assert.rejects(() => remote.chargerTestStart({}), (e) => e instanceof P.RemoteError && e.status === P.STATUS.NEED_CONFIRM);
  for (const bad of [[2, 0, 0, 0], [0, P.TEST_REASONS.length, 0, 0], [0, 0, 0]]) {
    ({ remote } = ctRig(() => bad));
    await assert.rejects(() => remote.chargerTestStart({ confirm: true }), P.FrameError);
  }
});

test("charger-test cancel names what the device's BACK stopped", async () => {
  for (const [i, name] of P.CT_STOPPED.entries()) {
    const { remote, sent } = ctRig(() => [i]);
    assert.deepEqual(await remote.chargerTestCancel(), { stopped: name });
    assert.deepEqual(sent, [[0x0B, [5]]]);
  }
  const { remote } = ctRig(() => [P.CT_STOPPED.length]);
  await assert.rejects(() => remote.chargerTestCancel(), P.FrameError);
});

test("charger units and cable: wire frames and the cable reply", async () => {
  let { remote, sent } = ctRig((cmd, p) => [p[0]]);
  assert.deepEqual(await remote.chargerUnits(["qc2", "pd", "pd-low"]), { units: ["qc2", "pd", "pd-low"], count: 3 });
  assert.deepEqual(await remote.chargerUnits([]), { units: ["default"], count: 0 });
  assert.deepEqual(sent, [[0x0C, [3, 1, 0, 12]], [0x0C, [0]]]);
  await assert.rejects(() => remote.chargerUnits(["qc9"]), RangeError);
  await assert.rejects(() => remote.chargerUnits(["qc2", "qc2"]), RangeError);
  const reply = new Uint8Array(30); reply[0] = 1; reply[1] = 4; reply[3] = 2; reply[4] = 0x12; reply.set([..."Anker 240W"].map((c) => c.charCodeAt(0)), 6);
  ({ remote, sent } = ctRig(() => [...reply]));
  assert.deepEqual(await remote.chargerCable({ kind: "builtin", seq: 4 }),
    { choice: "builtin", choice_seq: 4, run: "saved", run_seq: 0x12, run_name: "Anker 240W" });
  await remote.chargerCable({ kind: "saved", seq: 0x1234 });
  await remote.chargerCable();
  assert.deepEqual(sent, [[0x0D, [1, 4, 0]], [0x0D, [2, 0x34, 0x12]], [0x0D, []]]);
  await assert.rejects(() => remote.chargerCable({ kind: "clone", seq: 1 }), RangeError);
  assert.throws(() => P.decodeChargerCable(u8(...reply.slice(0, 29))), P.FrameError);
});

test("chargerSweepDepth: read and set frames mirror k2_remote.charger_sweep_depth", async () => {
  const { remote, sent } = ctRig((cmd, p) => [p.length ? p[0] : 1]);
  assert.equal(await remote.chargerSweepDepth(), "200");
  assert.equal(await remote.chargerSweepDepth("20"), "20");
  assert.deepEqual(sent, [[0x5D, []], [0x5D, [3]]]);
  await assert.rejects(() => remote.chargerSweepDepth("50"), RangeError);
  await assert.rejects(() => remote.chargerSweepDepth("phone"), RangeError);   // retired 2026-12-19
  assert.deepEqual(P.settingChoices(P.SETTINGS.find((s) => s.key === "sweep_resolution")), [[0, "100mV"], [1, "200mV"], [3, "20mV"]]);
  assert.deepEqual(P.SWEEP_DEPTHS, ["100", "200", "phone", "20"]);
});

test("chargerSvoocCap: the ceiling words and the ident mirror k2_remote.charger_svooc_cap", async () => {
  const le = (v) => [v & 255, v >> 8];
  // [mode, end, why, asks, word(2), vmax_mv(2), stop_ms(2), ident]: a deep run stopped by a quiet adapter
  const stopped = [1, 7, 0, 2, ...le(0x28), ...le(9100), ...le(3300), 0xAC];
  const s = P.decodeChargerSvoocCap(u8(...stopped));
  assert.deepEqual([s.mode, s.end, s.word, s.ma, s.vmax_mv, s.stop_ms, s.ident], ["on", "stopped", 0x28, 4000, 9100, 3300, 0xAC]);
  assert.equal(s.text, "stopped at 3.3s, <=9.1V, 4.0A 36W claimed");
  assert.equal(P.decodeChargerSvoocCap(u8(1, 5, 0, 4, ...le(0x6D), ...le(11120), 0, 0, 0)).text, "<=11.1V, 10.9A 121W claimed");
  assert.equal(P.decodeChargerSvoocCap(u8(1, 7, 0, 4, ...le(0x6D), ...le(11020), ...le(3300), 0)).text, "stopped at 3.3s, <=11.0V, 10.9A 120W claimed");
  const ab = P.decodeChargerSvoocCap(u8(1, 3, 6, 0, 0, 0, ...le(7983), ...le(1305), 0));
  assert.equal(ab.text, "aborted: sink, <=8.0V, none claimed");
  assert.equal(ab.ident, 0);
  // a Light / Medium run: the ident only
  const light = P.decodeChargerSvoocCap(u8(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xA8));
  assert.deepEqual([light.end, light.text, light.ident], ["not run", "-", 0xA8]);
  // older replies: 6 and 10 bytes read the missing fields as null
  const old = P.decodeChargerSvoocCap(u8(1, 5, 0, 4, ...le(0x6D)));
  assert.deepEqual([old.vmax_mv, old.stop_ms, old.ident, old.text], [null, null, null, "10.9A claimed"]);
  assert.equal(P.decodeChargerSvoocCap(u8(...stopped.slice(0, 10))).ident, null);
  assert.throws(() => P.decodeChargerSvoocCap(u8(1, 5)), P.FrameError);
  const { remote, sent } = ctRig(() => [...stopped]);
  await remote.chargerSvoocCap();
  await remote.chargerSvoocCap("usb-a");
  assert.deepEqual(sent, [[0x59, []], [0x59, [2]]]);
  await assert.rejects(() => remote.chargerSvoocCap("maybe"), RangeError);
  // the run summary's lines, as tools/charger_summary.py words them
  assert.deepEqual(P.svoocLines(light), ["VOOC family ident 0xA8"]);
  assert.deepEqual(P.svoocLines(s), ["VOOC family ident 0xAC", "SVOOC ceiling: stopped at 3.3s, <=9.1V, 4.0A 36W claimed (protocol read, no load)"]);
  assert.deepEqual(P.svoocLines(P.decodeChargerSvoocCap(u8(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0))), []);
  // the OPPO test (appended 2026-11-29): [.., ident, oppo_cable, oppo_auth(2)]; its line replaces the ceiling line
  const op = P.decodeChargerSvoocCap(u8(1, 7, 0, 4, ...le(0x6D), ...le(11020), ...le(3300), 0xAC, 1, ...le(3)));
  assert.deepEqual([op.oppo.cable, op.oppo.auth], [true, 3]);
  assert.equal(op.oppo.text, "cable presented, auth unanswered (3), stopped at 3.3s, <=11.0V, 10.9A 120W claimed");
  assert.deepEqual(P.svoocLines(op), ["VOOC family ident 0xAC", "OPPO test: " + op.oppo.text + " (protocol read, no load)"]);
  assert.equal(P.decodeChargerSvoocCap(u8(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xAC, 1, ...le(0))).oppo.text, "cable presented, auth unanswered (0)");
  // 2: the run heard no PD (a USB-A port, 2026-12-17): no SOP' challenge could come, the row says why
  const np = P.decodeChargerSvoocCap(u8(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xA8, 2, ...le(0))).oppo;
  assert.deepEqual([np.cable, np.no_pd, np.text], [true, true, "cable presented, no PD link, auth not asked"]);
  assert.equal(s.oppo, null);   // an 11-byte reply has none
  assert.deepEqual(P.svoocLines(null), []);
});

test("ctStartStep: started, guard refusal, refusal after the confirmation or the wait", () => {
  const st = (id) => ({ run_id: id });
  assert.deepEqual(P.ctStartStep(7, st(8), null, false), { moved: false, outcome: "started" });
  assert.deepEqual(P.ctStartStep(7, null, null, true), { moved: true, outcome: null });   // the K2 did not answer: keep looking
  assert.deepEqual(P.ctStartStep(7, st(7), { stage: "refuse" }, false), { moved: false, outcome: "guard" });
  assert.deepEqual(P.ctStartStep(7, st(7), { stage: "review", confirming: true }, false), { moved: true, outcome: null });
  assert.deepEqual(P.ctStartStep(7, st(7), { stage: "waiting" }, false), { moved: true, outcome: null });
  assert.deepEqual(P.ctStartStep(7, st(7), { stage: "listwarn" }, false), { moved: false, outcome: "listwarn" });
  assert.deepEqual(P.ctStartStep(7, st(7), { stage: "review", confirming: false }, true), { moved: true, outcome: "refused" });
  assert.deepEqual(P.ctStartStep(7, st(7), { stage: "review", confirming: false }, false), { moved: false, outcome: null });
  assert.deepEqual(P.ctStartStep(7, st(7), { stage: "running" }, true), { moved: true, outcome: null });
});

test("chargerTestRun: units and cable first, START, then follow the K2 until the run id goes up", async () => {
  const views = [viewAt("review", true), viewAt("waiting", false)];
  let polls = 0;
  const { remote, sent } = ctRig((cmd, p) => {
    if (cmd === 0x0C) return [p[0]];
    if (cmd === 0x0D) return new Array(30).fill(0);
    if (p[0] === 4) return [0, 0, 0, 0];
    if (p[0] === 3) return views.shift();
    return withRunId(polls++ < 3 ? 7 : 8);   // before, then 2 polls unchanged, then the new run
  });
  const steps = [];
  const r = await remote.chargerTestRun({ units: ["pd"], cable: { kind: "off" }, confirm: true, sleep: async () => {}, onStep: (s) => steps.push(s) });
  assert.deepEqual(r, { started: true, run_id: 8, previous_run_id: 7, list_warning: null });
  assert.deepEqual(sent.slice(0, 4), [[0x0C, [1, 0]], [0x0D, [0, 0, 0]], [0x0B, [2]], [0x0B, [4, 3]]]);
  assert.equal(steps.length, 3);
  assert.equal(steps[2].view, null);   // the run id moved: no view read
  assert.ok(!sent.some(([c, p]) => c === 0x0B && p[0] === 5), "no CANCEL for a started run");
});

test("chargerTestRun: refusals come back as values, never as a thrown error", async () => {
  const sleep = async () => {};
  // at once (the preflight)
  let { remote } = ctRig((cmd, p) => p[0] === 4 ? [1, 7, 0, 0] : withRunId(7));
  assert.deepEqual(await remote.chargerTestRun({ confirm: true, sleep }),
    { started: false, stage: "preflight", refusal: "no source", refusal_mv: 0, run_id: 7 });
  // busy
  ({ remote } = ctRig((cmd, p) => p[0] === 4 ? new P.RemoteError(P.STATUS.BUSY, 0x0B) : withRunId(7)));
  assert.equal((await remote.chargerTestRun({ confirm: true, sleep })).stage, "busy");
  // the Ra guard's Refuse stage: closed with CANCEL, as BACK would
  let sent;
  ({ remote, sent } = ctRig((cmd, p) => p[0] === 4 ? [0, 0, 0, 0] : p[0] === 3 ? viewAt("refuse", false) : p[0] === 5 ? [4] : withRunId(7)));
  const g = await remote.chargerTestRun({ confirm: true, sleep });
  assert.equal(g.stage, "guard"); assert.equal(g.refusal, P.CT_GUARD_REFUSAL);
  assert.deepEqual(sent.at(-1), [0x0B, [5]]);
  // its USB-A variant (a port that pulses VBUS with no sink): the footer on the view tells it apart, the K2's own words come back
  ({ remote, sent } = ctRig((cmd, p) => p[0] === 4 ? [0, 0, 0, 0] : p[0] === 3 ? viewAt("refuse", false, P.CT_PULSE_FOOTER) : p[0] === 5 ? [4] : withRunId(7)));
  const pg = await remote.chargerTestRun({ confirm: true, sleep });
  assert.equal(pg.stage, "guard"); assert.equal(pg.refusal, P.CT_PULSE_REFUSAL);
  assert.ok(pg.refusal.includes("USB-A port") && pg.refusal.includes("no e-marker") && !pg.refusal.includes("top port"));
  assert.deepEqual(sent.at(-1), [0x0B, [5]]);
  assert.equal(P.ctGuardRefusal(null), P.CT_GUARD_REFUSAL);
  assert.equal(P.ctGuardRefusal({ message: "Direct plug is the sure way" }), P.CT_GUARD_REFUSAL);
  // the list warning: reported once, then a second START (no extra flag) goes past it
  let starts = 0;
  const warns = [];
  ({ remote, sent } = ctRig((cmd, p) => p[0] === 4 ? (starts++, [0, 0, 0, 0]) : p[0] === 3 ? viewAt("listwarn", false) : withRunId(starts > 1 ? 8 : 7)));
  const lw = await remote.chargerTestRun({ confirm: true, sleep, onListWarning: (t) => warns.push(t) });
  assert.equal(lw.started, true); assert.equal(lw.list_warning, P.CT_LIST_WARNING);
  assert.deepEqual(warns, [P.CT_LIST_WARNING]);
  assert.equal(starts, 2);
  assert.ok(sent.filter((s) => s[0] === 0x0B && s[1][0] === 4).every((s) => s[1][1] === 3));   // confirm + all tests, never bit 2
  // after the wait: back on Review, run id unchanged; the metadata reason and the footer say why
  const views = [viewAt("waiting", false), viewAt("review", false, "No charger")];
  ({ remote } = ctRig((cmd, p) => p[0] === 4 ? [0, 0, 0, 0] : p[0] === 3 ? views.shift() : withRunId(7, 7)));
  assert.deepEqual(await remote.chargerTestRun({ confirm: true, sleep }),
    { started: false, stage: "final", refusal: "no source", message: "No charger", run_id: 7 });
  // the K2 not answering a poll is not a refusal
  let n = 0;
  ({ remote } = ctRig((cmd, p) => p[0] === 4 ? [0, 0, 0, 0] : ++n === 2 ? new P.RemoteTimeout() : p[0] === 3 ? viewAt("review", true) : withRunId(n > 4 ? 9 : 7)));
  assert.equal((await remote.chargerTestRun({ confirm: true, sleep })).started, true);
  // nothing happens: a bounded wait, then a timeout value
  ({ remote } = ctRig((cmd, p) => p[0] === 4 ? [0, 0, 0, 0] : p[0] === 3 ? viewAt("review", true) : withRunId(7)));
  assert.equal((await remote.chargerTestRun({ confirm: true, sleep })).stage, "timeout");
});

test("the live page names the stage and lights no running dot between rows", async () => {
  const html = await (await import("node:fs/promises")).readFile(new URL("../tools/web/k2.html", import.meta.url), "utf8");
  assert.match(html, /var il = st\.now && st\.now\.interlude !== "row" \? st\.now : null;/);
  assert.match(html, /current: il \? null : st\.current,/);
  assert.match(html, /k2\.chargerTest\("view", \{ now: false \}\)/);
});

test("http: charger-test START carries confirm=1; status, view and CANCEL do not", async () => {
  const { calls, link } = httpRig((url) => { const f = frameOf(url); return jsonRes({ rsp: toHex(rsp(f[2], f[3], 0, [0])) }); });
  await link.call(P.CMD.CHARGER_TEST, [4, 3]);
  await link.call(P.CMD.CHARGER_TEST, [3]);
  await link.call(P.CMD.CHARGER_TEST, [5]);
  await link.call(P.CMD.CHARGER_TEST, [2]);
  await link.call(P.CMD.CHARGER_TEST);
  assert.deepEqual(calls.map((c) => /&confirm=1$/.test(c.url)), [true, false, false, false, false]);
});

test("chargerTestRow reads one row of the table a status read describes", async () => {
  const meta = P.decodeChargerTest(TEST_HEADER2);
  const { remote, sent } = chargerRig([testPage(TEST_HEADER2, 1, [TEST_ROWS[1]]), testPage(TEST_HEADER2, 0, [TEST_ROWS[0]])]);
  const row = await remote.chargerTestRow(meta, 1);
  assert.equal(row.algorithm, "pps"); assert.equal(row.index, 1);
  assert.deepEqual(sent, [[0x0B, [2, 1, 4, 3, 2, 1, 8, 7, 6, 5]]]);
  await assert.rejects(() => remote.chargerTestRow(meta, 1), P.FrameError);   // the K2 answered another row
  await assert.rejects(() => remote.chargerTestRow({ schema: 1 }, 0), RangeError);
});

// ---- the dashboard's pages (hash routes in the one file) and the Charger test page (k2/web-ct) ------------------------------
test("dashboard: every page of the mirror has content, the rail lists them, the CSS shows the page in view", () => {
  const html = readFileSync(path.join(here, "../tools/web/k2.html"), "utf8");
  const kit = readFileSync(path.join(here, "../tools/web/k2kit.js"), "utf8");
  const routes = kit.match(/var ROUTES = \[([^\]]*)\]/)[1].match(/"(\w+)"/g).map((s) => s.slice(1, -1));
  assert.ok(routes.includes("home") && routes.includes("terminal") && routes.includes("nw"), "the kit's route list");
  assert.match(html, /ROUTES = \[/, "the kit is embedded");
  const pages = new Set();
  for (const m of html.matchAll(/data-page="([^"]+)"/g)) for (const p of m[1].split(" ")) pages.add(p);
  for (const p of pages) assert.ok(routes.includes(p), p + " is not a route");
  for (const r of routes) if (r !== "menu") assert.ok(pages.has(r), r + " has no page");
  assert.match(html, /<nav id="rail" class="k-rail"/, "the rail");
  assert.match(html, /main > \[data-page\]\.on \{ display: flex; \}/, "CSS shows the page in view");
  assert.match(html, /main\.off > \[data-page\] \{ display: none !important; \}/, "nothing shows while not connected");
  assert.match(html, /main > \.k-body\.on \{ display: grid; \}/, "CSS shows a page body in view");
  const cards = [...html.matchAll(/<section class="card[^"]*" id="([\w-]+)"/g)];
  assert.equal(cards.length, 9);   // c-cabler went with the cable resistance meter (1.4)
  const bodies = [...html.matchAll(/<div class="k-body [^"]*" data-page="(\w+)"/g)].map((m) => m[1]);
  assert.deepEqual(bodies.sort(), ["battery", "cable", "charger", "graph", "history", "home", "k2", "lines", "link", "log", "numbers", "pdlimit", "ripple", "settings", "sink", "terminal", "tools", "twins"]);
});

test("dashboard: the Charger test page starts only from its confirmation, through the K2's own START", () => {
  const html = readFileSync(path.join(here, "../tools/web/k2.html"), "utf8");
  const app = html.slice(html.lastIndexOf("<script>"));
  const open = app.slice(app.indexOf('$("ctr-start").onclick'), app.indexOf('$("ctr-back").onclick'));
  assert.ok(open.includes('ctPhase("confirm")'), "Start... opens the confirmation");
  assert.ok(!/chargerTest(Run|Start)/.test(open), "Start... sends nothing");
  assert.match(app, /\$\("ctr-go"\)\.onclick = function \(\) \{ ctStart\(\); \}/);
  const start = app.slice(app.indexOf("async function ctStart()"), app.indexOf("async function ctCancel()"));
  assert.match(start, /k2\.chargerTestRun\(\{[^}]*confirm: true/);
  assert.equal((app.match(/chargerTestRun\(/g) || []).length, 1, "one START path");
  assert.match(html, /every level it offers/);
  const cancel = app.slice(app.indexOf("async function ctCancel()"), app.indexOf("async function ctSoft("));
  assert.match(cancel, /k2\.chargerTestCancel\(\)/);
});

// ---- power (CMD_POWER 0x37) -----------------------------------------------------------------

// The same 18-byte vector as tests/test_remote_proto.cpp test_power and tests/test_k2_remote_power.py.
test("power: decode the 18-byte payload and build the set request", () => {
  const r = P.decodePower(Uint8Array.from([1, 2, 30, 100, 30, 0x3C, 0x00, 0x2C, 0x01, 4, 0, 0x21, 1, 1, 0x04, 0x03, 0x02, 0x01]));
  assert.deepEqual([r.state, r.force, r.panel], ["dim", "dim", "asleep"]);
  assert.deepEqual([r.brightness_now, r.brightness, r.dim_brightness, r.dim_after_s, r.off_after_s], [30, 100, 30, 60, 300]);
  assert.deepEqual([r.hclk_div, r.hclk_mhz, r.force_div, r.idle_s], [4, 60, 0, 0x01020304]);
  assert.deepEqual(r.blocked_by, ["load", "hold"]);
  assert.equal(r.clock_src, undefined);   // 18 bytes: older firmware
  const c = P.decodePower(Uint8Array.from([1, 2, 30, 100, 30, 0x3C, 0x00, 0x2C, 0x01, 4, 0, 0x21, 1, 1, 0x04, 0x03, 0x02, 0x01, 2, 0x00, 0x30]));
  assert.deepEqual([c.clock_src, c.hext_wait], ["hick", 0x3000]);
  assert.deepEqual(P.powerSetBytes({}), []);
  assert.deepEqual(P.powerSetBytes({ brightness: 70, off_after: 0x0E10, force: "off", hclk: 8 }), [0x39, 70, 0x10, 0x0E, 3, 8]);
  assert.deepEqual(P.powerSetBytes({ brightness: 10, dim_brightness: 20, dim_after: 30, off_after: 600, force: "auto", hclk: "auto", wake: false }),
                   [0x7F, 10, 20, 0x1E, 0x00, 0x58, 0x02, 0, 0, 0]);
});

// ---- memory (CMD_MEMORY 0x36) ---------------------------------------------------------------

// The same 47-byte vector as tests/test_remote_proto.cpp test_memory and tests/test_k2_remote_memory.py.
const MEMORY = [
  0x00, 0x80, 0x01, 0x00, 0x00, 0x10, 0x01, 0x00, 0xC0, 0x2A, 0x00, 0x00, 0x10, 0x2A, 0x00, 0x00,
  0xC0, 0x14, 0x00, 0x00, 0x40, 0x05, 0x00, 0x00, 0x01, 0x02, 0x00, 0x00, 0x92, 0x00, 0x00, 0x00,
  0x02, 0x01, 0x00, 0x00, 0x00, 0x50, 0x0A, 0x00, 0x34, 0x12, 0x0B, 0x00, 0x00, 0x08, 0x03];
const memWith = (low, flags = 3, over = {}) => {
  const p = Uint8Array.from(MEMORY), d = new DataView(p.buffer);
  d.setUint32(16, low, true);
  p[46] = flags;
  for (const [off, v] of Object.entries(over)) d.setUint32(Number(off), v, true);
  return p;
};

test("memory: decode the 47-byte payload", () => {
  const m = P.decodeMemory(Uint8Array.from(MEMORY));
  assert.deepEqual([m.ram_total, m.ram_static, m.psp_size, m.psp_now, m.psp_low], [98304, 0x11000, 10944, 0x2A10, 5312]);
  assert.deepEqual([m.msp_size, m.msp_low, m.fs_blocks, m.fs_used], [1344, 0x201, 146, 0x102]);
  assert.deepEqual([m.image_bytes, m.flash_bytes, m.fs_block_bytes], [0xA5000, 0xB1234, 2048]);
  assert.ok(m.fs_valid && m.ok);
  assert.equal(m.heap, "none");
  assert.equal(m.fs_free, 0, "more used than blocks clamps to zero, never negative");
  assert.equal(m.image_free, 0xB1234 - 0xA5000);
  assert.equal(m.rings, null, "47 bytes: older firmware, no storage state");
});

test("memory: the 52-byte payload carries the card/BB storage state", () => {
  const m = P.decodeMemory(Uint8Array.from([...MEMORY, 0x01, 0x00, 0x50, 0x0E, 0x08]));
  assert.equal(m.rings, "run-not-free");
  assert.equal(m.rings_addr, 0x080E5000);
});

test("memory: the 58-byte payload carries the slowest save", () => {
  const m = P.decodeMemory(Uint8Array.from([...MEMORY, 0x01, 0x00, 0x50, 0x0E, 0x08, 0x2C, 0x01, 0x03, 0x01, 0x00, 0x30]));
  assert.deepEqual(m.slowest_save, { ms: 300, erases: 3, store: "cards", bytes: 12288 });
  assert.equal(P.decodeMemory(Uint8Array.from([...MEMORY, 0, 0, 0, 0, 0])).slowest_save, null, "52 bytes: older firmware");
  assert.equal(P.decodeMemory(Uint8Array.from([...MEMORY, ...new Array(11).fill(0)])).slowest_save, null, "no save yet");
});

// Store ops 5 (scrub) and 6 (check): the same vectors as tests/test_remote_proto.cpp and tests/test_k2_remote_fs.py.
test("fs check / fs scrub: decode", () => {
  assert.equal(P.CMD.STORE, 0x60);
  assert.deepEqual([P.STORE_OP_SCRUB, P.STORE_OP_CHECK], [5, 6]);
  const c = P.decodeFsCheck(Uint8Array.from([1, 1, 40, 0, 105, 0, 3, 30, 0, 0, 1, 2, 12, 0, 0, 1]));
  assert.deepEqual(c, { ok: true, floor_ok: true, used: 40, total: 105,
    card_store: { files: 3, records: 30, bad: 0, blocks: 1 }, cable_store: { files: 2, records: 12, bad: 0, blocks: 1 } });
  const s = P.decodeFsScrub(Uint8Array.from([1, 4, 0, 2, 1, 0, 38, 0, 105, 0]));
  assert.deepEqual(s, { ok: true, erased: 4, merged: 2, dups: 1, tmps: 0, used: 38, total: 105 });
  assert.throws(() => P.decodeFsCheck(Uint8Array.from([1, 1, 40])));
});

test("memory: only the file storage warns, under 20 % and 10 % free; unknown until the firmware has polled", () => {
  // 146 blocks: 30 free is 20.5 % (fine), 29 is 19.9 % (caution), 15 is 10.3 % (caution), 14 is 9.6 % (error)
  const free = (n, low = 7400) => P.decodeMemory(memWith(low, 3, { 32: 146 - n })).level;
  assert.equal(free(30), "ok");
  assert.equal(free(29), "caution");
  assert.equal(free(15), "caution");
  assert.equal(free(14), "error");
  assert.equal(P.decodeMemory(memWith(100, 0)).level, "unknown");
  assert.equal(P.decodeMemory(memWith(7400, 2)).level, "ok", "the volume not walked yet");
  assert.equal(free(106, 10), "ok", "the stack is a plain number however low (user decision 2026-11-14)");
  assert.equal(P.MEM_FS_CAUTION_PCT, 20);
  assert.equal(P.MEM_FS_ERROR_PCT, 10);
});

test("memory: the view has the device's rows, units and footer", () => {
  const v = P.memoryView(P.decodeMemory(memWith(7400, 3, { 32: 40 })));   // fs_used = 40 blocks
  assert.deepEqual(v.rows.map((r) => r.label),
    ["Stack now", "Stack low", "IRQ low", "RAM static", "FS used", "FS free", "Image", "Image free", "Heap"]);
  const val = Object.fromEntries(v.rows.map((r) => [r.label, r.value]));
  assert.equal(val["Stack low"], "7400 B");
  assert.equal(val["Stack now"], "10768 B");
  assert.equal(val["RAM static"], "68.0 of 96.0 KB");
  assert.equal(val["FS used"], "80 KB (40 blk)");
  assert.equal(val["FS free"], "212 KB (106 blk)");
  assert.equal(val["Heap"], "none");
  assert.match(val["Image"], /^\d+\.\d KB$/);
  assert.equal(v.rows[5].level, "ok");
  assert.equal(v.footer, "Stack never below 7400 B");
  assert.equal(v.tone, "info");
  const c = P.memoryView(P.decodeMemory(memWith(7400, 3, { 32: 146 - 20 })));
  assert.equal(c.rows[5].level, "caution");
  assert.equal(c.rows[5].word, "LOW");
  assert.equal(c.tone, "caution");
  assert.equal(c.footer, "Storage low. Delete cards");
  const e = P.memoryView(P.decodeMemory(memWith(7400, 3, { 32: 146 - 5 })));
  assert.equal(e.rows[5].level, "error");
  assert.equal(e.rows[5].word, "FULL");
  assert.equal(e.tone, "error");
  assert.equal(e.footer, "Storage full. Delete cards");
  const s = P.memoryView(P.decodeMemory(memWith(5312, 3, { 32: 40 })));
  assert.equal(s.rows[1].level, undefined, "the stack row never carries a level");
  assert.equal(s.tone, "info");
  assert.equal(s.footer, "Stack never below 5312 B");
  const u = P.memoryView(P.decodeMemory(memWith(5312, 0)));
  assert.equal(u.rows[1].value, "--");
  assert.equal(u.rows[5].level, "ok", "an unmeasured value is never coloured");
  assert.equal(u.tone, "info");
  const nofs = P.memoryView(P.decodeMemory(memWith(7400, 2)));
  assert.equal(nofs.rows[4].value, "--", "littlefs not walked yet");
});

test("memory: a short payload is a FrameError, and the call sends command 0x36", async () => {
  assert.throws(() => P.decodeMemory(Uint8Array.from(MEMORY).slice(0, 46)), P.FrameError);
  const sent = [];
  const remote = new P.K2Remote({ call: async (cmd, payload = []) => { sent.push([cmd, [...payload]]); return { payload: memWith(7400) }; } });
  const m = await remote.memory();
  assert.deepEqual(sent, [[0x36, []]]);
  assert.equal(m.psp_low, 7400);
});

test("memory: the Memory page has a name and the dashboard card is wired", () => {
  assert.equal(P.pageName(P.PAGES.length + P.MENUS.indexOf("memory")), "settings/memory");
  const html = readFileSync(path.join(here, "../tools/web/k2.html"), "utf8");
  assert.match(html, /id="c-memory"/);
  assert.match(html, /K2Kit\.kvTableHtml/);
});


test("settings: read decodes every row, write packs [1, id, value, flags], 0x38", async () => {
  const vals = [9, 0, 1, 1, 2, 0, 2, 1, 3, 4, 0, 1, 9, 80, 60, 300];
  const reply = [vals.length, 5, 1];
  for (const v of vals) reply.push(v & 255, v >> 8);
  const r = P.decodeSettings(Uint8Array.from(reply));
  assert.equal(r.settings.length, 16);
  assert.equal(r.settings[0].text, "HID+WebUSB");
  assert.equal(r.usb_now, "HID");
  assert.equal(r.settings[6].text, "Deep");
  assert.equal(r.settings[8].key, "sweep_resolution");
  assert.equal(r.settings[8].text, "20mV");
  assert.equal(r.settings[13].text, "80%");
  assert.equal(r.settings[15].text, "5 min");
  assert.equal(r.settings[3].key, "screenshot");   // an older firmware (build bit 0) still has the row
  const now = P.decodeSettings(Uint8Array.from([reply[0], 4, ...reply.slice(2)])).settings;
  assert.equal(now.some((s) => s.key === "screenshot"), false, "retired 2026-12-05: the wire id stays, the row is gone");
  assert.equal(now.find((s) => s.key === "smoothing").text, r.settings[4].text);
  assert.equal(r.build.net, false);
  assert.throws(() => P.decodeSettings(Uint8Array.from(reply).slice(0, 10)), P.FrameError);
  // the retired Then PD Spec row (id 16): listed only when an older firmware sets build bit 3
  const r17 = [17, 5, 1]; for (const v of vals.concat([1])) r17.push(v & 255, v >> 8);
  assert.equal(P.decodeSettings(Uint8Array.from(r17)).settings.some((s) => s.key === "spec_after"), false);
  r17[1] = 5 | 8;
  assert.equal(P.decodeSettings(Uint8Array.from(r17)).settings.find((s) => s.key === "spec_after").text, "On");
  assert.deepEqual(P.settingsSetBytes("screen_off", 1800, false), [1, 15, 0x08, 0x07, 0]);
  assert.deepEqual(P.settingsSetBytes("usb_link", 1, true), [1, 0, 1, 0, 1]);
  assert.throws(() => P.settingsSetBytes("brightness", 5), RangeError);
  assert.throws(() => P.settingsSetBytes("nope", 0), RangeError);
  const sent = [];
  const remote = new P.K2Remote({ call: async (cmd, payload = []) => { sent.push([cmd, [...payload]]); return { payload: Uint8Array.from(reply) }; } });
  await remote.settings();
  await remote.settingsSet("test_level", 1);
  assert.deepEqual(sent, [[0x38, []], [0x38, [1, 6, 1, 0, 0]]]);
});

test("settings: link-reset is ACTION 8, confirm byte, result word", async () => {
  const sent = [];
  const remote = new P.K2Remote({ call: async (cmd, payload = []) => { sent.push([cmd, [...payload]]); return { payload: Uint8Array.from([1]) }; } });
  assert.equal(await remote.linkReset(true), "resetting link (Hard Reset)");
  assert.deepEqual(sent, [[6, [8, 1]]]);
  assert.equal(P.ACTIONS["link-reset"], 8);
});

test("epr-read is ACTION 9, no confirm byte, result word", async () => {
  const sent = [];
  const remote = new P.K2Remote({ call: async (cmd, payload = []) => { sent.push([cmd, [...payload]]); return { payload: Uint8Array.from([2]) }; } });
  assert.equal(await remote.eprRead(), "inline");
  assert.deepEqual(sent, [[6, [9]]]);
  assert.equal(P.ACTIONS["epr-read"], 9);
});

test("settings: bootInfo reads the K2B1 text in 48-byte windows", async () => {
  const text = "K2B1 fw=1.4.0-1 g=abc p=7 t=12 vb=5012 c1=0 c2=0 pl=0 m=app k=0 pa=ff rf=0c w=1 pin=0,0,0,0 mk=-";
  const sent = [];
  const remote = new P.K2Remote({ call: async (cmd, payload = []) => {
    sent.push([cmd, [...payload]]);
    const off = payload[1] | (payload[2] << 8), n = Math.min(48, text.length - off);
    return { payload: Uint8Array.from([0, payload[1], payload[2], text.length & 255, text.length >> 8, n, ...Buffer.from(text.slice(off, off + n))]) };
  } });
  const b = await remote.bootInfo();
  assert.equal(b.text, text);
  assert.equal(b.fw, "1.4.0-1");
  assert.equal(b.vbus_mv, 5012);
  assert.equal(b.reset_flags, 12);
  assert.equal(b.warm, true);
  assert.equal(sent.length, 2);
  assert.ok(sent.every(([c]) => c === 0x35));
});

test("twin, PD limit and battery calls: the bytes they send and the replies they read back in parts", async () => {
  const sent = [], hex = (h) => Uint8Array.from(h.match(/../g).map((x) => parseInt(x, 16)));
  const rec = hex("4b3254010501d118e14ea0010203506978656c203900000000000000000000000000000000002c9101002cd102002c21dcc82cb104102cb10400a8b5");
  const crc = (b) => { let c = 0xFFFF; for (const x of b) { c ^= x << 8; for (let k = 0; k < 8; k++) c = c & 0x8000 ? ((c << 1) ^ 0x1021) & 0xFFFF : (c << 1) & 0xFFFF; } return c; };
  const bat = new Uint8Array(250); bat.set([0x42, 0x52, 2, 0x12, 0x82, 1]); bat[6] = 7; bat[14] = 0; bat[15] = 0xFF; bat[16] = 0x81; bat[17] = 2;   // discharge, in_rev flag; ended manual
  new DataView(bat.buffer).setUint32(20, 3600, true); new DataView(bat.buffer).setUint32(24, 5000000, true);
  new DataView(bat.buffer).setUint16(248, crc(bat.subarray(0, 248)), true);
  const link = { call: async (cmd, payload) => {
    const p = Array.from(payload || []); sent.push([cmd, p]);
    if (cmd === P.CMD.TWIN && p[0] === 1) { const part = rec.subarray(p[2] * 48, p[2] * 48 + 48); return { payload: u8(0, p[1], p[2], 2, part.length, ...part) }; }
    if (cmd === P.CMD.TWIN && p[0] === 2) return { payload: u8(8) };
    if (cmd === P.CMD.TWIN && p[0] === 12) return { payload: u8(0, p[1], 0) };   // IMPORT: [err, seq, info]
    if (cmd === P.CMD.TWIN) return { payload: u8(0, p[1] || 0) };
    if (cmd === P.CMD.PD_LIMIT) return { payload: new Uint8Array(48) };
    if (cmd === P.CMD.BATTERY && p[0] === 7) {
      const id = p[1] | p[2] << 8, off = p[3] | p[4] << 8;
      if (id === 9) return { payload: u8(0, 0, 0, 0, 0) };
      const n = Math.min(48, 250 - off); return { payload: u8(off & 255, off >> 8, 250, 0, n, ...bat.subarray(off, off + n)) };
    }
    return { payload: new Uint8Array(40) };
  } };
  const k = new P.K2Remote(link);
  const t = await k.twinGet(5);
  assert.deepEqual(sent.map((s) => s[1]), [[1, 5, 0], [1, 5, 1]], "two GET parts");
  assert.equal(t.name, "Pixel 9"); assert.deepEqual(t.request, { rdo: 0x1004B12C, pdo: 0x0004B12C });
  assert.equal(await k.twinPredict(5), null, "err 8: no charger list");
  sent.length = 0;
  await k.twinRename(5, "Work 1"); await k.twinDelete(5);
  assert.deepEqual(sent.map((s) => s[1]), [[4, 5, 87, 111, 114, 107, 32, 49], [5, 5, 1]]);
  await assert.rejects(k.twinRename(5, "bad/name"), RangeError);
  await assert.rejects(k.twinRename(5, ""), RangeError);
  sent.length = 0;
  const made = new Uint8Array(77).map((_, i) => i);   // twin import: parts of 48 bytes, the slot, the last-part bit
  const imp = await k.twinImport(made, 3);
  assert.deepEqual(sent.map((s) => [s[1].slice(0, 3), s[1].length - 3]), [[[12, 3, 0], 48], [[12, 3, 0x81], 29]]);
  assert.deepEqual(imp, { seq: 3, replaced: false });
  sent.length = 0;
  const cfg = { fixed: { enabled: true, max_mv: 15000, max_ma: 3250 }, pps: { enabled: false, max_mv: 0, max_ma: 0 }, avs: { enabled: true, max_mv: 20000, max_ma: 2000 }, limit_mw: 27000, keep_cut: true };
  await k.pdLimitArm(cfg); await k.pdLimitOff();
  assert.equal(sent[0][0], P.CMD.PD_LIMIT); assert.equal(sent[0][1][0], 3, "op 3: arm per kind");
  assert.deepEqual(P.decodePdLimitConfig(Uint8Array.from(sent[0][1].slice(1))), cfg, "the arm payload is the config the K2 reads back");
  assert.deepEqual(sent[1][1], [2]);
  sent.length = 0;
  const r = await k.batteryRecord(0);
  assert.deepEqual(sent.map((s) => s[1].slice(3)), [[0, 0], [48, 0], [96, 0], [144, 0], [192, 0], [240, 0]], "chunks by offset");
  assert.equal(r.id, 7); assert.equal(r.mode, "round-trip"); assert.equal(r.phases[0].kind, "discharge"); assert.equal(r.phases[0].time_s, 3600);
  assert.equal(await k.batteryRecord(9), null, "no such run");
});

test("twin record version 5: EPR sink PDOs, the AVS preference, the new kinds and the AVS-after-PPS bit (twin_proto.py, library.hpp)", () => {
  const hex = (h) => Uint8Array.from(h.match(/../g).map((x) => parseInt(x, 16)));
  const crc = (b) => { let c = 0xFFFF; for (const x of b) { c ^= x << 8; for (let k = 0; k < 8; k++) c = c & 0x8000 ? ((c << 1) ^ 0x1021) & 0xFFFF : (c << 1) & 0xFFFF; } return c; };
  const fix = (b) => { const o = new Uint8Array(b.length + 2); o.set(b); new DataView(o.buffer).setUint16(b.length, crc(b), true); return o; };
  // the firmware encoder's records (tests/test_twin_lib.cpp): the twin_proto.py vectors
  const epr = hex("4b3254050780ef170160a00112034c6170746f702031343000000000000000000000000000002c91012a2cd10200f441060002f4c108008c96d0d22816");
  const r = P.decodeTwinRecord(epr);
  assert.equal(r.version, 5); assert.equal(r.name, "Laptop 140"); assert.equal(r.pref, "none"); assert.equal(r.learned, "device alone");
  assert.deepEqual(r.epr, [(560 << 10) | 500, (0xD0000000 | (360 << 17) | (150 << 8) | 140) >>> 0]);
  const full = P.decodeTwinRecord(hex("4b32540507f8ef170160a00112034c6170746f702031343000000000000000000000000000002c91012a2cd10200f44106000000103203a9020702f4c108008c96d0d243dd"));
  assert.equal(full.pref, "avs"); assert.equal(full.sink_ext, "a90207"); assert.equal(full.epr.length, 2);
  const avs = P.decodeTwinRecord(hex("4b3254050260000000000000020241767350686f6e65000000000000000000000000000000002c91010ae12003e041fa"));
  assert.deepEqual([avs.pref, avs.epr.length, avs.bytes], ["avs", 0, 48]);
  // damage: the EPR flag in version 4, no words, a word that is no EPR level, both pref bits in version 4
  const body = epr.subarray(0, epr.length - 2);
  const with3 = (i, v) => { const b = Uint8Array.from(body); b[i] = v; return fix(b); };
  assert.throws(() => P.decodeTwinRecord(with3(3, 4)), /invalid/);
  assert.throws(() => P.decodeTwinRecord(with3(50, 0)), /invalid/);
  assert.throws(() => { const b = Uint8Array.from(body); b.set([0x2c, 0x91, 0x01, 0x00], 51); P.decodeTwinRecord(fix(b)); }, /invalid/);
  assert.throws(() => P.decodeTwinRecord(with3(3, 6)), /version 6/);
  const v4 = Uint8Array.from(hex("4b3254010501d118e14ea0010203506978656c203900000000000000000000000000000000002c9101002cd102002c21dcc82cb104102cb10400a8b5").subarray(0, 74)); v4[3] = 4; v4[5] |= 96;
  assert.throws(() => P.decodeTwinRecord(fix(v4)), /invalid/);
  // the predict flag byte: bit 2 is the AVS-after-PPS caution; the kinds are named in twin::Kind order
  const pay = (kind, flags) => Uint8Array.from([0, 3, kind, 1, flags, 5, 0x20, 0x4E, 0xCA, 0x08, 0xA8, 0xAF, 0, 0, 0xA8, 0xAF, 0, 0, 65, 0, 0x88, 0x13, 0x20, 0x4E]);
  const p = P.decodeTwinPredict(pay(4, 4));
  assert.equal(p.kind, "avs"); assert.equal(p.avs_late, true); assert.equal(p.mismatch, false);
  assert.deepEqual(["epr_fixed", "epr_avs"], [P.decodeTwinPredict(pay(5, 0)).kind, P.decodeTwinPredict(pay(6, 0)).kind]);
  assert.equal(P.decodeTwinPredict(pay(2, 3)).avs_late, false);
});

test("twin learn and inline interrogation decoders and calls", async () => {
  const sent = [];
  const iq = new Uint8Array(55);
  iq[2] = 0; iq[3] = 0; iq[4] = 1; iq[5] = 7; iq[6] = 6; iq[7] = 0; iq[8] = 1; iq[9] = 3;
  iq[10] = 0x1F; iq[11] = 0x07; iq[19] = 0xD1; iq[20] = 0x18; iq[21] = 0xE1; iq[22] = 0x4E;
  iq[25] = 3; iq[43] = 0; iq[45] = 2; iq[46] = 1; iq[47] = 0; iq[48] = 0x40; iq[49] = 0x06;
  const link = { call: async (cmd, payload) => {
    const p = Array.from(payload || []); sent.push([cmd, p]);
    if (cmd === P.CMD.TWIN && p[0] === 3) {
      if (p[2] === 1) return { payload: u8(9, 1) };
      return { payload: u8(0, 0, 3, 1, 0, 0xD1, 0x18, 0xE1, 0x4E, 4, 7, 80, 104, 111, 110, 101) };
    }
    if (cmd === P.CMD.TWIN && p[0] === 11 && p[1] === 0) return { payload: iq };
    if (cmd === P.CMD.TWIN && p[0] === 11 && p[1] === 1) return { payload: u8(10, 1, 3) };
    if (cmd === P.CMD.TWIN && p[0] === 11 && p[1] === 2) return { payload: u8(0, 1) };
    return { payload: u8(0) };
  } };
  const k = new P.K2Remote(link);
  const lr = await k.twinLearn("identify", { name: "Phone" });
  assert.deepEqual(sent[0], [P.CMD.TWIN, [3, 0, 0, 80, 104, 111, 110, 101]]);
  assert.deepEqual(lr, { seq: 3, existed: true, unchanged: false, vid: 0x18D1, pid: 0x4EE1, num_pdos: 4, flags: 7, name: "Phone" });
  await assert.rejects(k.twinLearn("identify", { dry: true }), /no identify/);
  const st = await k.twinInlineStatus();
  assert.equal(st.done, true); assert.equal(st.phase, "done"); assert.equal(st.match, "same contract");
  assert.deepEqual(st.learn, { how: "ok", store_err: "ok", seq: 2, existed: true, unchanged: false });
  assert.equal(st.ms, 1600);
  assert.equal(st.dry, false);
  const ist = await k.twinInlineStart({ dry: true, name: "Desk" });
  assert.deepEqual(sent[3], [P.CMD.TWIN, [11, 1, 3, 68, 101, 115, 107]]);
  assert.deepEqual(ist, { started: false, refusal: "no device inline" });
  assert.equal(await k.twinInlineAbort(), true);
  // without the confirm bit the start never starts: the page reads the K2's refusal this way
  await k.twinInlineStart({ confirm: false });
  assert.deepEqual(sent[5], [P.CMD.TWIN, [11, 1, 0]]);
});

test("decodeEprInfo decodes EPR fixed 28V 5A and EPR AVS 15-28V 140W at positions 8+", () => {
  const b = new Uint8Array(4 + 9 * 4);
  const dv = new DataView(b.buffer);
  b[0] = 1; b[1] = 0; b[2] = 2; b[3] = 9;
  dv.setUint32(4 + 7 * 4, (560 << 10) | 500, true);             // pos 8: Fixed 28 V 5 A
  dv.setUint32(4 + 8 * 4, (3 << 30) | (1 << 28) | (280 << 17) | (150 << 8) | 140, true); // pos 9: EPR AVS 15-28 V 140 W
  const r = P.decodeEprInfo(b);
  assert.equal(r.ok, true); assert.equal(r.state, 2);
  assert.equal(r.pdos.length, 2);
  assert.equal(r.pdos[0].pos, 8); assert.equal(r.pdos[0].type, "fixed"); assert.equal(r.pdos[0].max_mv, 28000); assert.equal(r.pdos[0].max_mw, 140000);
  assert.equal(r.pdos[1].pos, 9); assert.equal(r.pdos[1].type, "avs"); assert.equal(r.pdos[1].min_mv, 15000); assert.equal(r.pdos[1].max_mv, 28000); assert.equal(r.pdos[1].max_mw, 140000);
});

// ---- change events (EVENTS 0x10, A8 reports) ---------------------------------------------------
const evt = (seq, mask) => pad64([0xA8, 0x4B, 1, seq, 0, 1, mask]);

// A fake K2 with change events: EVENTS arms / answers its state, PING answers; `push` queues events to send with the next reply
// (before it, so they land while the request is pending, or after it, between two responses).
function eventsK2(o = {}) {
  const dev = { on: false, seq: o.seq ?? 40, before: [], after: [], sent: [], unknown: !!o.unknown, dropOn: false };
  const link = new P.Link({
    kind: o.kind === undefined ? "hid" : o.kind,
    send: async (f) => {
      dev.sent.push(f);
      const cmd = f[2], seq = f[3], out = [...dev.before];
      dev.before = [];
      if (cmd === P.CMD.EVENTS) {
        if (dev.unknown) out.push(rsp(cmd, seq, P.STATUS.UNKNOWN_CMD));
        else {
          if (dev.dropOn) { dev.on = false; dev.dropOn = false; }
          const was = dev.on;
          if (f[5] === 1) dev.on = true; else if (f[5] === 2) dev.on = false;
          out.push(rsp(cmd, seq, 0, [dev.on ? 1 : 0, dev.seq, was ? 1 : 0, 0xFF]));
        }
      } else out.push(rsp(cmd, seq, 0, [1]));
      out.push(...dev.after);
      dev.after = [];
      for (const r of out) setImmediate(() => link.feed(r));
    },
  }, { timeoutMs: 0, streamTimeoutMs: 0 });
  const k = new P.K2Remote(link);
  k.eventsKeepaliveMs = 3600000;   // the test drives the keepalive itself (k._arm)
  return { dev, link, k };
}

test("event reports parse to named bits; old links skip them", async () => {
  assert.equal(P.classify(evt(1, 1)), "event");
  const e = P.parseEvent(evt(7, 0x05));
  assert.deepEqual([e.kind, e.seq, e.mask], [1, 7, 5]);
  assert.deepEqual(e.bits, { cards: true, run: false, pdspec: true, contract: false, settings: false, cables: false, twins: false, resync: false });
  const { link } = rig((f) => [evt(3, 1), rsp(1, f[3], 0, [1])]);   // no onEvent: the call still gets its answer
  assert.equal((await link.call(P.CMD.PING)).seq, 1);
});

test("onChange arms the events and gets a change pushed between and during responses", async () => {
  const { dev, k } = eventsK2();
  const got = [];
  assert.equal(await k.onChange((e) => got.push(e)), true);
  assert.deepEqual([...dev.sent[0].slice(0, 6)], [0xA5, 0x4B, 0x10, 1, 1, 1]);
  dev.before = [evt(41, 0x01)];          // arrives while PING is pending
  dev.after = [evt(42, 0x02 | 0x10)];    // arrives after the PING answer
  await k.link.call(P.CMD.PING);
  await new Promise((r) => setImmediate(r));
  assert.equal(got.length, 2);
  assert.deepEqual([got[0].seq, got[0].lost, got[0].bits.cards, got[0].bits.run], [41, false, true, false]);
  assert.deepEqual([got[1].seq, got[1].lost, got[1].bits.run, got[1].bits.settings, got[1].bits.cards], [42, false, true, true, false]);
  await k.offChange(got.push);           // not a listener: nothing changes
  assert.equal(dev.on, true);
});

test("onChange reports a missed event (seq gap) as lost with every bit set", async () => {
  const { dev, k } = eventsK2({ seq: 255 });
  const got = [];
  await k.onChange((e) => got.push(e));
  dev.after = [evt(0, 1), evt(2, 4)];    // 255 -> 0 wraps, 1 never came
  await k.link.call(P.CMD.PING);
  await new Promise((r) => setImmediate(r));
  assert.deepEqual(got.map((e) => [e.seq, e.lost, e.mask]), [[0, false, 1], [2, true, 0xFF]]);
  assert.equal(got[1].bits.resync, true);
});

test("a keepalive that finds the events off (K2 reboot, timeout) or a newer seq reports lost", async () => {
  const { dev, k } = eventsK2();
  const got = [];
  await k.onChange((e) => got.push(e));
  await k._arm();                        // still on, same seq: nothing
  assert.equal(got.length, 0);
  dev.dropOn = true; dev.seq = 3;        // the K2 rebooted: off, counting from 3
  await k._arm();
  assert.deepEqual(got.map((e) => [e.seq, e.lost]), [[3, true]]);
  dev.seq = 5;                           // a report (4 or 5) went out and never arrived
  await k._arm();
  assert.deepEqual(got.map((e) => [e.seq, e.lost]), [[3, true], [5, true]]);
  dev.after = [evt(6, 8)];
  await k.link.call(P.CMD.PING);
  await new Promise((r) => setImmediate(r));
  assert.deepEqual([got[2].seq, got[2].lost, got[2].bits.contract], [6, false, true]);
});

test("onChange resolves false on firmware without events and on the HTTP bridge; the last offChange turns them off", async () => {
  const old = eventsK2({ unknown: true });
  assert.equal(await old.k.onChange(() => {}), false);
  const http = eventsK2({ kind: null });
  assert.equal(await http.k.onChange(() => {}), false);
  assert.equal(http.dev.sent.length, 0);
  const { dev, k } = eventsK2();
  const a = () => {}, b = () => {};
  await k.onChange(a); await k.onChange(b);
  assert.equal(dev.sent.length, 1);      // armed once
  await k.offChange(a);
  assert.equal(dev.on, true);
  await k.offChange(b);
  assert.equal(dev.on, false);
  assert.equal(dev.sent.at(-1)[5], 2);
});

test("pdspec matrix: an inferred-limit check's cell reads unverified, never fail", () => {
  const settle = P.PDSPEC_CHECKS.find((c) => c.key === "pps_settle"), acc = P.PDSPEC_CHECKS.find((c) => c.key === "pps_accuracy");
  assert.deepEqual([0, 1, 2, 3].map((k) => P.pdSpecMatrixCell(settle, k)), ["na", "unverified", "unverified", "skip"]);
  assert.deepEqual([0, 1, 2, 3].map((k) => P.pdSpecMatrixCell(acc, k)), ["na", "pass", "fail", "skip"]);
});

test("pdspec pass shape: range ends, plateau and K2 max; a step's move in whole mV", () => {
  const r = { key: "eavs_range", lo: 35500, hi: 15000, a: 0x40 | 0x10 | 9, b: 150, worst: 35000 };
  assert.equal(P.pdSpecRangeText(r), "adv 15.0-36.0 V, eff 15.0-35.0 V (plateau), K2 max");
  assert.equal(P.pdSpecRangeText({ ...r, a: 0x10 | 9, worst: 35600 }), "adv 15.0-36.0 V, eff 15.0-35.6 V");
  assert.equal(P.pdSpecValue("mv1", 44), "0.044 V");
});

// result.hpp marginal: an unverified cell on a wire-allowance row reads "marginal", counts as a note and weighs 1 under the share rule
// (tools/pdspec_blob.py reads the same: tests/test_pd_spec.py test_marginal_reads_as_a_note_at_weight_one).
test("pdspec marginal: an unverified allowance row is marginal at weight 1", () => {
  const b = Uint8Array.from(Buffer.from(readFileSync(path.join(here, "fixtures/pdspec/psc3_fh22_140w.hex"), "utf8").trim(), "hex"));
  const k = P.PDSPEC_CHECKS.findIndex((d) => d.key === "pps_ps_rdy"), o = 24 + 20 * k;
  assert.equal(P.PDSPEC_CHECKS[k].weight, 2);
  const before = P.decodePdSpecBlob(b).checks[k];
  assert.equal(before.marginal, undefined);
  assert.equal(before.penalty, P.pdSpecPenalty({ weight: 2 }, before.n, before.fails));
  b[o] = 4;   // Verdict::Unverified
  const c = P.decodePdSpecBlob(b).checks[k];
  assert.deepEqual([c.verdict, c.marginal, c.penalty], ["unverified", true, P.pdSpecPenalty({ weight: 1 }, c.n, c.fails)]);
  assert.equal(c.penalty, before.penalty / 2);   // the row's weight is 2
  assert.deepEqual(Object.keys(P.PDSPEC_MARGINAL).sort(), ["accept_time", "avs_ps_rdy", "eavs_ps_rdy", "pps_ps_rdy", "pps_status_time"]);
});

// ---- USB link (cmd 0x46): summary, detail block and the verdict; the vectors of tests/test_k2_remote.py UsbLinkDetail ----

const usbSummary = () => [4, 0, 2, 2, 0, 0x10, 0x27, 0, 0, ...Array.from("USB 3.2 Gen2 10G (adv)", (c) => c.charCodeAt(0))];
const usbDetail = (seenT, seenD, cable, adv, words) => {
  const p = new Uint8Array(24), v = new DataView(p.buffer);
  p.set([seenT, seenD, cable, adv]);
  words.forEach((w, i) => v.setUint32(4 + 4 * i, w, true));
  return p;
};
const usbLinkFake = (detail) => ({
  async call(cmd, payload = []) {
    assert.equal(cmd, P.CMD.USB_LINK);
    if (payload.length) {
      assert.deepEqual(Array.from(payload), [1]);
      if (!detail) throw new P.RemoteError(2, cmd);   // BadLength: firmware before the detail block
      return { payload: detail };
    }
    return { payload: u8(...usbSummary()) };
  },
});

test("usbLink: a Thunderbolt 3 dock's modes read", async () => {
  const r = await new P.K2Remote(usbLinkFake(usbDetail(5, 5, 1 | 4 << 2, 3, [1, 0x3C46, 0, 0, 0]))).usbLink();
  assert.equal(r.text, "USB 3.2 Gen2 10G (adv)");
  assert.equal(r.mbps, 10000);
  assert.equal(r.partner_tbt, "Thunderbolt 3, mode read");
  assert.equal(r.partner_dp, "DisplayPort source, pins CDEF, mode read");
  assert.equal(r.cable_allows, "Thunderbolt 3 at 40G");
  assert.deepEqual(r.detail.tbt_mode, { raw: "0x00000001", adapter: "legacy", intel_specific: false, vendor_b0: false, vendor_b1: false });
  assert.deepEqual(r.detail.dp_mode, { raw: "0x00003C46", role: "source", pins: "CDEF", receptacle: true, signalling: "HBR3" });
  assert.equal(r.detail.ufp_vdo, null);
});

test("usbLink: outcomes without a mode, class words, older firmware", async () => {
  const link = (d) => new P.K2Remote(usbLinkFake(d)).usbLink();
  for (const [seen, want] of [[1, "Thunderbolt listed"], [2, "Thunderbolt listed, Discover Modes NAK"],
    [3, "Thunderbolt listed, Discover Modes BUSY"], [4, "Thunderbolt listed, no reply to Discover Modes"]]) {
    const r = await link(usbDetail(seen, 0, 0, 1, [0, 0, 0, 0, 0]));
    assert.equal(r.partner_tbt, want);
    assert.equal(r.partner_dp, undefined);
    assert.equal(r.cable_allows, "not read");
  }
  const e = await link(usbDetail(6, 6, 1 | 1 << 2, 3, [0, 0, 0, 0, 0]));
  assert.equal(e.partner_tbt, "Thunderbolt 3, entered on the wire");
  assert.equal(e.cable_allows, "Thunderbolt speed not stated");
  const old = await link(null);
  assert.equal(old.detail, undefined);
  assert.equal(old.text, "USB 3.2 Gen2 10G (adv)");
  const v = await link(usbDetail(5, 0, 1 | 3 << 2 | 2, 1, [0x84010001, 0, 0x02EA0001, 0x6B80000B, 0x45800000]));
  assert.equal(v.detail.tbt_mode.adapter, "TBT3");
  assert.equal(v.detail.cable_tbt_gbps, 20);
  assert.deepEqual(v.detail.ufp_vdo, { raw: "0x6B80000B", device: ["USB2", "billboard", "USB4"], alt_modes: ["TBT3"], speed_code: 3 });
  assert.deepEqual(v.detail.dfp_vdo, { raw: "0x45800000", host: ["USB2", "USB4"] });
});

test("emSave says when the entry took the full read and what was left out", async () => {
  const reply = async (save) => {
    const get = [0, 2, 0, ...Array.from("APPLE 240W".padEnd(24, "\0"), (c) => c.charCodeAt(0)), 0xAC, 0x05, 0x34, 0x12];
    const k = new P.K2Remote({ call: async (cmd, p) => ({ payload: u8(...(p[0] === 2 ? save : get)) }) });
    return k.emSave();
  };
  const now = await reply([0, 2, 0, 0, 1, 3]);
  assert.deepEqual([now.existed, now.updated, now.cut], [false, true, 3]);
  const old = await reply([0, 2, 0, 1]);   // an older firmware: four bytes
  assert.deepEqual([old.existed, old.updated, old.cut], [true, false, 0]);
});
