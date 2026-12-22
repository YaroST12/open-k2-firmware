// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The two-K2 web view's data-to-view code (tools/web/rig.js): node --test tests/test_rig_web.mjs
import { test } from "node:test";
import assert from "node:assert/strict";
import { createRequire } from "node:module";
import path from "node:path";
import { fileURLToPath } from "node:url";

const root = path.join(path.dirname(fileURLToPath(import.meta.url)), "..");
const R = createRequire(import.meta.url)(path.join(root, "tools/web/rig.js"));

const unit = (w) => ({ id: "1-1", chip: "INA228", firmware: "1.0.0-1-abc", charger: null,
  sync: { spread_ms: 12, boots: [{ boot: 0, rows: 9, spread_ms: 12, shift_ms: 0 }] },
  initial: { offer: ["fixed 5 V 3 A"], offer_w: w, contract: { pos: 1, mv: 5000, ma: 3000 } } });
const ev = (t, u, event, text, extra) => ({ t, unit: u, event, text, ...extra });
const data = {
  scenario: "ask", status: "ok", reason: "", notes: [], duration_s: 20, sync_pair_ms: 24,
  units: { A: unit(60), B: unit(60) }, steps: [],
  events: [
    ev(1, "A", "reboot", "the K2 rebooted (asked, to detach)"), ev(1, "A", "contract_dropped", "contract dropped"),
    ev(4, "A", "offers", "offers listed, 60 W: fixed 5 V 3 A", { old: [], new: ["fixed 5 V 3 A"], old_w: 0, new_w: 60, epr_bit: true }),
    ev(5, "A", "contract_made", "contract made: PDO 1, 5 V 3 A", { pos: 1, mv: 5000, ma: 3000 }),
    ev(8, "B", "offers", "offers changed, 60 W to 45 W: - fixed 20 V 3 A; EPR-capable bit cleared",
      { old: ["fixed 5 V 3 A", "fixed 20 V 3 A"], new: ["fixed 5 V 3 A"], old_w: 60, new_w: 45, epr_bit: false }),
    ev(9, "B", "vbus_cut", "VBUS cut"), ev(10, "B", "vbus_back", "VBUS back after 900 ms", { gap_ms: 900 }),
    ev(12, "B", "hard_reset", "Hard Reset sent"),
  ],
  outline: { before: [], steps: [
    { n: 1, unit: "B", action: "ask", title: "B ask", args: "", t: 7, cmd: "pd request 4 --confirm", rc: 0,
      units: { A: ["no change"], B: ["+1000 ms: offers changed"] }, notes: ["order not resolved: A vbus cut / B offers"] },
    { n: 2, unit: "B", action: "release", title: "B release", args: "", t: 14, cmd: "pd release", rc: 0,
      units: { A: ["no change"], B: ["no change"] }, notes: [] },
  ] },
};
const power = (t, u, mv, extra) => ({ t, unit: u, kind: "power", valid: true, vbus_mv: mv, vbus_min: mv - 10, vbus_max: mv + 10, ...extra });
const rows = [
  power(0.5, "A", 5000), power(2.5, "A", 5005, { span_ms: 1000 }), power(8, "A", 5000, { span_ms: 0 }),
  power(0.5, "B", 5000), power(9, "B", 40), power(10, "B", 20000),
  { t: 1, unit: "A", kind: "log", text: "[PD] <b>boot</b> & 'run'" },
  { t: 8, unit: "B", kind: "trace", type: "RX", text: "RX SOP Source_Capabilities", detail: ["PDO 1"] },
  { t: 9, unit: "B", kind: "gap", text: "LINK LOST" },
];
const m = R.model(data, rows);

test("model: full time range, shared scales, unit series", () => {
  assert.equal(m.t0, 0);
  assert.equal(m.t1, 20);
  assert.ok(m.vMax >= 20.01 && m.vMax <= 30);
  assert.ok(m.wMax >= 60);
  assert.deepEqual(Object.keys(m.units), ["A", "B"]);
});

test("offered W: the initial offer, a gap after a reboot and a VBUS cut, the new offer after offers", () => {
  assert.deepEqual(m.units.A.offer, [{ t0: 0, t1: 1, w: 60 }, { t0: 4, t1: 20, w: 60 }]);
  assert.deepEqual(m.units.B.offer, [{ t0: 0, t1: 8, w: 60 }, { t0: 8, t1: 9, w: 45 }]);
});

test("contract bar: ends at a reboot, starts again when made", () => {
  assert.deepEqual(m.units.A.contract.map((c) => [c.t0, c.t1, c.label]), [[0, 1, "5 V 3 A"], [5, 20, "5 V 3 A"]]);
  assert.deepEqual(m.units.B.contract.map((c) => [c.t0, c.t1]), [[0, 20]]);
});

test("VBUS: min/max band, a folded row covers its span, a silence breaks the line", () => {
  const a = m.units.A.vbus;
  assert.equal(a.length, 2);
  assert.deepEqual(a[0].map((p) => p.t), [0.5, 1.5, 2.5]);
  assert.equal(a[0][0].lo, 4.99);
  assert.equal(a[0][0].hi, 5.01);
  assert.equal(a[1][0].t, 8);
});

const wide = (t, mv, span_ms, lo, hi) => power(t, "A", mv, { span_ms, vbus_min: lo, vbus_max: hi });
const ramp = [power(1.0, "A", 5000), wide(1.6, 9621, 550, 4999, 9621), power(1.65, "A", 18836), power(1.7, "A", 19974)];
const line = (rows, events) => R.model({ ...data, events: events || [] }, rows).units.A;

test("VBUS: a folded window across an edge holds the last level up to the event, never the window's own reading", () => {
  const u = line(ramp, [ev(1.7, "A", "vbus_level", "VBUS 5.0 V to 20.0 V")]);
  assert.equal(u.vbus.length, 1);
  assert.deepEqual(u.vbus[0].map((p) => [p.t, p.v]),
    [[1.0, 5], [1.6, 5], [1.6, 9.621], [1.65, 18.836], [1.7, 19.974]]);
  assert.deepEqual(u.folds.map((f) => [f.lo, f.hi, f.band]), [[4.999, 9.621, false]]);
  // the event inside the window places the edge there
  const inside = line([power(1.0, "A", 5000), wide(2.0, 20000, 950, 4999, 20000)],
    [ev(1.4, "A", "vbus_level", "VBUS 5.0 V to 20.0 V")]);
  assert.deepEqual(inside.vbus[0].map((p) => [p.t, p.v]), [[1.0, 5], [1.4, 5], [1.4, 20], [2.0, 20]]);
  // a dip that the two levels do not explain stays visible as the band
  const dip = line([power(1.0, "A", 5000), wide(2.0, 5000, 950, 0, 5010)], [ev(2.0, "A", "vbus_cut", "VBUS cut")]);
  assert.deepEqual(dip.folds.map((f) => f.band), [true]);
});

test("VBUS: a folded window across an edge without an event is the min to max band only", () => {
  const u = line(ramp);
  assert.deepEqual(u.vbus.map((s) => s.map((p) => [p.t, p.v])), [[[1.0, 5]], [[1.6, 9.621], [1.65, 18.836], [1.7, 19.974]]]);
  assert.equal(u.folds.length, 1);
  assert.ok(Math.abs(u.folds[0].t0 - 1.05) < 1e-9 && u.folds[0].t1 === 1.6 && u.folds[0].band);
  // an event already behind the last sample is not this window's edge
  assert.equal(line(ramp, [ev(1.0, "A", "vbus_level", "old")]).vbus.length, 2);
  const m2 = R.model({ ...data, events: [] }, ramp);
  assert.match(R.laneSvg(m2, "A", [0, 3], 500), /<rect class="band"/);
  assert.ok(R.model({ ...data, events: [] }, [power(1.0, "A", 5000), wide(2.0, 5000, 950, 5000, 28000)]).vMax >= 28);
});

test("VBUS: a quiet folded window stays a flat line at its level", () => {
  const u = line([power(0.5, "A", 5000), wide(1.5, 5002, 950, 4990, 5012)]);
  assert.equal(u.folds.length, 0);
  assert.deepEqual(u.vbus[0].map((p) => [Math.round(p.t * 100) / 100, p.v]), [[0.5, 5], [0.55, 5.002], [1.5, 5.002]]);
});

test("reading a folded window says its range, not one value", () => {
  const m2 = R.model({ ...data, events: [ev(1.7, "A", "vbus_level", "x")] }, ramp);
  assert.match(R.readoutHtml(m2, 1.3), /<td>5 to 9\.62\sV<\/td>/);
  assert.match(R.readoutHtml(m2, 1.62), /<td>9\.62 V<\/td>|<td>18\.84 V<\/td>/);
  assert.match(R.readoutHtml(m2, 1.0), /<td>5 V<\/td>/);
});

test("markers: offers changed, EPR bit, VBUS cut, Hard Reset, asked reboot; a first listing is not a change", () => {
  assert.deepEqual(m.units.A.markers.map((x) => x.kind), ["reboot_asked"]);
  assert.deepEqual(m.units.B.markers.map((x) => x.kind), ["epr_off", "vbus_cut", "hard_reset"]);
  const u = R.model({ ...data, events: [ev(3, "A", "reboot", "the K2 rebooted"), ev(4, "A", "link_lost", "link lost"),
    ev(5, "A", "offers", "offers changed, 1 W to 2 W: x; EPR-capable bit set again", { old: ["x"], new: ["y"], new_w: 2 }),
    ev(6, "A", "request_refused", "request not granted: timeout")] }, []).units.A.markers.map((x) => x.kind);
  assert.deepEqual(u, ["reboot", "link_lost", "epr_on", "refused"]);
});

test("reading one time gives both units", () => {
  const r = R.readAt(m, 8.5);
  assert.equal(r.A.w, 60);
  assert.equal(r.B.w, 45);
  assert.equal(r.A.contract.label, "5 V 3 A");
  assert.equal(r.B.contract.label, "5 V 3 A");
  assert.equal(r.A.v.v, 5.0);
  assert.equal(R.readAt(m, 0.7).B.v.v, 5.0);
  assert.equal(R.readAt(m, 18).B.v, null, "no sample near");
  const html = R.readoutHtml(m, 8.5);
  assert.match(html, /<th scope="col" class="u-A">.*Unit A.*<th scope="col" class="u-B">.*Unit B/);
  assert.match(html, /<th scope="row">Offered<\/th><td>60 W<\/td><td>45 W<\/td>/);
});

test("the unit list and the port names come from the data", () => {
  const three = { ...data, units: { A: { ...unit(100), port_name: "C1" }, B: { ...unit(30), port_name: "<i>C2" }, C: unit(12) } };
  const m3 = R.model(three, rows);
  assert.deepEqual(m3.list, ["A", "B", "C"]);
  assert.equal(R.unitName(three, "A"), "A (C1)");
  assert.equal(R.unitName(three, "C"), "C");
  assert.equal(R.readAt(m3, 0.6).C.w, 12);
  const html = R.readoutHtml(m3, 0.6) + R.headerHtml(three) + R.stepsHtml(three) + R.laneSvg(m3, "B", [0, 20], 400);
  assert.match(html, /Unit A \(C1\)/);
  assert.match(html, /Unit C</);
  assert.ok(html.includes("&lt;i&gt;C2") && !html.includes("<i>C2"), "a port name is escaped");
  const one = R.model({ ...data, units: { A: unit(60) }, events: [] }, []);
  assert.deepEqual(one.list, ["A"]);
  assert.deepEqual(R.filterRows(rows, { t0: 0, t1: 20, units: { A: false, B: false, C: true }, kinds: { log: true }, q: "", limit: 10 }).rows, []);
});

test("zoom and pan stay inside the run", () => {
  const full = [0, 20];
  assert.deepEqual(R.zoom(full, 0.5, 10, full), [5, 15]);
  assert.deepEqual(R.zoom([0, 4], 0.5, 0, full), [0, 2]);
  assert.deepEqual(R.zoom([5, 15], 10, 10, full), [0, 20]);
  assert.deepEqual(R.pan([5, 10], 1, full), [10, 15]);
  assert.deepEqual(R.pan([15, 20], 1, full), [15, 20]);
  assert.deepEqual(R.pan([0, 5], -1, full), [0, 5]);
  const tight = R.zoom([10, 10.2], 0.1, 10.1, full);
  assert.ok(tight[1] - tight[0] >= 0.1 - 1e-9, "not below 0.1 s");
  assert.deepEqual(R.stepView(data.outline.steps, 0, full), [6.5, 14]);
  assert.deepEqual(R.stepView(data.outline.steps, 1, full), [13.5, 20]);
});

test("ticks are round numbers inside the window", () => {
  assert.deepEqual(R.ticks(0, 20, 6), [0, 5, 10, 15, 20]);
  assert.deepEqual(R.ticks(0.2, 1.1, 5), [0.2, 0.4, 0.6, 0.8, 1]);
});

test("rows: the window, the units, the kinds and the words filter them; the list is capped", () => {
  const all = { t0: 0, t1: 20, units: { A: true, B: true }, kinds: { log: true, trace: true, gap: true }, q: "", limit: 10 };
  assert.deepEqual(R.filterRows(rows, all).rows.map((r) => r.kind), ["log", "trace", "gap"]);
  assert.equal(R.filterRows(rows, { ...all, units: { A: false, B: true } }).total, 2);
  assert.equal(R.filterRows(rows, { ...all, t0: 8.5 }).total, 1);
  assert.equal(R.filterRows(rows, { ...all, q: "source_cap" }).total, 1);
  const c = R.filterRows(rows, { ...all, limit: 2 });
  assert.equal(c.rows.length, 2);
  assert.equal(c.total, 3);
});

test("offer lists side by side mark what left and what came", () => {
  const d = R.offerDiff(["a", "b"], ["a", "c"]);
  assert.deepEqual(d.old, [{ text: "a", mark: false }, { text: "b", mark: true }]);
  assert.deepEqual(d.new, [{ text: "a", mark: false }, { text: "c", mark: true }]);
});

test("everything from a device is escaped", () => {
  const evil = "<img src=x onerror=alert(1)>";
  const d = { ...data, scenario: evil, reason: evil, status: "failed", notes: [evil],
    units: { A: { ...unit(60), firmware: evil, id: evil, charger: { vendor: evil, model: evil, vid: 1, pid: 2 } }, B: unit(60) },
    events: [ev(2, "A", "offers", "offers changed " + evil, { old: [evil], new: [evil + "x"], new_w: 1 })],
    outline: { before: [{ unit: "A", text: evil }], steps: [{ n: 1, unit: "A", action: "ask", title: evil, args: evil, t: 1, cmd: evil, rc: 1,
      units: { A: [evil], B: [evil] }, notes: [evil] }] } };
  const em = R.model(d, [{ t: 1, unit: "A", kind: "log", text: evil }]);
  const html = [R.headerHtml(d), R.stepsHtml(d), R.rowsHtml([{ t: 1, unit: "A", kind: "log", text: evil, detail: [evil] }]),
    R.readoutHtml(em, 1), R.offersHtml(d.events[0]), R.laneSvg(em, "A", [0, 20], 400), R.axisSvg(em, [0, 20], 400)].join("");
  assert.ok(!html.includes("<img"), html.slice(html.indexOf("<img"), html.indexOf("<img") + 80));
  assert.ok(html.includes("&lt;img"));
});

test("drawing: a lane holds the band, the step lines, the offer line, the contract and markers inside its width", () => {
  const svg = R.laneSvg(m, "B", [0, 20], 500);
  assert.match(svg, /^<svg [^>]*width="500"/);
  for (const cls of ["band", "vline", "wline", "contract", "marker", "stepline", "cross"]) assert.ok(svg.includes('class="' + cls), cls);
  assert.ok(!svg.includes("NaN"));
  const xs = [...svg.matchAll(/[ ,]x="(-?[\d.]+)"/g)].map((x) => +x[1]);
  assert.ok(xs.every((x) => x >= -1 && x <= 500), "x in range");
  const zoomed = R.laneSvg(m, "B", [8.2, 8.4], 500);
  assert.ok(!zoomed.includes("NaN"));
  assert.ok(R.axisSvg(m, [0, 20], 380).includes("1 B ask"));
  assert.ok(!R.axisSvg(m, [0, 20], 380).includes("-"+"5 s"), "no minus as a direction");
});
