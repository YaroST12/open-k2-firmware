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

test("a long run's steps are thinned until zoomed in", () => {
  const steps = Array.from({ length: 153 }, (_, i) => ({ n: i + 1, unit: "A", action: "ask", title: "A ask", t: 0.5 + i * 2, units: {}, notes: [] }));
  const long = R.model({ ...data, outline: { before: [], steps } }, rows.concat(power(310, "A", 5000)));
  const count = (svg, cls) => svg.split('class="' + cls + '"').length - 1;
  for (const width of [380, 1280]) {
    const axis = R.axisSvg(long, [0, 310], width), lane = R.laneSvg(long, "A", [0, 310], width);
    const labels = count(axis, "slab"), lines = count(lane, "stepline");
    assert.ok(labels > 2 && labels <= width / 48, width + " px: " + labels + " labels");
    assert.equal(lines, labels, "a line for each label and no more");
    assert.match(axis, /zoom in for every step/);
    const xs = [...lane.matchAll(/class="stepline" x1="([\d.]+)"/g)].map((x) => +x[1]);
    assert.ok(xs.every((x, i) => !i || x - xs[i - 1] >= 48), "spaced by their labels");
    const events = Array.from({ length: 200 }, (_, i) => ev(1 + i * 1.5, "A", "vbus_cut", "cut"));
    events.push(ev(150, "A", "hard_reset", "Hard Reset"));
    const busy = R.laneSvg(R.model({ ...data, events, outline: { before: [], steps } }, rows.concat(power(310, "A", 5000))), "A", [0, 310], width);
    assert.ok(!busy.includes('class="mkline"'), "no line from every marker");
    const drawn = [...busy.matchAll(/class="marker" cx="([\d.]+)" cy="(\d+)"/g)].map((x) => [+x[1], x[2]]);
    assert.ok(drawn.length > 3 && drawn.every(([x, y], i) => drawn.every(([a, b], j) => i === j || b !== y || Math.abs(a - x) >= 14.9)), "no marker on another");
    assert.match(busy, /mk-hard_reset/);
    const near = R.axisSvg(long, [10, 30], width);
    assert.equal(count(near, "slab"), 10, "zoomed in, every step");
    assert.doesNotMatch(near, /zoom in/);
  }
});

// ---- the Balance section (tools/web/rig_balance.js) --------------------------------------------------------------------
const B = createRequire(import.meta.url)(path.join(root, "tools/web/rig_balance.js"));

const st = (values) => ({ median: values[0], min: Math.min(...values), max: Math.max(...values), n: values.length, values });
const offers = (a) => [`fixed 20 V ${a} A`];
const variant = (w, a, n) => ({ w: { A: w, B: w }, text: "", offers: { A: offers(a), B: offers(a) }, n, paths: [["B attaches"]], steps: [2], settled: true });
const balance = () => ({
  units: ["A", "B"], names: { A: "A (<i>C1</i>)", B: "B" }, limit: "The K2s draw no current.", findings: ["B attaches: <b>x</b>"],
  run: { seed: 7, repeats: 3, minutes: null, races: 4, mid: false, covered: 30, total: 30 },
  states: [
    { ports: { A: "idle", B: "idle" }, text: "A idle at 5 V, B idle at 5 V", visits: 3, consistent: true, variants: [variant(50, 2.5, 3)] },
    { ports: { A: "max", B: "idle" }, text: "A best, B idle", visits: 4, consistent: false, variants: [variant(50, 2.5, 3), variant(65, 3.25, 1)] },
  ],
  splits: [
    { id: 0, label: "A 100 W", in_use: 1, w: { A: 100, B: null }, states: ["A idle at 5 V"], n: 1 },
    { id: 1, label: "A 50 W, B 50 W", in_use: 2, w: { A: 50, B: 50 }, states: ["A idle at 5 V, B idle at 5 V"], n: 3 },
  ],
  arrows: [
    { from: 0, to: 1, cause: "B attaches", method: "supply cut, Rp gone", unit: "A", transitions: [2], n: 1, total_ms: st([2510]) },
    { from: 1, to: 0, cause: "B detaches", method: "new list, contract kept", unit: "A", transitions: [3], n: 1, total_ms: st([960]) },
  ],
  timing: [
    { cause: "B attaches", unit: "A", role: "other", n: 1, methods: { "supply cut, Rp gone": 1 }, react_ms: st([300]), renegotiate_ms: st([2210]),
      dark_ms: st([2000]), total_ms: st([2510]), dark_res_ms: 20, res_ms: 4, taken_away: 1, transitions: [2],
      repeats: [{ n: 2, react_ms: 300, renegotiate_ms: 2210, dark_ms: 2000 }] },
    { cause: "B attaches", unit: "B", role: "self", n: 1, methods: { "own attach": 1 }, react_ms: st([1]), renegotiate_ms: st([260]), dark_ms: null,
      total_ms: st([261]), transitions: [2], repeats: [{ n: 2, react_ms: 1, renegotiate_ms: 260, dark_ms: null }] },
    { cause: "A releases", unit: "B", role: "other", n: 2, methods: { nothing: 2 }, react_ms: null, renegotiate_ms: null, dark_ms: null, total_ms: null,
      transitions: [4], repeats: [] },
  ],
  transitions: [{ n: 2, t_trigger: 10, cause: "B attaches" }],
});

test("power map: every state of two ports, the differing one marked, the rest as not visited", () => {
  const html = B.mapHtml(balance());
  assert.equal((html.match(/<td/g) || []).length, 9);
  assert.match(html, /all free/);
  assert.equal((html.match(/not visited/g) || []).length, 6);
  assert.equal((html.match(/offers differed/g) || []).length, 1);
  assert.match(html, /B 65 W/);
  assert.ok(!html.includes("<i>C1"), "a port name is escaped");
});

test("power map: a cell with two ports in use leads with the total, and a variant says when", () => {
  const b = balance();
  b.states[1].variants[0].w = { A: 60, B: 40.05 };
  b.states[1].variants[0].when = "<b> attached while A held its best";
  b.states[1].variants[1].w = { A: 60, B: 60 };
  const html = B.mapHtml(b);
  assert.match(html, /<b class="total">100 W total<\/b>/);
  assert.match(html, /<b class="total">120 W total<\/b>/);
  assert.match(html, /&lt;b&gt; attached while A held its best/);
  b.states[0].variants[0].w = { A: 100, B: null };
  assert.doesNotMatch(B.mapHtml(b).split("</td>").find((c) => c.includes("B off")) || "", /total/);
});

test("power map: says which cable each port presented, and nothing when none did", () => {
  const b = balance();
  assert.doesNotMatch(B.mapHtml(b), /Cable presented/);
  b.cables = { A: "EPR 50V 5A", B: "none" };
  assert.match(B.mapHtml(b), /Cable presented: [^<]+ EPR 50V 5A, [^<]+ none\./);
});

test("three ports give one map per state of the third", () => {
  const b = balance();
  b.units.push("C");
  b.names.C = "C";
  b.states = b.states.map((s) => ({ ...s, ports: { ...s.ports, C: "off" }, variants: s.variants.map((v) => ({ ...v, w: { ...v.w, C: null }, offers: { ...v.offers, C: null } })) }));
  assert.equal((B.mapHtml(b).match(/<table/g) || []).length, 3);
});

test("diagram: a method has its line style and its word; the list says the same", () => {
  const b = balance();
  const d = B.diagram(b, 900);
  assert.ok(d.labelled);
  assert.match(d.svg, /edge m-cut/);
  assert.match(d.svg, /2\.51 s, supply cut/);
  assert.match(d.svg, /960 ms, soft/);
  assert.match(B.arrowsHtml(b), /B attaches: A 100 W to A 50 W, B 50 W/);
});

test("diagram: more than 8 splits are a list only", () => {
  const b = balance();
  for (let i = 2; i < 9; i++) b.splits.push({ ...b.splits[0], id: i });
  assert.equal(B.diagram(b, 900).svg, "");
  assert.ok(B.arrowsHtml(b).includes("<ol"));
});

test("timing: rows with react, renegotiate and dark, the quiet causes in one line, the port that acts folded", () => {
  const html = B.timingHtml(balance(), 800);
  assert.match(html, /react median 300 ms, n=1/);
  assert.match(html, /dark median 2\.00 s, n=1/);
  assert.match(html, /No change seen: A releases on B \(n=2\)/);
  assert.match(html, /<details><summary>On the port that acts \(1\)/);
  assert.ok((html.match(/class="strip axis"[^>]*>(<text[^>]*>[^<]*<\/text>){2,}/) || []).length, "the axis has more than the zero");
});

test("timing: a dip has its own words beside the row and is no react mark", () => {
  const b = balance();
  const dips = { n: 3, low_mv: 4390, at_ms: st([52, 22, 80]), ms: st([200, 180, 212]), max_ms: null, res_ms: 50 };
  b.timing = [{ cause: "B asks its best", actor: "B", action: "ask", unit: "A", role: "other", n: 7, methods: { "a VBUS dip, no new list": 3, nothing: 4 },
    react_ms: null, renegotiate_ms: null, dark_ms: null, dips, res_ms: 21, taken_away: 0, transitions: [1], repeats: [{ n: 1 }] }];
  const html = B.timingHtml(b, 800);
  assert.match(html, /VBUS dip in 3 of 7: down to 4\.39 V for 200 ms \(180 ms to 212 ms\) ±50 ms, starting 52 ms \(22 ms to 80 ms\) after the trigger/);
  assert.match(html, /a VBUS dip, no new list 3 of 7/);
  assert.doesNotMatch(html, /No change seen|class="strip/);
  assert.equal(html.split("may be deeper than read").length, 2, "the resolution, once");
  assert.equal(B.style("a VBUS dip, no new list").word, "VBUS dip");
});

test("findings and limit are escaped", () => {
  const html = B.headHtml(balance());
  assert.match(html, /seed 7, 3 repeats of each transition, 4 races, 30 of 30/);
  assert.ok(!html.includes("<b>x"));
});

test("overlay: the VBUS of each repeat from half a second before its trigger", () => {
  const rows = [power(8, "A", 20000), power(10.3, "A", 0, { vbus_min: 0 }), power(12.3, "A", 5000), power(10, "B", 9000),
    { t: 9.9, unit: "A", kind: "trace", type: "VBUS", mv: 20000, text: "VBUS" }];
  const o = B.overlay(balance(), rows, "A", [2, 99], 2510);
  assert.equal(o.traces.length, 1);
  assert.equal(o.traces[0].pts[0].t, -0.5);
  assert.deepEqual(B.overlayAt(o, 1), { lo: 0, hi: 0 });
  assert.deepEqual(B.overlayAt(o, -0.4), { lo: 20, hi: 20 });
  assert.match(B.overlayHtml(balance(), o, "B attaches", 600), /Step 2 at 10\.00 s/);
});
