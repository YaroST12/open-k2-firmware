// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The dashboard kit's interaction logic and renderers (tools/web/k2kit.js): the arm-then-confirm state machine with an
// injected clock, the footer's state priority, the RowList / ActionCell / AlertBand / TopBar strings, the PD set-point
// maths (clamped at the K2's 36 V monitor ceiling) and the fast-charge offer list (QC stays at or below 12 V, VOOC family
// is never offered as a trigger).
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { createRequire } from "node:module";
import { fileURLToPath } from "node:url";
import path from "node:path";

const require = createRequire(import.meta.url);
const root = path.join(path.dirname(fileURLToPath(import.meta.url)), "..");
const K = require(path.join(root, "tools/web/k2kit.js"));
const P = require(path.join(root, "tools/web/k2proto.js"));

// ---- arm then confirm ------------------------------------------------------------------------------------------------------
test("arm: first press arms, second press inside 5 s fires and disarms", () => {
  let r = K.armPress(null, "pd-request", 1000);
  assert.equal(r.fire, false);
  assert.deepEqual(r.st, { id: "pd-request", at: 1000 });
  r = K.armPress(r.st, "pd-request", 5999);
  assert.equal(r.fire, true);
  assert.equal(r.st, null);
});

test("arm: the window is 5000 ms; a press after it only re-arms", () => {
  assert.equal(K.ARM_MS, 5000);
  const a = K.armPress(null, "x", 0).st;
  const late = K.armPress(a, "x", 5001);
  assert.equal(late.fire, false);
  assert.deepEqual(late.st, { id: "x", at: 5001 });
  assert.equal(K.armPress(a, "x", 5000).fire, true, "exactly 5.000 s is still inside");
});

test("arm: pressing another action moves the arm and never fires it", () => {
  const a = K.armPress(null, "pd-request", 0).st;
  const b = K.armPress(a, "fc-go", 100);
  assert.equal(b.fire, false);
  assert.deepEqual(b.st, { id: "fc-go", at: 100 });
});

test("arm: expiry and time left", () => {
  const a = { id: "x", at: 1000 };
  assert.equal(K.armLeftMs(a, 1000), 5000);
  assert.equal(K.armLeftMs(a, 3500), 2500);
  assert.equal(K.armLeftMs(a, 9000), 0);
  assert.equal(K.armLeftMs(null, 0), 0);
  assert.deepEqual(K.armExpire(a, 5999), a);
  assert.equal(K.armExpire(a, 6001), null);
  assert.equal(K.armExpire(null, 0), null);
  assert.equal(K.armCancel(a), null);
});

// ---- footer: error beats armed beats info ---------------------------------------------------------------------------------
test("footer: not connected, error, armed and idle states in priority order", () => {
  assert.deepEqual(K.footerState({ connected: false }), { tone: "caution", text: "Not connected. Connect the K2 first." });
  assert.deepEqual(K.footerState({ connected: true, error: "The firmware refused: busy", armed: "Request PDO 2" }),
    { tone: "error", text: "The firmware refused: busy" });
  assert.deepEqual(K.footerState({ connected: true, armed: "request PDO 2 at 9 V", leftMs: 3200 }),
    { tone: "caution", text: "Armed. Press again within 4 s to request PDO 2 at 9 V." });
  assert.deepEqual(K.footerState({ connected: true, info: "Contract 9 V 3 A" }), { tone: "info", text: "Contract 9 V 3 A" });
  assert.deepEqual(K.footerState({ connected: true }), { tone: "info", text: "Ready." });
  // a disconnect wins over a stale error
  assert.equal(K.footerState({ connected: false, error: "x" }).tone, "caution");
});

// ---- renderers --------------------------------------------------------------------------------------------------------------
test("RowList: square markers, radio selection, a note line only under the focused row", () => {
  const html = K.rowListHtml([
    { id: "p1", label: "1", value: "5 V 3 A", note: "fixed, 15 W" },
    { id: "p2", label: "2", value: "9 V 3 A", note: "fixed, 27 W" },
    { id: "p3", label: "3", value: "48 V 5 A", disabled: true, note: "above the 36 V monitor" }
  ], { selected: "p2", focus: "p2", name: "pdo" });
  assert.match(html, /role="radiogroup"/);
  assert.equal((html.match(/class="k-rl-row/g) || []).length, 3);
  assert.equal((html.match(/k-sel/g) || []).length, 1);
  assert.match(html, /data-id="p2"[^>]*aria-checked="true"/);
  assert.match(html, /data-id="p1"[^>]*aria-checked="false"/);
  assert.match(html, /data-id="p3"[^>]*aria-disabled="true"/);
  assert.equal((html.match(/class="k-rl-note"/g) || []).length, 1);
  assert.match(html, /data-id="p2"[^>]*>.*<span class="k-rl-note">fixed, 27 W<\/span><\/div>/);
  assert.doesNotMatch(html, /fixed, 15 W/);
  assert.match(html, /<i class="k-mk"/);
});

test("RowList escapes labels and values", () => {
  const html = K.rowListHtml([{ id: "a<b", label: "<x>", value: "&" }], {});
  assert.doesNotMatch(html, /<x>/);
  assert.match(html, /&lt;x&gt;/);
  assert.match(html, /&amp;/);
  assert.match(html, /data-id="a&lt;b"/);
});

test("ActionCell: idle, armed with a draining bar, busy and disabled", () => {
  const idle = K.actionCellHtml({ id: "go", label: "REQUEST", state: "idle" });
  assert.match(idle, /<button[^>]*data-act="go"/);
  assert.match(idle, /REQUEST/);
  assert.doesNotMatch(idle, /k-armed/);
  assert.doesNotMatch(idle, /k-drain/);
  const armed = K.actionCellHtml({ id: "go", label: "REQUEST", state: "armed", leftMs: 3000, armedLabel: "CONFIRM" });
  assert.match(armed, /k-armed/);
  assert.match(armed, /CONFIRM/);
  assert.match(armed, /<i class="k-drain" style="width:60%"><\/i>/, "3000 of 5000 ms left is 60 %");
  assert.match(K.actionCellHtml({ id: "go", label: "R", state: "armed" }), /style="width:100%"/);
  assert.match(K.actionCellHtml({ id: "go", label: "R", state: "armed", leftMs: 0 }), /style="width:0%"/);
  assert.match(armed, /aria-pressed="true"/);
  const dis = K.actionCellHtml({ id: "go", label: "REQUEST", state: "disabled", reason: "Not connected" });
  assert.match(dis, /disabled/);
  assert.match(dis, /title="Not connected"/);
  const busy = K.actionCellHtml({ id: "go", label: "REQUEST", state: "busy" });
  assert.match(busy, /disabled/);
  assert.match(busy, /k-busy/);
});

test("AlertBand: error and caution are alerts, info and ok are status", () => {
  assert.match(K.alertBandHtml({ tone: "error", text: "Link lost" }), /role="alert"[^>]*>Link lost</);
  assert.match(K.alertBandHtml({ tone: "caution", text: "x" }), /role="alert"/);
  assert.match(K.alertBandHtml({ tone: "ok", text: "x" }), /role="status"/);
  assert.match(K.alertBandHtml({ tone: "bogus", text: "x" }), /k-foot-info/);
  assert.equal(K.alertBandHtml({ tone: "ok", text: "" }), "");
});

test("strip: values from a state reply, magnitudes and the firmware's flow arrow, n/a without one", () => {
  const f = K.stripFields({ vbus_mv: 20012, current_ma: -4998, power_mw: -99999, direction: "down", energy_mwh: 1284, pd_valid: true, spec_rev: "3.0", active_cc: 1, link: { stale: false, waiting: false } });
  assert.deepEqual([f.v, f.a, f.w, f.flow, f.wh, f.pd, f.state], ["20.01", "4.998", "100.0", "↓", "1284", "PD 3.0 CC1", "live"]);
  assert.doesNotMatch(f.a + f.w, /-/, "no minus sign for direction");
  assert.equal(K.stripFields({ vbus_mv: 5000, current_ma: 0, power_mw: 0, direction: "none", energy_mwh: 0, pd_valid: false, link: { stale: true } }).state, "last");
  assert.equal(K.stripFields({ vbus_mv: 5000, current_ma: 0, power_mw: 0, direction: "none", energy_mwh: 0, pd_valid: false }).flow, "·");
  const off = K.stripFields(null);
  assert.deepEqual([off.off, off.v, off.a, off.w], [true, "n/a", "n/a", "n/a"]);
  const h = K.stripHtml();
  for (const id of ["s-v", "s-a", "s-w", "s-flow", "s-wh", "s-timer", "s-pd", "s-dot", "s-state"]) assert.match(h, new RegExp('id="' + id + '"'), id);
});

test("rail: the K2 ring, the places under Link only inside it, Settings, then the web-only Terminal", () => {
  const h = K.railHtml({ cur: "home" });
  const names = [...h.matchAll(/class="k-nm">([^<]+)</g)].map((m) => m[1]);
  assert.deepEqual(names, ["Home", "Link", "Numbers", "Graph", "K2", "Log", "Tools", "Settings", "Terminal"]);
  assert.doesNotMatch(h, /href="#lines"|href="#ripple"/, "the views show only while their stop is the section");
  const lv = K.railHtml({ cur: "lines" });
  assert.match(lv, /class="k-rw k-ind k-cur" href="#lines" aria-current="page"/);
  assert.match(K.railHtml({ cur: "ripple" }), /href="#ripple"/);
  assert.match(h, /k-ovl">web only</);
  assert.doesNotMatch(h, /href="#battery"/, "Battery lives inside Tools, not on the ring");
  assert.doesNotMatch(h, /#nw:/, "every ring page is on the web");
  assert.doesNotMatch(h, /href="#charger"/, "the places show only while Link is the section");
  assert.match(h, /id="rt-link"/);
  const c = K.railHtml({ cur: "cable" });
  assert.match(c, /href="#charger"/); assert.match(c, /href="#sink"/);
  assert.match(c, /class="k-rw k-ind k-cur" href="#cable" aria-current="page"/);
  assert.equal([...c.matchAll(/aria-current/g)].length, 1);
  const t = K.railHtml({ cur: "test" });
  assert.doesNotMatch(t, /href="#charger"/, "the charger test sits under Tools");
  assert.match(t, /href="#tools"><span class="k-lead"><i class="k-sq k-solid">/);
  assert.equal([...K.railHtml({ cur: "menu", full: true }).matchAll(/class="k-rw k-ind/g)].length, 5, "the phone menu lists every place and the two second views (Lines, Ripple)");
  assert.doesNotMatch(c + h, /data-id/, "navigation rows are not kit radio rows");
});

test("nav rows, section head, not-on-web and not-connected screens", () => {
  const n = K.navRowsHtml([{ href: "#spec", label: "PD Spec", tail: "run" }, { label: "Twins", nw: true }]);
  assert.match(n, /href="#spec"/); assert.match(n, /href="#nw:Twins"/); assert.match(n, /not on web yet/);
  assert.doesNotMatch(n, /data-id/);
  assert.match(K.sectionHeadHtml("Info", "live"), /k-shd/);
  assert.match(K.nwPageHtml("PD <Stress>"), /NOT ON WEB YET[\s\S]*PD &lt;Stress&gt;/);
  const o = K.offScreenHtml({ hid: true, usb: false });
  assert.match(o, /NOT CONNECTED/); assert.match(o, /data-off="connect"/); assert.doesNotMatch(o, /data-off="usb"/);
  assert.match(K.offScreenHtml({ hid: false, usb: true }), /data-off="usb"[\s\S]*not in this browser/);
  assert.match(K.offScreenHtml({ hid: false, usb: true }), /data-off="connect" disabled/);
});

test("number formatting helpers", () => {
  assert.equal(K.fmtV(5000), "5.00");
  assert.equal(K.fmtV(20100), "20.10");
  assert.equal(K.fmtA(3000), "3.00");
  assert.equal(K.fmtA(2250), "2.25");
  assert.equal(K.fmtW(9000, 1500), "13.5");
  assert.equal(K.fmtW(20000, 5000), "100");
});

// ---- PD set point ----------------------------------------------------------------------------------------------------------
test("monitor ceiling is 36 V", () => assert.equal(K.CEILING_MV, 36000));
test("a 48 V unit (INA237) keeps 48 V levels; INA226 stays at 36 V", () => {
  try {
    K.setCeilingMv(48000);
    assert.equal(K.snapMv("avs", 50000, 15000, 48000), 48000);
    assert.equal(K.snapMv("avs", 40000, 15000, 48000), 40000);
    const fixed48 = K.pdoRows([{ type: "fixed", min_mv: 48000, max_mv: 48000, max_ma: 5000 }])[0];
    assert.equal(fixed48.disabled, false);
    const avs = K.pdoRows([{ type: "avs", min_mv: 15000, max_mv: 48000, max_ma: 5000 }])[0];
    assert.equal(avs.top_mv, 48000);
    K.setCeilingMv(36000);
    assert.equal(K.snapMv("avs", 40000, 15000, 48000), 36000);
    assert.equal(K.pdoRows([{ type: "fixed", min_mv: 48000, max_mv: 48000, max_ma: 5000 }])[0].disabled, true);
  } finally { K.setCeilingMv(36000); }
});

test("snapMv: PPS in 20 mV steps, AVS in 100 mV, always inside the PDO range and the ceiling", () => {
  assert.equal(K.snapMv("pps", 9013, 3300, 11000), 9020);
  assert.equal(K.snapMv("pps", 2000, 3300, 11000), 3300);
  assert.equal(K.snapMv("pps", 30000, 3300, 11000), 11000);
  assert.equal(K.snapMv("avs", 15040, 15000, 28000), 15000);
  assert.equal(K.snapMv("avs", 15060, 15000, 28000), 15100);
  assert.equal(K.snapMv("avs", 40000, 15000, 48000), 36000, "above the monitor ceiling is cut");
  assert.equal(K.snapMv("pps", 21000, 3300, 21000), 21000);
});

test("stepMv: one step up or down, coarse with the flag, never past the ends", () => {
  const pps = { type: "pps", min_mv: 3300, max_mv: 11000 };
  assert.equal(K.stepMv(pps, 5000, 1), 5100);
  assert.equal(K.stepMv(pps, 5000, -1), 4900);
  assert.equal(K.stepMv(pps, 5000, 1, true), 6000);
  assert.equal(K.stepMv(pps, 10950, 1), 11000);
  assert.equal(K.stepMv(pps, 11000, 1), 11000);
  assert.equal(K.stepMv(pps, 3300, -1, true), 3300);
  const avs = { type: "avs", min_mv: 15000, max_mv: 48000 };
  assert.equal(K.stepMv(avs, 35900, 1), 36000);
  assert.equal(K.stepMv(avs, 36000, 1), 36000, "stops at the 36 V ceiling");
  assert.equal(K.stepMv(avs, 15000, -1), 15000);
});

test("clampMa: stays in 1..max, 50 mA steps, a zero or bad value becomes the PDO max", () => {
  assert.equal(K.clampMa(2000, 3000), 2000);
  assert.equal(K.clampMa(4000, 3000), 3000);
  assert.equal(K.clampMa(0, 3000), 3000);
  assert.equal(K.clampMa(NaN, 3000), 3000);
  assert.equal(K.clampMa(1013, 3000), 1000);
  assert.equal(K.clampMa(10, 3000), 50);
});

test("pdoRows: kinds, adjustability, and the monitor ceiling", () => {
  const rows = K.pdoRows([
    { type: "fixed", min_mv: 5000, max_mv: 5000, max_ma: 3000, max_mw: 15000 },
    { type: "fixed", min_mv: 20000, max_mv: 20000, max_ma: 5000, max_mw: 100000 },
    { type: "pps", min_mv: 3300, max_mv: 11000, max_ma: 3000, max_mw: 33000 },
    { type: "avs", min_mv: 15000, max_mv: 48000, max_ma: 5000, max_mw: 240000 },
    { type: "fixed", min_mv: 48000, max_mv: 48000, max_ma: 5000, max_mw: 240000 },
    { type: "battery", min_mv: 5000, max_mv: 9000, max_ma: 0, max_mw: 18000 }
  ]);
  assert.deepEqual(rows.map((r) => r.id), ["1", "2", "3", "4", "5", "6"]);
  assert.equal(rows[0].adjustable, false);
  assert.equal(rows[0].value, "5.00 V 3.00 A");
  assert.equal(rows[0].disabled, false);
  assert.equal(rows[2].adjustable, true);
  assert.equal(rows[2].value, "3.30-11.00 V 3.00 A");
  assert.equal(rows[3].adjustable, true);
  assert.equal(rows[3].disabled, false, "an AVS range above 36 V stays selectable, the set point is capped");
  assert.equal(rows[3].top_mv, 36000);
  assert.equal(rows[4].disabled, true);
  assert.match(rows[4].note, /36 V/);
  assert.equal(rows[5].disabled, true, "battery PDOs are not requestable here");
  assert.match(rows[5].note, /battery/);
});

test("pdoRows: a fixed PDO's request is the PDO itself (mv 0 asks for it as advertised)", () => {
  const r = K.pdoRows([{ type: "fixed", min_mv: 9000, max_mv: 9000, max_ma: 3000, max_mw: 27000 }])[0];
  assert.equal(r.request.mv, 0);
  assert.equal(r.request.ma, 3000);
  assert.equal(r.request.confirm, true, "9 V is above 5 V");
  const five = K.pdoRows([{ type: "fixed", min_mv: 5000, max_mv: 5000, max_ma: 3000, max_mw: 15000 }])[0];
  assert.equal(five.request.confirm, false);
});

// ---- fast charge offers ----------------------------------------------------------------------------------------------------
test("fcOffers: QC never above 12 V, VOOC family is not a trigger", () => {
  const offers = K.fcOffers(P.FC_LEVELS, P.FC_PROTOS);
  const by = Object.fromEntries(offers.map((o) => [o.proto, o]));
  assert.deepEqual(by.qc2.mv, [5000, 9000, 12000]);
  assert.deepEqual(by.qc3.mv, [5000, 6000, 9000, 12000]);
  assert.deepEqual(by["qc3+"].mv, [5000, 6000, 9000, 12000]);
  for (const bad of ["vooc", "svooc", "svooc65"]) assert.equal(by[bad], undefined, bad);
  for (const ok of ["afc", "fcp", "scp", "ufcs"]) assert.ok(by[ok], ok);
  assert.ok(offers.every((o) => o.mv.length > 0 && o.def >= 0 && o.def < o.mv.length));
  const qc = offers.filter((o) => /^qc/.test(o.proto));
  assert.ok(qc.every((o) => o.mv.every((v) => v <= 12000)));
  assert.equal(by.qc2.def, 1);
});

test("fcOffers: a default that was cut falls back to the first level", () => {
  const o = K.fcOffers({ qc2: { mv: [20000, 9000], def: 0 } }, ["qc2"]);
  assert.deepEqual(o[0].mv, [9000]);
  assert.equal(o[0].def, 0);
});

test("fcOffers: a protocol whose only levels are cut is dropped", () => {
  assert.deepEqual(K.fcOffers({ qc2: { mv: [20000], def: 0 } }, ["qc2"]), []);
});

test("fcSafe: the fc ops the page may raise are the same list k2proto confirms", () => {
  assert.equal(K.FC_MAX_QC_MV, 12000);
  assert.equal(K.fcNeedsConfirm(5000), false);
  assert.equal(K.fcNeedsConfirm(5001), true);
  assert.equal(K.fcNeedsConfirm(9000), true);
});

test("fcDetected: the D+/D- readout, VOOC family is detect only", () => {
  assert.deepEqual(K.fcDetected("..."), { label: "reading", note: "", detectOnly: false });
  assert.deepEqual(K.fcDetected("NO QUICK"), { label: "NO QUICK", note: "", detectOnly: false });
  const v = K.fcDetected("VOOC WARP");
  assert.equal(v.detectOnly, true);
  assert.match(v.note, /detects VOOC and SuperVOOC only/);
  assert.equal(K.fcDetected("SVOOC").detectOnly, true);
  assert.equal(K.fcDetected("QC3.0").detectOnly, false);
  assert.equal(K.fcDetected(undefined).label, "reading");
});

// ---- the set point stepper and the selection ---------------------------------------------------------------------------------
const PPS_ROW = K.pdoRows([{ type: "pps", min_mv: 3300, max_mv: 11000, max_ma: 3000, max_mw: 33000 }])[0];
const FIX_ROW = K.pdoRows([{ type: "fixed", min_mv: 9000, max_mv: 9000, max_ma: 3000, max_mw: 27000 }])[0];

test("pdStep: a programmable row steps mV by 100 (1000 coarse) and mA by 250, a fixed row only mA", () => {
  assert.deepEqual(K.pdStep(PPS_ROW, { mv: 5000, ma: 3000 }, "mv+"), { mv: 5100, ma: 3000 });
  assert.deepEqual(K.pdStep(PPS_ROW, { mv: 5000, ma: 3000 }, "mv-"), { mv: 4900, ma: 3000 });
  assert.deepEqual(K.pdStep(PPS_ROW, { mv: 5000, ma: 3000 }, "mv++"), { mv: 6000, ma: 3000 });
  assert.deepEqual(K.pdStep(PPS_ROW, { mv: 3300, ma: 3000 }, "mv--"), { mv: 3300, ma: 3000 });
  assert.deepEqual(K.pdStep(PPS_ROW, { mv: 5000, ma: 3000 }, "ma-"), { mv: 5000, ma: 2750 });
  assert.deepEqual(K.pdStep(PPS_ROW, { mv: 5000, ma: 3000 }, "ma+"), { mv: 5000, ma: 3000 }, "never above the PDO's own limit");
  assert.deepEqual(K.pdStep(PPS_ROW, { mv: 5000, ma: 100 }, "ma-"), { mv: 5000, ma: 50 }, "never below 50 mA");
  assert.deepEqual(K.pdStep(FIX_ROW, { mv: 0, ma: 3000 }, "mv+"), { mv: 0, ma: 3000 });
  assert.deepEqual(K.pdStep(FIX_ROW, { mv: 0, ma: 3000 }, "ma-"), { mv: 0, ma: 2750 });
  assert.deepEqual(K.pdStep(PPS_ROW, { mv: 5000, ma: 3000 }, "nope"), { mv: 5000, ma: 3000 });
});

test("pdSelection: the row the contract holds, else the first selectable row, else nothing", () => {
  const rows = K.pdoRows([
    { type: "fixed", min_mv: 5000, max_mv: 5000, max_ma: 3000, max_mw: 15000 },
    { type: "fixed", min_mv: 9000, max_mv: 9000, max_ma: 3000, max_mw: 27000 },
    { type: "fixed", min_mv: 48000, max_mv: 48000, max_ma: 5000, max_mw: 240000 }
  ]);
  assert.equal(K.pdSelection(rows, { held: true, pos: 2 }, null), "2");
  assert.equal(K.pdSelection(rows, { held: false, pos: 2 }, null), "1");
  assert.equal(K.pdSelection(rows, { held: true, pos: 3 }, null), "1", "a disabled row is never selected");
  assert.equal(K.pdSelection(rows, { held: false, pos: 0 }, "2"), "2", "the user's pick wins while it is still selectable");
  assert.equal(K.pdSelection(rows, { held: false, pos: 0 }, "3"), "1");
  assert.equal(K.pdSelection([], { held: false, pos: 0 }, null), null);
  assert.equal(K.pdSelection(rows, null, null), "1");
});

// ---- errors in plain words ---------------------------------------------------------------------------------------------------
test("errorText: every failure the page can meet reads as a sentence, never a status code", () => {
  const re = (st) => new P.RemoteError(st, 0x20, new Uint8Array(0));
  assert.match(K.errorText(new P.RemoteTimeout("x"), "request PDO 2"), /did not answer/i);
  assert.match(K.errorText(new P.BootloaderDetected(), "request PDO 2"), /DFU|bootloader/i);
  assert.match(K.errorText(re(P.STATUS.UNKNOWN_CMD), "request PDO 2"), /does not have|no such/i);
  assert.match(K.errorText(re(P.STATUS.BUSY), "request PDO 2"), /busy/i);
  assert.match(K.errorText(re(P.STATUS.BAD_ARG), "request PDO 2"), /refused/i);
  assert.match(K.errorText(re(P.STATUS.BAD_LENGTH), "request PDO 2"), /does not understand/i);
  assert.match(K.errorText(re(P.STATUS.NEED_CONFIRM), "request PDO 2"), /confirm/i);
  assert.equal(K.errorText(new RangeError("name is 1..24 characters"), "rename"), "name is 1..24 characters");
  assert.match(K.errorText(new Error("boom"), "rename"), /Could not rename: boom/);
  for (const e of [new P.RemoteTimeout("x"), re(P.STATUS.BAD_ARG), re(P.STATUS.BUSY), new Error("boom")])
    assert.doesNotMatch(K.errorText(e, "x"), /status|0x|undefined/i);
});

// ---- the PD contract view ----------------------------------------------------------------------------------------------------
test("contractView: the contract the K2 holds as KvTable rows with a tone footer", () => {
  const held = K.contractView({ state: "ready", result: "ok", held: true, epr: false, pos: 3, mv: 9000, ma: 2000, hard_resets: 0 });
  assert.deepEqual(held.rows.map((r) => r.label), ["State", "PDO", "Requested", "Power", "Hard resets"]);
  assert.equal(held.rows[1].value, "3");
  assert.equal(held.rows[2].value, "9.00 V 2.00 A");
  assert.equal(held.rows[3].value, "18.0 W");
  assert.equal(held.tone, "ok");
  assert.match(held.footer, /9\.00 V/);
  const epr = K.contractView({ state: "ready", result: "ok", held: true, epr: true, pos: 9, mv: 28000, ma: 5000, hard_resets: 0 });
  assert.match(epr.rows[2].value, /EPR/);
  const idle = K.contractView({ state: "idle", result: "none", held: false, epr: false, pos: 0, mv: 0, ma: 0, hard_resets: 0 });
  assert.equal(idle.rows[1].value, "-");
  assert.equal(idle.rows[2].value, "-");
  assert.equal(idle.tone, "info");
  const bad = K.contractView({ state: "failed", result: "rejected", held: false, epr: false, pos: 2, mv: 9000, ma: 3000, hard_resets: 2 });
  assert.equal(bad.tone, "error");
  assert.match(bad.footer, /rejected/);
  assert.equal(bad.rows.at(-1).level, "caution", "a hard reset seen is an exception");
  assert.equal(bad.rows.at(-1).word, "SEEN");
  assert.equal(K.contractView(null).tone, "info");
});

// ---- recent PD messages ------------------------------------------------------------------------------------------------------
test("messageTableHtml: time from the first row, direction, name and the data objects", () => {
  const html = K.messageTableHtml([
    { t_us: 1000000, dir: "rx", name: "Source_Capabilities", objects: [0x0801912C, 0x0002D12C], sop: true, msg_id: 0, header: 0x11A1 },
    { t_us: 1012500, dir: "tx", name: "Request", objects: [0x1004B12C], sop: true, msg_id: 1, header: 0x1082 }
  ]);
  assert.match(html, /class="k-msg"/);
  assert.match(html, />\+0\.000 s</);
  assert.match(html, />\+0\.013 s</);
  assert.match(html, />RX</);
  assert.match(html, />TX</);
  assert.match(html, /Source_Capabilities/);
  assert.match(html, /0801912C 0002D12C/);
  assert.match(html, /1004B12C/);
  assert.equal(K.messageTableHtml([]), '<div class="k-msg-empty">No PD messages yet.</div>');
});

test("messageTableHtml: escapes names, marks the SOP' / SOP'' traffic that is not the source's", () => {
  const html = K.messageTableHtml([{ t_us: 0, dir: "rx", name: "<b>x</b>", objects: [], sop: false, msg_id: 0, header: 0 }]);
  assert.doesNotMatch(html, /<b>x/);
  assert.match(html, /&lt;b&gt;x/);
  assert.match(html, /cable/i, "a non-SOP message is labelled as cable traffic");
});

// ---- action cells from the shared arm state --------------------------------------------------------------------------------
test("actCell: idle, armed with the draining bar, disabled and busy", () => {
  const a = { id: "pd-request", label: "REQUEST", reason: "" };
  assert.doesNotMatch(K.actCell(a, null, 0), /k-armed/);
  const arm = { id: "pd-request", at: 1000 };
  const armed = K.actCell(a, arm, 3500);
  assert.match(armed, /k-armed/);
  assert.match(armed, /CONFIRM/);
  assert.match(armed, /style="width:50%"/, "2.5 s of 5 s left");
  assert.doesNotMatch(K.actCell(a, arm, 7000), /k-armed/, "the window has run out");
  assert.doesNotMatch(K.actCell({ id: "other", label: "OTHER" }, arm, 3500), /k-armed/, "one arm at a time");
  assert.match(K.actCell(a, null, 0, "disabled"), /disabled/);
  assert.match(K.actCell(a, null, 0, "busy"), /k-busy/);
  assert.match(K.actCell(Object.assign({ armedLabel: "SEND NOW" }, a), arm, 1000), /SEND NOW/);
});

test("stepperHtml: one group per value with square buttons, a disabled end stops the press", () => {
  const html = K.stepperHtml([
    { name: "Voltage", value: "9.00 V", dec: [{ dir: "mv--", text: "-1" }, { dir: "mv-", text: "-0.1" }], inc: [{ dir: "mv+", text: "+0.1" }, { dir: "mv++", text: "+1", off: true }] },
    { name: "Current", value: "3.00 A", dec: [{ dir: "ma-", text: "-0.25" }], inc: [{ dir: "ma+", text: "+0.25" }] }
  ]);
  assert.match(html, /9\.00 V/);
  assert.match(html, /data-step="mv--"/);
  assert.match(html, /data-step="ma\+"/);
  assert.match(html, /data-step="mv\+\+"[^>]*disabled/);
  assert.doesNotMatch(html, /data-step="mv-"[^>]*disabled/);
  assert.match(html, /aria-label="Voltage"/);
});

// ---- PD Spec Check start: the family picker and the progress line ----------------------------------------------------------
test("specFamilyMask: one bit per family in the engine's order; none picked is refused by returning 0", () => {
  assert.equal(K.specFamilyMask([true, true, true, true, true, true]), 0x9fff);   // every family, EPR AVS with it
  assert.equal(K.specFamilyMask([true, false, false, false, true, false]), 0x11);
  assert.equal(K.specFamilyMask([false, false, false, false, false, false]), 0);
  assert.equal(K.SPEC_FAMILY_NOTES.length, P.PDSPEC_FAMILIES.length, "one note per family");
});

test("specSeenText / specProgress: the newest saved run's repeat count while the K2 holds no run", () => {
  const base = { card: 7, times: 3, boots: 2, uptime_s: 0, now_boots: 5, now_uptime_s: 0, ago_s: null, boots_ago: 3 };
  assert.equal(K.specSeenText(base), "Saved run (card 7): seen 3 times, last 3 boots ago.");
  assert.equal(K.specSeenText({ ...base, boots_ago: 1 }), "Saved run (card 7): seen 3 times, last 1 boot ago.");
  const at = new Date(2026, 11, 9, 14, 5).getTime();
  assert.equal(K.specSeenText({ ...base, boots_ago: null, ago_s: 200 }, at + 200000), "Saved run (card 7): seen 3 times, last 3 min ago (14:05).");
  assert.equal(K.specSeenText({ ...base, times: 1 }), "Saved run (card 7): seen once.");
  assert.equal(K.specSeenText({ ...base, times: 0 }), null);
  assert.equal(K.specSeenText(null), null);
  const idle = { state: "idle", start: "ok", blob_len: 0 };
  assert.equal(K.specProgress(idle, base).text, "No run in RAM. Saved run (card 7): seen 3 times, last 3 boots ago. READ RESULT shows it.");
  assert.equal(K.specProgress(idle, null).text, "No run yet. Pick the families and start.");
});

test("specProgress: the running line names the family, the item, the elapsed time and the fail count", () => {
  const st = { state: "running", stop: "running", family: "PPS steps", item: 2, items: 5, fails: 1, passes: 3, skips: 0, elapsed_s: 75, start: "ok", release_unconfirmed: false };
  const p = K.specProgress(st);
  assert.match(p.text, /PPS steps/);
  assert.match(p.text, /2 of 5/);
  assert.match(p.text, /1:15/);
  assert.equal(p.tone, "info");
  const refused = K.specProgress({ state: "idle", start: "no PD source" });
  assert.equal(refused.tone, "error");
  assert.match(refused.text, /no PD source/);
  assert.equal(K.specProgress({ state: "idle", start: "ok" }).tone, "info");
  assert.match(K.specProgress({ state: "waiting", start: "ok" }).text, /Waiting for the charger/);
  assert.equal(K.specProgress({ state: "listwarn", start: "ok" }).tone, "caution");
  assert.match(K.specProgress({ state: "listwarn", start: "ok" }).text, /List changed/);
  assert.equal(K.specProgress({ state: "finished", stop: "done", start: "ok", fails: 0, release_unconfirmed: false }).tone, "ok");
  assert.equal(K.specProgress({ state: "finished", stop: "done", start: "ok", fails: 2, release_unconfirmed: false }).tone, "error");
  assert.equal(K.specProgress({ state: "finished", stop: "cancelled", start: "ok", fails: 0, release_unconfirmed: false }).tone, "caution");
  // what became of the run on its card is never silent
  const fin = { state: "finished", stop: "done", start: "ok", fails: 0, release_unconfirmed: false };
  const failed = K.specProgress(Object.assign({}, fin, { save_failed: true, save: "partial" }));
  assert.equal(failed.tone, "caution");
  assert.match(failed.text, /Not saved whole to its card/);
  assert.equal(K.specProgress(Object.assign({}, fin, { fails: 1, save_failed: true })).tone, "error");
  const summary = K.specProgress(Object.assign({}, fin, { save: "summary" }));
  assert.equal(summary.tone, "caution");
  assert.match(summary.text, /Only the summary was saved\. This older firmware/);   // firmware before 2026-12-19 only
  const same = K.specProgress(Object.assign({}, fin, { save: "same", seen: 3 }));
  assert.equal(same.tone, "ok");
  assert.match(same.text, /Same as the saved run \(seen 3 times\)/);
  const keptRun = K.specProgress(Object.assign({}, fin, { save: "kept" }));
  assert.equal(keptRun.tone, "ok");
  assert.match(keptRun.text, /Full run kept\. This partial run is not saved\./);
  assert.equal(K.specProgress(Object.assign({}, fin, { save: "saved" })).text, "Finished. All checks passed.");
  assert.match(K.specProgress(Object.assign({}, fin, { release_unconfirmed: true, save_failed: true })).text, /5 V release.*Not saved whole/);
});

// ---- cables page lists as RowLists -----------------------------------------------------------------------------------------
test("savedRows and cardRows: the id is the number the firmware renames or deletes by", () => {
  const rows = K.savedRows([{ seq: 7, name: "Anker 240W", vid: 0x2b1d, pid: 0x1234 }, { seq: 9, name: "", vid: 1, pid: 2 }]);
  assert.deepEqual(rows.map((r) => r.id), ["7", "9"]);
  assert.equal(rows[0].label, "Anker 240W");
  assert.match(rows[0].value, /2B1D:1234/i);
  assert.equal(rows[1].label, "(unnamed)");
  const cards = K.cardRows([{ no: 3, name: "IQ4", vid: 0x291a, pid: 0x4003, pdos: 6, runs: 2, pass: 40, fail: 1, skip: 3, state: "ok" }]);
  assert.equal(cards[0].id, "3");
  assert.match(cards[0].label, /#3/);
  assert.match(cards[0].label, /IQ4/);
  assert.match(cards[0].value, /40/);
  assert.match(cards[0].note, /6 PDOs/);
  assert.match(cards[0].note, /^#3, /);
  const named = K.cardRows([{ no: 3, name: "", vid: 0x291a, pid: 0x4003, pdp_w: 100, pdos: 6, runs: 2, pass: 1, fail: 0, skip: 0, state: "ok" }], (c) => "T" + c.no);
  assert.equal(named[0].label, "T3");
  assert.deepEqual(K.savedRows([]), []);
});

test("a cable with VID 0 or FFFF shows no ids, never 0000:0000", () => {
  assert.equal(K.realVid(0), false);
  assert.equal(K.realVid(0xffff), false);
  assert.equal(K.realVid(0x2b1d), true);
  const rows = K.savedRows([{ seq: 1, name: "Cheap", vid: 0, pid: 0 }, { seq: 2, name: "", vid: 0xffff, pid: 0xffff }]);
  assert.deepEqual(rows.map((r) => r.value), ["none", "none"]);
});

test("a twin or a report card with a placeholder VID shows no ids", () => {
  for (const vid of [0, 0xffff]) {
    const rows = Object.fromEntries(K.twinDetailRows({ vid, pid: 0x1234, id_hi: 0, pdos: [], learned: "x", pd_rev: 2 }, {}).map((r) => [r.label, r.value]));
    assert.equal(rows["VID:PID"], "none");
    const note = K.cardRows([{ no: 3, name: "IQ4", vid, pid: vid, pdos: 6, runs: 2, pass: 1, fail: 0, skip: 0, state: "ok" }])[0].note;
    assert.equal(note, "#3, 6 PDOs, 2 runs, ok");
  }
});

test("unmatchedView: what the firmware held back, with the counts, or an empty note", () => {
  const empty = K.unmatchedView({ total: 0, held: 0, entries: [] });
  assert.equal(empty.rows.length, 1);
  assert.match(empty.footer, /nothing/i);
  const some = K.unmatchedView({ total: 5, held: 2, entries: [{ sop: "SOP'", header: 0x4a1, words: [0xff008001] }, { sop: "SOP''", header: 0x4a2, words: [] }] });
  assert.equal(some.rows.length, 2);
  assert.match(some.rows[0].value, /FF008001/);
  assert.match(some.rows[0].label, /SOP'/);
  assert.match(some.footer, /2 of 5/);
});

// ---- pages and the fast-charge selection ----------------------------------------------------------------------------------
test("routes: the page list, the old addresses as aliases, the nw argument and the titles", () => {
  assert.deepEqual(K.ROUTES, ["home", "lines", "numbers", "graph", "ripple", "link", "charger", "cable", "sink", "tools", "pdreq", "fc",
                              "spec", "cards", "history", "pdlimit", "twins", "battery", "test", "log", "k2", "settings", "terminal", "menu", "nw"]);
  assert.equal(K.routeFor("#pdreq"), "pdreq");
  assert.equal(K.routeFor("cable"), "cable");
  assert.equal(K.routeFor("#/test"), "test", "the slash form the Charger test opens with");
  for (const [old, now] of [["live", "home"], ["pd", "pdreq"], ["triggers", "pdreq"], ["cables", "cable"], ["device", "k2"], ["term", "terminal"], ["ct", "test"]]) {
    assert.equal(K.routeFor("#" + old), now, old);
    assert.equal(K.routeFor("#/" + old), now, "/" + old);
  }
  assert.equal(K.routeFor("#nope"), "home");
  assert.equal(K.routeFor(""), "home");
  assert.equal(K.routeFor(undefined), "home");
  assert.equal(K.routeFor("#nw:Loop%20probe"), "nw");
  assert.equal(K.routeArg("#nw:Loop%20probe"), "Loop probe");
  assert.equal(K.routeFor("#twins"), "twins");
  assert.equal(K.routeArg("#nw:PD%20Stress"), "PD Stress");
  assert.equal(K.routeArg("#nw"), "");
  assert.equal(K.routeArg("#home:x"), "", "only #nw carries a name");
  assert.equal(K.routeArg("#nw:" + "x".repeat(100)).length, 40);
  for (const r of K.ROUTES) assert.ok(K.pageTitle(r).length > 0, r);
  assert.equal(K.pageTitle("fc"), "FC Trigger");
  assert.equal(K.pageTitle("spec"), "Validate PD Spec");
  assert.equal(K.pageTitle("test"), "Scan protocols");
  assert.deepEqual(K.TEST_NAMES, { chg: "Scan protocols", spec: "Validate PD Spec" });
  assert.equal(K.pageTitle("pdreq"), "PD Trigger");
  assert.equal(K.pageTitle("k2"), "K2");
  assert.equal(K.parentOf("test"), "tools"); assert.equal(K.parentOf("charger"), "link"); assert.equal(K.parentOf("spec"), "tools");
  assert.equal(K.parentOf("home"), ""); assert.equal(K.parentOf("battery"), "tools"); assert.equal(K.parentOf("nw", "PD Stress"), "tools");
  assert.equal(K.parentOf("twins"), "tools"); assert.equal(K.parentOf("pdlimit"), "tools");
  assert.equal(K.sectionOf("test"), "tools"); assert.equal(K.sectionOf("cards"), "tools"); assert.equal(K.sectionOf("battery"), "tools"); assert.equal(K.sectionOf("twins"), "tools");
  for (const r of K.RING) assert.ok(K.ROUTES.includes(r), r);
  // The seven-stop ring (2026-12-05): Lines and Ripple are views under Numbers and Graph; their addresses still open.
  assert.deepEqual(K.RING, ["home", "link", "numbers", "graph", "k2", "log", "tools"]);
  assert.equal(K.routeFor("#lines"), "lines"); assert.equal(K.routeFor("#ripple"), "ripple");
  assert.equal(K.sectionOf("lines"), "numbers"); assert.equal(K.sectionOf("ripple"), "graph");
  assert.equal(K.parentOf("lines"), "numbers"); assert.equal(K.parentOf("ripple"), "graph");
  assert.deepEqual(K.NW_PAGES, ["Loop probe", "PD Stress"], "only the tools a default build leaves out");
});

test("fcSelection: the picked protocol and level, or the first offer at its default", () => {
  const offers = K.fcOffers(
    { qc2: { mv: [5000, 9000, 12000, 20000], def: 1 }, scp: { mv: [4500, 5000], def: 1 }, afc: { mv: [5000, 9000, 12000], def: 1 } },
    ["qc2", "scp", "afc"]);
  assert.deepEqual(K.fcSelection(offers, null), { proto: "qc2", mv: 9000, offer: offers[0] });
  assert.deepEqual(K.fcSelection(offers, { proto: "afc", mv: 12000 }).mv, 12000);
  assert.equal(K.fcSelection(offers, { proto: "afc", mv: 12000 }).proto, "afc");
  // a level the protocol does not offer snaps to its default
  assert.equal(K.fcSelection(offers, { proto: "scp", mv: 9000 }).mv, 5000);
  // an unknown protocol falls back to the first offer
  assert.equal(K.fcSelection(offers, { proto: "zzz", mv: 5000 }).proto, "qc2");
  assert.equal(K.fcSelection([], null), null);
});

test("fcStepLevel: walks the offered levels and stops at both ends", () => {
  const offer = { proto: "qc2", mv: [5000, 9000, 12000], def: 1 };
  assert.equal(K.fcStepLevel(offer, 9000, 1), 12000);
  assert.equal(K.fcStepLevel(offer, 9000, -1), 5000);
  assert.equal(K.fcStepLevel(offer, 12000, 1), 12000);
  assert.equal(K.fcStepLevel(offer, 5000, -1), 5000);
  assert.equal(K.fcStepLevel(offer, 7777, 1), 9000, "an unlisted level steps to the next one above");
  assert.equal(K.fcStepLevel(offer, 7777, -1), 5000);
});

// ---- page bodies and models (the web mirror lab) ------------------------------------------------------------------------
const PD8 = [
  { type: "fixed", min_mv: 5000, max_mv: 5000, max_ma: 3000, max_mw: 15000, raw: (1 << 27) | (1 << 23) | 0x0001912C },
  { type: "fixed", min_mv: 20000, max_mv: 20000, max_ma: 5000, max_mw: 100000, raw: 0 },
  { type: "pps", min_mv: 3300, max_mv: 21000, max_ma: 5000, max_mw: 105000, raw: 0 },
  { type: "avs", min_mv: 15000, max_mv: 28000, max_ma: 5000, max_mw: 140000, raw: 0 },
  { type: "fixed", min_mv: 28000, max_mv: 28000, max_ma: 5000, max_mw: 140000, raw: 0 }
];
test("pdo labels follow the device's compact levels; EPR above 20 V", () => {
  assert.deepEqual(PD8.map(K.pdoLabel), ["Fixed 5V 3A", "Fixed 20V 5A", "PPS 3.3-21V 5A", "EPR AVS 15-28V", "EPR Fixed 28V 5A"]);
  assert.equal(K.pdoLabel({ type: "avs", min_mv: 9000, max_mv: 20000, max_ma: 3000 }), "AVS 9-20V");
  assert.equal(K.lvl(9250), "9.25"); assert.equal(K.lvl(20000), "20");
});
test("offers: watts tail, the contract's PDO is the solid square; summaries from the list", () => {
  const r = K.offerRows(PD8, 2);
  assert.deepEqual(r[1], { label: "20V 5A", kind: "pd", tail: "100W", mark: "solid" });
  assert.deepEqual(r.map((x) => x.kind + " " + x.label), ["pd 5V 3A", "pd 20V 5A", "pps 3.3-21V 5A", "avs 15-28V", "epr 28V 5A"]);
  assert.match(K.itemRowsHtml(r), /<span class="k-nm"><b class="k-kb k-kb-pps">PPS<\/b> 3\.3-21V 5A<\/span>/);
  assert.equal(r[0].mark, "");
  assert.deepEqual(K.offerRows(null, 1), []);
  assert.equal(K.maxOffer(PD8), "EPR Fixed 28V 5A 140W", "140 W both ways: the fixed offer");
  assert.equal(K.maxOffer([]), null);
  assert.equal(K.maxOfferW(PD8), 140);
  // A tie in power: the fixed offer, then the higher voltage (the K2's rule).
  const tie = (type, mv, ma) => ({ type, min_mv: type === "fixed" ? mv : 5000, max_mv: mv, max_ma: ma, max_mw: mv * ma / 1000 });
  assert.match(K.maxOffer([tie("pps", 20000, 3000), tie("fixed", 12000, 5000)]), /^Fixed 12V 5A /);
  assert.match(K.maxOffer([tie("fixed", 15000, 4000), tie("fixed", 20000, 3000)]), / 20V 3A /);
  assert.match(K.maxOfferHtml([tie("fixed", 15000, 4000), tie("fixed", 20000, 3000)]), / 20V 3A /);
  assert.equal(K.capsText(PD8), "5 PDO, PPS, AVS, EPR");
  assert.equal(K.capsText([PD8[0]]), "1 PDO");
  assert.equal(K.capsText([]), null);
});
test("offer-kind badges: the K2's kinds and colours, black text, a dim off look; FC protocols stay text unless asked", () => {
  assert.deepEqual(PD8.map(K.pdoKind), ["pd", "pd", "pps", "avs", "epr"]);
  assert.deepEqual([{ type: "variable", max_mv: 9000 }, { type: "battery", max_mv: 9000 }].map(K.pdoKind), ["", ""]);
  assert.equal(K.pdoKind({ type: "fixed", max_mv: 20000, pos: 8 }), "epr", "a fixed PDO at position 8+ is EPR");
  assert.deepEqual(["Fixed", "EPR fixed", "SPR AVS", "EPR AVS", "PPS"].map((t) => K.pdoKind({ type: t, max_mv: t === "EPR fixed" ? 28000 : 9000 })), ["pd", "epr", "avs", "avs", "pps"]);
  assert.equal(K.kindBadgeHtml("pps"), '<b class="k-kb k-kb-pps">PPS</b>');
  assert.equal(K.kindBadgeHtml("epr", true), '<b class="k-kb k-kb-epr k-kb-off">EPR</b>');
  assert.equal(K.kindBadgeHtml("QC3"), "QC3", "not a PD kind: text");
  assert.equal(K.kindTextHtml("PPS 3.3-21V 5A"), '<span class="k-kt"><b class="k-kb k-kb-pps">PPS</b> 3.3-21V 5A</span>');
  assert.equal(K.kindTextHtml("EPR AVS 15-28V"), '<span class="k-kt"><b class="k-kb k-kb-avs">AVS</b> 15-28V</span>', "an EPR AVS reads AVS, as the K2's Stack");
  assert.equal(K.kindTextHtml("EPR", true), '<span class="k-kt"><b class="k-kb k-kb-epr k-kb-off">EPR</b></span>', "an unavailable kind: the grey badge");
  assert.equal(K.kindTextHtml("PPS/AVS"), '<span class="k-kt"><b class="k-kb k-kb-pps">PPS</b>/<b class="k-kb k-kb-avs">AVS</b></span>');
  assert.deepEqual(["QC3 3.6-12V", "PDO 3", "PD3.x", "AFC 9V"].map((s) => K.kindTextHtml(s)), ["QC3 3.6-12V", "PDO 3", "PD3.x", "AFC 9V"]);
  assert.equal(K.maxOfferHtml(PD8), '<b class="k-kb k-kb-epr">EPR</b> 28V 5A 140W');
  assert.equal(K.capsHtml(PD8), '5 PDO <b class="k-kb k-kb-pps">PPS</b> <b class="k-kb k-kb-avs">AVS</b> <b class="k-kb k-kb-epr">EPR</b>');
  assert.equal(K.offerRows([{ type: "avs", min_mv: 15000, max_mv: 28000, max_mw: 140000 }])[0].kind, "avs", "an EPR AVS row reads AVS, as the K2's Stack");
  const css = readFileSync(new URL("../tools/web/k2kit.css", import.meta.url), "utf8");
  for (const [k, c] of [["pd", "#d9c800"], ["pps", "#19c7d6"], ["avs", "#b47cff"], ["epr", "#ff6f8f"]]) assert.match(css, new RegExp("--k-kind-" + k + ": " + c + ";"));
  assert.match(css, /--k-kind-ink: #000000;/);
});
test("FC badge: one blue for the non-PD fast-charge protocols, word inside, only where asked (fc)", () => {
  assert.equal(K.fcBadgeHtml("QC3.0"), '<b class="k-kb k-kb-fc">QC3</b>');
  assert.equal(K.fcBadgeHtml("Xiaomi"), '<b class="k-kb k-kb-fc">MI</b>', "the Xiaomi vendor reads MI");
  assert.equal(K.kindTextHtml("PD3.0  QC3 5V  UFCS 15W", false, true),
    '<span class="k-kt">PD3.0  <b class="k-kb k-kb-fc">QC3</b> 5V  <b class="k-kb k-kb-fc">UFCS</b> 15W</span>', "a revision stays text");
  assert.equal(K.kindTextHtml("PPS 21V 3A  Mi 55W  QC3+ 12V", false, true),
    '<span class="k-kt"><b class="k-kb k-kb-pps">PPS</b> 21V 3A  <b class="k-kb k-kb-fc">MI</b> 55W  <b class="k-kb k-kb-fc">QC3+</b> 12V</span>');
  assert.equal(K.kindTextHtml("QC3 12V"), "QC3 12V", "without fc an FC word stays text");
  assert.equal(K.fcTextHtml("AFC FCP"), '<span class="k-kt"><b class="k-kb k-kb-fc">AFC</b> <b class="k-kb k-kb-fc">FCP</b></span>');
  assert.equal(K.fcTextHtml("QC2.0 9V"), '<span class="k-kt"><b class="k-kb k-kb-fc">QC2</b> 9V</span>');
  assert.deepEqual(["PD", "PD PE", "DCP 5V", "APPLE 2.4A", "NO QUICK", "Minimum"].map((s) => K.fcTextHtml(s)), ["PD", "PD PE", "DCP 5V", "APPLE 2.4A", "NO QUICK", "Minimum"],
    "PD, BC and Apple dividers stay text");
  assert.match(K.resultGridHtml([{ label: "Xiaomi", fc: "MI", cells: [] }]), /class="k-rg-label"><b class="k-kb k-kb-fc">MI<\/b><\/div>/);
  assert.match(K.sectionHeadHtml("Lines", { html: K.fcTextHtml("QC3.0") }), /class="k-shd-r"><span class="k-kt"><b class="k-kb k-kb-fc">QC3<\/b><\/span>/);
  const css = readFileSync(new URL("../tools/web/k2kit.css", import.meta.url), "utf8");
  assert.match(css, /--k-kind-fc: #5b8cff;/); assert.match(css, /\.k-kb-fc \{ background: var\(--k-kind-fc\); \}/);
});
test("twins grid: plain labels outside the Sink panel", () => {
  const p = [0x0001912C, 0xC0DC213C];
  assert.equal(K.twinGridLines(p)[0].kind, "pd");
  assert.deepEqual(K.twinGridLines(p, { plain: true }).map((l) => [l.label, l.kind]), [["PD", ""], ["PPS", ""]]);
});
test("a section head takes kit markup: a kind badge", () => {
  assert.match(K.sectionHeadHtml({ html: K.kindBadgeHtml("pd") + " steps" }, "1 pass"), /<span><b class="k-kb k-kb-pd">PD<\/b> steps<\/span>/);
  assert.match(K.sectionHeadHtml("<x>", ""), /&lt;x&gt;/, "text stays escaped");
});
test("fixed PDO 1 bits: unconstrained (B27) and EPR capable (B23)", () => {
  assert.equal(K.pdo1Bit(PD8, 27), true);
  assert.equal(K.pdo1Bit([PD8[1]], 27), false);
  assert.equal(K.pdo1Bit([PD8[2]], 27), null, "PDO 1 must be fixed");
  assert.equal(K.pdo1Bit([], 27), null);
  assert.equal(K.eprText(PD8), "yes 140W");
  assert.equal(K.eprText([PD8[0]]), "capable");
  assert.equal(K.eprText([PD8[0]], { pdp_w: 100, epr_pdp_w: 140 }), "yes 140W");
  assert.equal(K.heroOfferW([PD8[0]], { pdp_w: 100, epr_pdp_w: 140 }), 15);   // the top mode, never the PDP
  assert.equal(K.heroOfferW([PD8[0]], null), 15);
  assert.equal(K.eprText([PD8[1]]), "no");
  assert.equal(K.eprText([]), null);
  const pps21 = { type: "pps", min_mv: 5000, max_mv: 21000, max_ma: 3000, max_mw: 63000 };
  // The Link rule, the K2's (rdintent::link_cable): "held" tags CABLE 3A and offers the action, "ask" offers it alone.
  const fx = (mv, ma, raw) => ({ type: "fixed", raw: raw !== undefined ? raw : (mv / 50) << 10 | ma / 10, min_mv: mv, max_mv: mv, max_ma: ma, max_mw: mv * ma / 1000 });
  const bare = [fx(5000, 3000, ((100 << 10) | 300 | (1 << 23)) >>> 0), fx(20000, 3000), pps21];
  const ugreen = [fx(5000, 3000), fx(20000, 3000), pps21];   // fixed 60 W, PPS 63 W
  assert.equal(K.linkCable(bare, null), "held", "the EPR bit with nothing above 3 A");
  assert.equal(K.linkCable(ugreen, { pdp_w: 65 }), "held", "65 W over the 60 W fixed top (the Neo, the UGREEN 65W)");
  assert.equal(K.linkCable(ugreen, { pdp_w: 61 }), "held", "against the fixed offer, not the 63 W PPS");
  assert.equal(K.linkCable(ugreen, { pdp_w: 60 }), "ask", "a true 60 W charger: no certain claim");
  assert.equal(K.linkCable(ugreen, null), "ask", "no rating read: the shape alone");
  assert.equal(K.linkCable([fx(5000, 3000), fx(20000, 1500)], { pdp_w: 30 }), "free", "a 30 W charger");
  assert.equal(K.linkCable([fx(5000, 3000), fx(15000, 3000)], { pdp_w: 45 }), "free");
  assert.equal(K.linkCable([fx(5000, 3000), fx(15000, 3000)], { pdp_w: 65 }), "ask", "a claim above the list, not the 20 V shape");
  assert.equal(K.linkCable([bare[0], fx(20000, 5000)], { pdp_w: 100, epr_pdp_w: 140 }), "free", "a 5 A offer: nothing held");
  // HW 2026-12-03 (1.3.0-813, Baseus 140W bare plug): `pdos --json` is the SPR list only (the EPR list with 28V 5A is S.eprPdos).
  const hw = [[176263468, 5000, 5000, 3000, "fixed"], [184620, 9000, 9000, 3000, "fixed"], [307500, 15000, 15000, 3000, "fixed"],
    [410100 - 0x1F4 + 0x12C, 20000, 20000, 3000, "fixed"], [3369874020 - 0x64 + 0x3C, 5000, 11000, 3000, "pps"],
    [3382981220 - 0x64 + 0x3C, 5000, 21000, 3000, "pps"]].map(([raw, lo, hi, ma, type]) => ({ type, raw, min_mv: lo, max_mv: hi, max_ma: ma, max_mw: hi * ma / 1000 }));
  assert.equal(K.linkCable(hw, { pdp_w: 100, pdp_src: "sce", epr_pdp_w: 140 }), "held", "the 813 bare-plug list");
  assert.equal(K.maxOfferW(hw), 63, "its hero: the 21V 3A PPS");
  assert.equal(K.linkCable([], { pdp_w: 140 }), "free");
  assert.equal(K.isEprPdo(pps21), false);
  assert.equal(K.isEprPdo(PD8[4]), true);
  assert.equal(K.capsText([PD8[0], pps21]), "2 PDO, PPS");
  assert.equal(K.eprText([PD8[0], pps21]), "capable");
});
test("contract: the held request, else the one seen inline, else none", () => {
  assert.equal(K.contractOf(null), null);
  assert.equal(K.contractOf({ held: false, mv: 0, observed: false }), null);
  assert.deepEqual(K.contractOf({ held: true, mv: 20000, ma: 5000, pos: 2, observed: false }), { mv: 20000, ma: 5000, mw: 100000, pos: 2, inline: false, text: "20V 5A" });
  const c = K.contractOf({ held: false, mv: 0, observed: true, obs_mv: 9000, obs_ma: 3000, obs_pos: 2 });
  assert.equal(c.text, "9V 3A"); assert.equal(c.inline, true); assert.equal(c.pos, 2);
  // released at 5 V: the K2 only drops the hold, the contract stands (read from a K2: state ready, held false, 5000 / 1000, pos 1)
  assert.deepEqual(K.contractOf({ state: "ready", held: false, mv: 5000, ma: 1000, pos: 1, observed: false }), { mv: 5000, ma: 1000, mw: 5000, pos: 1, inline: false, text: "5V 1A" });
  assert.equal(K.contractOf({ state: "idle", held: false, mv: 5000, ma: 1000, pos: 0, observed: false }), null, "idle: the last request is not a contract");
});
test("contract fill: 125 % track, caution from 90 %, error over 100 %, nothing without a contract", () => {
  const c = K.contractOf({ held: true, mv: 20000, ma: 5000, pos: 2 });
  const f = K.contractFill(62000, c);
  assert.equal(f.pct, 62); assert.equal(f.tick, 80); assert.equal(f.tone, ""); assert.ok(Math.abs(f.fill - 49.6) < 1e-9);
  assert.match(f.text, /^62% of the 20V 5A contract\. Tick = contract power$/);
  assert.equal(K.contractFill(-90000, c).tone, "caution", "a magnitude: direction never matters");
  const o = K.contractFill(130000, c);
  assert.equal(o.tone, "error"); assert.equal(o.fill, 100); assert.match(o.text, /over it/);
  assert.equal(K.contractFill(1000, null), null);
  assert.equal(K.contractFill(1000, { mw: 0, ma: 0 }), null);
});
test("load resistance: open under 20 mA, ohms from V and A", () => {
  assert.equal(K.loadText(20000, 5000), "4.00 ohm");
  assert.equal(K.loadText(20000, -5000), "4.00 ohm");
  assert.equal(K.loadText(5000, 10), "open");
  assert.equal(K.loadText(0, 0), "open");
  assert.equal(K.loadText(20000, 100), "200 ohm");
});
test("session stats: peak, mean, lowest VBUS while up; none before a sample", () => {
  assert.match(K.sessionRows(K.sessionNew()).map((r) => r.html).join(""), /none/);
  const s = K.sessionNew();
  [{ power_mw: 100000, vbus_mv: 20010 }, { power_mw: -50000, vbus_mv: 19970 }, { power_mw: 0, vbus_mv: 0 }].forEach((st) => K.sessionAdd(s, st));
  assert.equal(s.peak_mw, 100000); assert.equal(s.min_mv, 19970, "0 V is no VBUS, not a minimum");
  const h = K.sessionRows(s).map((r) => r.html);
  assert.match(h[0], /100\.0/); assert.match(h[1], /19\.97/); assert.match(h[2], /50\.0/);
});
test("trend: range from zero for A/W, a minimum span, the polyline and the contract line", () => {
  assert.deepEqual(K.trendRange([], 5, true).map((x) => +x.toFixed(2)), [0, 5.4]);
  const r = K.trendRange([20, 20.02], 1, false);
  assert.ok(r[0] < 19.6 && r[1] > 20.4);
  const svg = K.trendSvg([{ t: 0, y: 1 }, { t: 50, y: 3 }, { t: 100, y: 2 }], { t0: 0, t1: 100, lo: 0, hi: 4, kind: "w", level: 3.5, h: 100 });
  assert.match(svg, /<polyline points="0\.0,[\d.]+ 300\.0,[\d.]+ 600\.0,/);
  assert.match(svg, /var\(--k-watt-t\)/); assert.match(svg, /stroke-dasharray/);
  assert.doesNotMatch(K.trendSvg([{ t: 0, y: 1 }], { t0: 0, t1: 10, lo: 0, hi: 2, kind: "v" }), /polyline/, "one sample draws no line");
  assert.doesNotMatch(K.trendSvg([], { t0: 0, t1: 10, lo: 0, hi: 2, kind: "v", level: 9 }), /<line/, "a level off the scale is not drawn");
  const scaled = K.trendSvg([{ t: 0, y: 5 }, { t: 100, y: 9 }], { t0: 0, t1: 100, lo: 4, hi: 10, kind: "v", scale: { unit: "V", dec: 1, winMin: 5 } });
  assert.match(scaled, /k-tscale-y/); assert.match(scaled, /10\.0V/); assert.match(scaled, /4\.0V/);
  assert.match(scaled, /k-tscale-x/); assert.match(scaled, /-5m/); assert.match(scaled, /now/);
});
test("item rows: links, focusable rows, square marks, the focused row's note, not on web", () => {
  const h = K.itemRowsHtml([{ label: "PD Spec", href: "#spec", chev: true, focus: true, note: "charger vs the PD spec", id: "spec" },
                            { label: "Twins", nw: true }, { label: "Light", mark: "hollow", id: "light" }, { label: "A<b>", mark: "solid", tail: "5" }]);
  assert.match(h, /<a class="k-rw k-it k-cur" href="#spec" data-item="spec">.*<span class="k-it-note">charger vs the PD spec<\/span><\/a>/);
  assert.match(h, /not on web yet/);
  assert.match(h, /<div class="k-rw k-it" data-item="light" tabindex="0">/);
  assert.match(h, /A&lt;b&gt;/); assert.match(h, /k-sq k-solid/);
  assert.doesNotMatch(K.itemRowsHtml([{ label: "x", note: "n" }]), /k-it-note/, "only the focused row opens");
});
test("body parts: cells, picker, bar, tally, slice, id block, section", () => {
  assert.match(K.cellsHtml([{ tag: "D+", value: "0.61V", k: "v" }, { tag: "E", html: K.unitHtml("wh", "12", "mWh") }]), /--k-n:2.*k-cell-v k-u-v">0\.61V.*k-u-wh">12/);
  const s = K.segHtml("home", [{ id: "1", label: "1 min" }, { id: "5", label: "5 min" }], "5");
  assert.match(s, /data-seg="home:5" aria-pressed="true"/); assert.match(s, /data-seg="home:1" aria-pressed="false"/);
  assert.match(K.barRowHtml({ label: "RAM", right: "68 of 96 KB", pct: 140, tone: "error" }), /k-pbr k-error.*width:100%/);
  const t = K.tallyHtml([{ tone: "pass", n: 27, word: "pass" }, { tone: "fail", n: 0, word: "fail" }, { tone: "fail", n: 3, word: "fail" }]);
  assert.match(t, /k-cnt-pass"><b>27/); assert.match(t, /k-cnt-plain"><b>0/); assert.match(t, /k-cnt-fail"><b>3/);
  assert.match(K.sliceHtml({ href: "#cable", name: "CABLE", id: "no e-marker", value: null, none: "not read" }), /href="#cable".*k-dim">not read/);
  assert.match(K.sliceHtml({ href: "#charger", name: "CHARGER", id: "x", value: "100", k: "w", unit: "W max", chips: [{ text: "EPR" }, { text: "LIM", tone: "caution" }] }),
    /k-u-w">100.*W max.*k-chip">EPR.*k-chip k-cau">LIM/);
  assert.match(K.idBlockHtml("WITRN K2", "1.4.0"), /k-id1">WITRN K2.*k-id2">1\.4\.0/);
  assert.match(K.secHtml("Offers", "8 PDOs", "<i></i>"), /^<section class="k-sec"><div class="k-shd"><span>Offers<\/span><span class="k-shd-r">8 PDOs/);
  assert.match(K.kvHtml([{ label: "Contract", html: K.unitHtml("v", "20.00", "V") }, { label: "Max", value: "a<b" }]), /k-u-v">20\.00.*a&lt;b/);
});

// ---- the embed in k2.html stays in sync ------------------------------------------------------------------------------------
test("k2.html embeds the current k2kit.js and k2kit.css", () => {
  const html = readFileSync(path.join(root, "tools/web/k2.html"), "utf8");
  for (const [tag, id, file] of [["script", "k2kit", "k2kit.js"], ["style", "k2kit", "k2kit.css"]]) {
    const m = new RegExp("<" + tag + ' id="' + id + '">\\n?([\\s\\S]*?)</' + tag + ">").exec(html);
    assert.ok(m, id);
    assert.equal(m[1].replace(/\n$/, ""), readFileSync(path.join(root, "tools/web", file), "utf8").replace(/\n$/, ""), id);
  }
});

test("verdictBandHtml: a fail has the triangle and the word; a pass has the word only", () => {
  const f = K.verdictBandHtml("fail", "FAIL", "PD Spec 27 / 3 / 10");
  assert.match(f, /k-vb-fail/); assert.match(f, /k-tri/); assert.match(f, /<b>FAIL<\/b><span>PD Spec 27 \/ 3 \/ 10<\/span>/);
  const p = K.verdictBandHtml("pass", "PASS", "x");
  assert.match(p, /k-vb-pass/); assert.ok(!/k-tri/.test(p));
});

test("twins: the K2's Details rows and grid, plus Position, SVID numbers and Modes (src/ui/twin_rows.cpp, tests/test_twin_rows.cpp)", () => {
  const fix = (mv, ma) => ((mv / 50) << 10) | (ma / 10);
  const kPps = ((3 << 30) | (110 << 17) | (33 << 8) | 100) >>> 0, kVar = ((2 << 30) | (400 << 20) | (100 << 10) | 320) >>> 0;
  const kVarOdd = ((2 << 30) | (430 << 20) | (95 << 10) | 325) >>> 0, kBat = ((1 << 30) | (400 << 20) | (100 << 10) | 240) >>> 0;
  const g = (p) => K.twinGridLines(p).map((l) => (l.label || "") + "|" + l.cells.map((c) => c.label + "/" + c.current).join(" ")).join("^");
  assert.equal(g([fix(5000, 3000), fix(9000, 3000), fix(12000, 3000), fix(15000, 3000), fix(20000, 5000), fix(28000, 5000), fix(36000, 5000)]),
    "PD|5V/3A 9V/3A 12V/3A 15V/3A 20V/5A^|28V/5A 36V/5A");
  assert.equal(g([fix(5000, 3000), kPps, kVar, kVarOdd, kBat]), "PD|5V/3A^PPS|3.3-11V/5A^Var|5-20V/3.2A 4.75-21.5V/3.25A^Bat|5-20V/60W");
  const t = { learned: "inline sniff", revision: 0x31100000, pd_rev: 2, vid: 0x18D1, pid: 0x4EE7, id_hi: 0x1A0, pdos: [fix(5000, 3000)],
              request: { rdo: ((2 << 28) | (300 << 10) | 325) >>> 0, pdo: fix(9000, 3000) },
              declared: { svids: [0xFF01, 0x8087, 0x1234], modes: [{ svid: 0xFF01, vdo: 0xC45 }] } };
  const rows = Object.fromEntries(K.twinDetailRows(t, { 0x18D1: "GOOGLE" }).map((r) => [r.label, r.value]));
  assert.deepEqual(rows, { Learned: "inline sniff", PD: "rev 3.1 v1.0", "VID:PID": "18D1:4EE7", Vendor: "GOOGLE", UFP: "peripheral", Position: "2, Fixed",
    Asked: "9V 3A", Max: "3.25A", Against: "9V 3A", SVIDs: "DISPLAYPORT INTEL/TB +1", "SVID ids": "FF01 8087 1234", Mode: "FF01 00000C45" });
  const e = { learned: "not recorded", revision: null, pd_rev: 0, vid: 0, pid: 0, id_hi: 0, pdos: [], request: null, declared: null };
  assert.deepEqual(K.twinDetailRows(e).map((r) => r.label + "=" + r.value), ["Learned=not recorded", "PD=not read", "VID:PID=not asked", "Sink caps=not asked"]);
  assert.equal(K.twinDetailRows({ ...e, pdos: [fix(5000, 3000) | 1 << 28] }).at(-1).value, "more than 5V");
  // the list note: the K2's entry_note words
  assert.equal(K.twinNote({ kind: "fixed", limiter: "cable", mw: 36000, want_mw: 55000 }), "gets 36 of 55W, cable");
  assert.equal(K.twinNote({ kind: "fixed", limiter: "device", mw: 36000, want_mw: 36000, observed: true }), "asked 36W, device max");
  assert.equal(K.twinNote({ kind: "pps", limiter: "none", mw: 27000, want_mw: 27000 }), "PPS up to 27W, full");
  assert.equal(K.twinNote({ kind: "five_v", limiter: "charger" }), "5V only, charger");
  // AVS and EPR kinds (present.hpp prog_word, ui_twin.cpp entry_note): "up to" for a range, the limiter dropped past 29 characters
  assert.equal(K.twinNote({ kind: "avs", limiter: "none", mw: 45000, want_mw: 45000 }), "AVS up to 45W, full");
  assert.equal(K.twinNote({ kind: "epr_avs", limiter: "charger", mw: 100000, want_mw: 140000 }), "EPR AVS up to 100 of 140W");
  assert.equal(K.twinNote({ kind: "epr_avs", limiter: "device", mw: 140000, want_mw: 140000 }), "EPR AVS up to 140W");
  assert.equal(K.twinNote({ kind: "epr_fixed", limiter: "none", mw: 140000, want_mw: 140000 }), "gets 140W, full");
  assert.equal(K.twinNote({ kind: "avs", limiter: "none", mw: 30000, want_mw: 30000, observed: true }), "asked 30W, full");
  assert.equal(K.TWIN_AVS_LATE, "AVS listed after PPS: the device may not use it");
  // the EPR line of the grid: fixed "28V" over "5A", EPR AVS "15-36V" over "140W"
  const eprAvs = (0xD0000000 | (360 << 17) | (150 << 8) | 140) >>> 0;
  assert.equal(K.twinGridLines([fix(5000, 3000)], { epr: [(560 << 10) | 500, eprAvs] }).map((l) => (l.label || "") + "|" + l.cells.map((c) => c.label + "/" + c.current).join(" ")).join("^"),
    "PD|5V/3A^EPR|28V/5A 15-36V/140W");
  assert.equal(K.twinGridLines([], { epr: [(560 << 10) | 500] })[0].section, false);
  assert.equal(K.twinNote({ kind: "none" }), "no contract, charger");
  assert.equal(K.twinNote(null), "no charger to predict from");
});

test("offerGridLines: the K2's PD / EPR / PPS / AVS groups by position, a dim none per empty group, the contract marked live", () => {
  const pdos = [
    { type: "fixed", min_mv: 5000, max_mv: 5000, max_ma: 3000, max_mw: 15000 },
    { type: "fixed", min_mv: 9000, max_mv: 9000, max_ma: 3000, max_mw: 27000 },
    { type: "pps", min_mv: 3300, max_mv: 11000, max_ma: 5000, max_mw: 55000 }
  ];
  const lines = K.offerGridLines(pdos, 2);
  assert.deepEqual(lines.map((l) => l.label), ["PD", "EPR", "PPS", "AVS"]);
  assert.deepEqual(lines.map((l) => l.kind + (l.kindOff ? " off" : "")), ["pd", "epr off", "pps", "avs off"], "the group labels are badges, an empty group dim");
  assert.deepEqual(lines[0].cells.map((c) => [c.label, c.current, c.verdict, !!c.live]), [["5V", "3A", "none", false], ["9V", "3A", "none", true]]);
  assert.deepEqual(lines[1].cells.map((c) => [c.label, c.verdict, c.dim]), [["none", "none", true]]);
  assert.equal(lines[2].section, true);
  assert.deepEqual(lines[2].cells.map((c) => [c.label, c.current, c.verdict]), [["3.3-11V", "5A", "none"]]);
  assert.deepEqual(lines[3].cells.map((c) => c.label), ["none"]);
  assert.ok(!lines.some((l) => l.cells.some((c) => c.verdict === "pass")), "the contract is never a pass verdict");
  const html = K.resultGridHtml(lines);
  assert.match(html, /k-vc k-none k-vc-live" role="img" aria-label="9V live contract"/);
  assert.match(html, /k-vc k-none k-vc-dim"/);
  // the survey's EPR offers come in at their positions (8+): fixed ones are the EPR group, the EPR AVS range joins AVS
  const epr = pdos.concat([{ type: "fixed", min_mv: 28000, max_mv: 28000, max_ma: 5000, max_mw: 140000, pos: 8 },
                           { type: "avs", min_mv: 15000, max_mv: 28000, max_ma: 5000, max_mw: 140000, pos: 9 }]);
  const le = K.offerGridLines(epr, 8);
  assert.deepEqual(le[1].cells.map((c) => [c.label, c.current, !!c.live]), [["28V", "5A", true]]);
  assert.deepEqual(le[3].cells.map((c) => [c.label, c.current]), [["15-28V", "5A"]]);
  assert.equal(K.offerRows(epr, 8)[3].mark, "solid", "the list rows mark by position too");
  // an EPR-capable source whose EPR list was not read says why
  assert.equal(K.offerGridLines(pdos, 0, { eprWord: "refused" })[1].cells[0].label, "refused");
  assert.equal(K.isEprPdo({ type: "PPS", max_mv: 21000 }), false, "the report's upper-case type");
  assert.equal(K.isEprPdo({ type: "EPR fixed", max_mv: 28000 }), true);
});
