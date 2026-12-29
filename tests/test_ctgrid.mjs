// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The web charger-test grid: tools/web/ctgrid.js (the layout, a port of src/chargertest/result_layout.cpp and
// step_label.cpp over the rows the remote returns) and tools/web/k2kit.js (the device-token kit that draws it).
// Seams: CtGrid.stepLabel / CtGrid.layout (pure), K2Kit.resultGridHtml (pure string), the embeds in k2.html.
// The golden cases come from tests/test_result_layout.cpp (the Baseus run) and tests/fixtures/step_labels.txt.
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { createRequire } from "node:module";
import { fileURLToPath } from "node:url";
import path from "node:path";

const require = createRequire(import.meta.url);
const root = path.join(path.dirname(fileURLToPath(import.meta.url)), "..");
const CtGrid = require(path.join(root, "tools/web/ctgrid.js"));
const K2Kit = require(path.join(root, "tools/web/k2kit.js"));

// ---- the wire rows (k2proto decodeChargerTest: protocol, algorithm, result, reason are strings) ------------------------
import { S, baseus, REQ, NOOFFER, PDACTIVE } from "./support/ctfixture.mjs";
// One grid line as text: "label: 5V/3A:pass 9V/3A:pass", a rule above the line is "--".
function fmt(rows) {
  return rows.map((r) => (r.section ? "-- " : "") + (r.label || "") + ": " +
    r.cells.map((c) => (c.kind ? c.kind.toUpperCase() + " " : "") + c.label + (c.current ? "/" + c.current : "") + ":" + c.verdict).join(" "));
}
const lines = (steps, opts) => fmt(CtGrid.layout(steps, opts));

// ---- the Results best line (result_layout summarize): one item per family, by watts then volts; the version leads ----------
test("the best line: the best passing mode per family, revision and sweeps out, PD kinds badge on the page", () => {
  assert.deepEqual(CtGrid.summary(baseus(), 3), ["PPS 21V 3.2A"], "PD and PPS are one family: 67.2W beats 20V 3.35A");
  const s = baseus().concat([S("qc3", 12000, "pass"), S("afc", 9000, "pass")]);
  assert.deepEqual(CtGrid.summary(s, 3), ["PPS 21V 3.2A", "QC3 12V", "AFC 9V"]);
  assert.deepEqual(CtGrid.summary([S("qc3", 12000, "fail")], 3), []);
  assert.deepEqual(CtGrid.summary([S("svooc65", 5000, "pass")], 3), ["VOOC"], "a stored plain VOOC pass names no 5V level");
  assert.match(CtGrid.bestLine([], null), /No passing mode$/);
  const ev32 = { wire_revision_code: 2, source_rmdo: { revision: "3.2" }, advertised: { spr_avs: true } };
  assert.equal(CtGrid.bestLine(baseus(), ev32), "PD3.2  PPS 21V 3.2A", "the revision leads as text");
  assert.equal(K2Kit.kindTextHtml("PPS 21V 3.2A"), '<span class="k-kt"><b class="k-kb k-kb-pps">PPS</b> 21V 3.2A</span>');
  assert.equal(K2Kit.kindTextHtml("QC3 12V"), "QC3 12V", "an FC protocol stays text");
});

// ---- the PD version: the golden vectors shared with the firmware and tools/pd_version.py -----------------------------------
test("PD versions match tests/fixtures/pd_versions.txt", () => {
  let n = 0;
  for (const line of readFileSync(path.join(root, "tests/fixtures/pd_versions.txt"), "utf8").split("\n")) {
    if (!line.trim() || line.trim().startsWith("#")) continue;
    const [wire, rmdo, offer, want, long] = line.split("|").map((f) => f.trim());
    const ev = { wire_revision_code: +wire, source_rmdo: rmdo === "-" ? null : { revision: rmdo },
                 advertised: { pps: offer.includes("p"), epr_table: offer.includes("e"), spr_avs: offer.includes("s") } };
    const v = CtGrid.pdVersion(ev);
    assert.equal(v.label || "-", want, line);
    assert.equal(v.conflict || "-", long, line);
    n++;
  }
  assert.ok(n >= 20);
});
test("PD version line: the answer, the marked proof with both said, nothing without PD", () => {
  const ev = (rmdo, adv) => ({ wire_revision_code: 2, source_rmdo: rmdo ? { revision: rmdo } : null, advertised: adv });
  assert.equal(CtGrid.pdVersionText(ev(null, { pps: true })), "PD3.0");
  assert.equal(CtGrid.pdVersionText(ev("3.1", { spr_avs: true })), "PD3.2* (reports Revision 3.1, offers SPR AVS (3.2))");
  assert.equal(CtGrid.pdVersionText(ev("3.2", { spr_avs: true })), "PD3.2");
  assert.equal(CtGrid.pdVersionText({ wire_revision_code: 0, source_rmdo: null, advertised: {} }), "");
  assert.equal(CtGrid.pdVersionText(null), "");
});

// ---- step labels: the golden vectors shared with the firmware ----------------------------------------------------------
test("step labels match tests/fixtures/step_labels.txt", () => {
  const WIRE = { pd2: "pd2-fixed", pd3: "pd3x-fixed", epr: "epr-fixed", pd30rev: "pd3.0-revision", pd31rev: "pd3.1-revision",
                 pd32rev: "pd3.2-revision", vooc: "vooc-5v-handshake", svooc: "svooc-5v-handshake", svooc65: "svooc65-5v-handshake" };
  let n = 0;
  for (const line of readFileSync(path.join(root, "tests/fixtures/step_labels.txt"), "utf8").split("\n")) {
    if (!line.trim() || line.trim().startsWith("#")) continue;
    const [alg, pos, mv, ma, pdo, flags, prevMv, want] = line.split("|").map((f) => f.trim());
    const row = { protocol: WIRE[alg] || alg, pos: +pos, target_mv: +mv, request_ma: +ma, raw_pdo: parseInt(pdo, 16),
                  continuous: flags.includes("c"), avs: flags.includes("a"), mi: flags.includes("h"),
                  result: flags.includes("s") ? "skip" : "pass" };
    const prev = +prevMv ? { protocol: row.protocol, pos: row.pos, target_mv: +prevMv, request_ma: 1000, raw_pdo: row.raw_pdo, continuous: false } : null;
    assert.equal(CtGrid.stepLabel(row, prev), want, line);
    n++;
  }
  assert.ok(n > 40);
});

test("an APDO decodes with unsigned shifts (the kind bits are the top two)", () => {
  assert.equal(CtGrid.pdoRange(0xc1a42164), "3.3-21V 5A");
  assert.equal(CtGrid.pdoRange(0xd230968c), "15-28V 5A");
  assert.equal(CtGrid.pdoRange(0xe004b145), "9-20V 3.25A");
  assert.equal(CtGrid.pdoRange(0x0001912c), "");
  assert.equal(CtGrid.pdoMa(0xc1a42164), 5000);
});

// ---- the layout: the Baseus run, as the device's finished Results grid (fold) --------------------------------------------
test("the finished grid folds the silent and the skipped units into word rows", () => {
  assert.deepEqual(lines(baseus(), { fold: true }), [
    "PD: 5V/3A:pass 9V/3A:pass 12V/3A:pass 15V/3A:pass 20V/3.35A:pass",   // one PD block: the fixed levels, then the range chips,
    "PD: PPS 5-11V/5A:partial PPS 5-21V/3.2A:pass",                        // one line per kind word, each with the block's label
    "No reply: UFCS:none FCP:none",                                        // display order (UFCS before the vendor modes); no "None" row
    "Skipped: QC2:none QC3:none",
    "None: EPR:none AVS:none", "None: EPR AVS:none",                                      // the PD kinds never offered (result_layout collapsed_words)
  ]);
});

// SPR AVS passed, EPR AVS did not run (user 2026-12-24): the row of what did not run says which AVS, as the K2 (test_result_layout).
test("the None and Skipped rows name EPR AVS apart from an SPR AVS that passed", () => {
  const steps = [S("pd3x-fixed", 5000, "pass", { pos: 1, pdo: 0x1912c }), S("spr-avs", 9000, "pass", { pos: 6, pdo: 0xe004b145 }),
                 S("epr", 0, "skip", { reason: NOOFFER }), S("epr-avs", 0, "skip", { reason: NOOFFER })];
  const row = (xs, label) => lines(xs, { fold: true }).filter((l) => l.startsWith(label + ":"));
  assert.deepEqual(row(steps, "None"), ["None: EPR:none EPR AVS:none"]);
  steps[2].reason = steps[3].reason = "physical cable limit";
  assert.deepEqual(row(steps, "Skipped"), ["Skipped: EPR:none EPR AVS:none"]);
  steps[3] = S("epr-avs", 15000, "skip", { pos: 9, pdo: 0xd230968c, reason: "physical cable limit" });
  assert.deepEqual(row(steps, "Skipped"), ["Skipped: PD:none EAVS 15-28V/5A:skip", "Skipped: EPR:none"]);
});

// A voltage fold is a caution: a pass with the reason "output folds back" tallies with the capped rows, so its cell is partial.
test("a folded pass reads partial in the grid, a clean one stays pass", () => {
  const steps = baseus();
  const row = steps.find((s) => s.algorithm === "pd3x-fixed" && s.target_mv === 20000);
  assert.ok(row && row.result === "pass");
  const clean = lines(steps, { fold: true })[0];
  assert.match(clean, /20V\/3\.35A:pass/);
  row.reason = "output folds back";
  const folded = lines(steps, { fold: true })[0];
  assert.match(folded, /20V\/3\.35A:partial/);
  assert.match(folded, /15V\/3A:pass/);   // its neighbours keep their verdict
  row.reason = "output dips";   // Reason::Dips: the same caution
  assert.match(lines(steps, { fold: true })[0], /20V\/3\.35A:partial/);
});

test("sections: a 2 px rule where the unit's section changes, never on the first line", () => {
  const got = lines(baseus(), { fold: false, live: true });   // the live grid: the plan's order
  assert.ok(!got[0].startsWith("-- "));
  // PD -> QC (QC2) -> Huawei (FCP) -> QC (UFCS): three rules
  assert.equal(got.filter((l) => l.startsWith("-- ")).length, 3);
  assert.ok(got.find((l) => l.startsWith("-- QC2:")));
  assert.ok(got.find((l) => l.startsWith("-- FCP:")));
  assert.ok(got.find((l) => l.startsWith("-- UFCS:")));
  assert.ok(!got.find((l) => l.startsWith("-- QC3:")));   // QC2 and QC3 share a section
  // A finished grid (not live) in display order: PD, QC2, QC3, UFCS, then FCP (user 2026-12-10)
  const done = lines(baseus(), { fold: false }).filter((l) => /^(-- )?[A-Z]/.test(l)).map((l) => l.replace("-- ", "").split(":")[0]);
  assert.deepEqual(done, ["PD", "PD", "QC2", "QC3", "UFCS", "FCP"]);   // PD wraps: fixed levels, then PPS
});

test("running grid keeps every unit in its place; an unoffered mode never shows red", () => {
  const got = lines(baseus(), { fold: false, absentCell: true });
  assert.ok(!got.some((l) => /None|EPR/.test(l)), "an unoffered PD kind has no row, no chip and no word");
  assert.ok(got.filter((l) => /^PD:/.test(l)).length > 1);   // PD is one block; every line of it wears the label
  assert.ok(got.some((l) => /^QC2: PD active:none$/.test(l.replace("-- ", ""))));
  assert.ok(got.some((l) => /^FCP: no reply:none$/.test(l.replace("-- ", ""))));    // failed at 5 V: the charger does not speak it
  assert.ok(got.some((l) => /^UFCS: no reply:none$/.test(l.replace("-- ", ""))));
  // without the collapse the device's own chips stay: the failed 5 V, the skipped 9 V
  const plain = lines(baseus(), { fold: false });
  assert.ok(plain.some((l) => /^FCP: 5V:fail 9V:skip$/.test(l.replace("-- ", ""))));
});

test("a lone cell that never ran spells its reason", () => {
  const s = [S("pps", 5000, "skip", { pos: 6, pdo: 3248763456, reason: "needs load" }),
             S("pps", 21000, "skip", { pos: 6, pdo: 3248763456, reason: "needs load" }),
             S("qc3+", 5000, "pass"), S("qc3+", 9000, "skip", { reason: "no QC3+ response" }),
             S("qc2", 5000, "skip", { reason: "not implemented" })];
  assert.deepEqual(lines(s, { fold: false }), ["PD: PPS needs load:none", "-- QC2: n/a:none", "QC3+: no QC3+:none"]);   // display order
});

test("an older firmware's 6 A probes are chips of the one Xiaomi row, by their watts", () => {
  const s = [S("pd3x-fixed", 5000, "pass", { pos: 1, pdo: 0x1912c }),
             S("pd3x-fixed", 20000, "pass", { pos: 5, pdo: 0x6412c, ma: 6000 }),
             S("pd3x-fixed", 20000, "skip", { pos: 5, pdo: 0x6412c, ma: 6000, reason: "not unlocked", detail: 157 })];
  const got = lines(s, { fold: false });
  assert.deepEqual(got, ["PD: 5V/3A:pass", "-- Xiaomi: 120W:pass 120W:skip"]);
});

test("the Xiaomi unit is one row: the chain outcome, then each unlocked mode by its watts", () => {
  const pd = S("pd3x-fixed", 5000, "pass", { pos: 1, pdo: 0x1912c });
  const chain = (result, detail, reason) => S("pd3x-fixed", 0, result, { pos: 0, detail, reason: reason || "none", mi: true });
  const mode = (result, ma, extra) => S("pps", 11000, result, Object.assign({ pos: 6, pdo: 0xC0DC3264, ma, mi: true }, extra || {}));
  // a) the 20K bank: PPS 5-11V 3A -> 5A
  assert.deepEqual(lines([pd, chain("pass", 20), mode("pass", 5000)], { fold: false }), ["PD: 5V/3A:pass", "-- Xiaomi: 55W:pass"]);
  // b) FH22: done, nothing raised: one passed auth chip
  assert.deepEqual(lines([pd, chain("pass", 20)], { fold: false })[1], "-- Xiaomi: auth:pass");
  const mi = CtGrid.layout([pd, chain("pass", 20)], { fold: false });
  assert.deepEqual(mi.map((l) => l.fc), [undefined, "MI"], "the Xiaomi vendor row's label is the blue FC badge MI");
  assert.match(K2Kit.resultGridHtml(mi), /class="k-rg-label"><b class="k-kb k-kb-fc">MI<\/b><\/div>/);
  // c) CUKTECH on a 6 A cable: the 66 W mode tested
  assert.deepEqual(lines([pd, chain("pass", 21), mode("pass", 6000)], { fold: false })[1], "-- Xiaomi: 66W:pass");
  // no SVID, no answer, stalled: one skipped auth chip (the reason stays on the steps page)
  for (const code of [1, 2, 5]) assert.deepEqual(lines([pd, chain("skip", code, "Xiaomi chain")], { fold: false })[1], "-- Xiaomi: auth:skip");
  // still waiting during a run: the pending chip
  assert.deepEqual(lines([pd, chain("pending", 0)], { fold: false })[1], "-- Xiaomi: auth:pending");
  // the flag decides: a plain full-current row that asks 6 A (an over-5 A cable) stays a PPS row
  const plain = S("pps", 11000, "pass", { pos: 6, pdo: 0xC0DC3278, ma: 6000, mi: false });
  assert.equal(CtGrid.stepLabel(plain, null), "PPS 11V 6A");
});

// A deep sweep has no row of its own (result_layout range_row, user 2026-12-08): its APDO's range chip takes the worse of the range steps
// and the sweep, and the range line's badge wears the "S" in the sweep's tone (line.mark), as the SCP label does.
test("a deep sweep merges into its APDO's range chip and marks the line's badge", () => {
  const s = [S("pps", 5000, "pass", { pos: 7, pdo: 3248763456 }), S("pps", 21000, "pass", { pos: 7, pdo: 3248763456 }),
             S("pps", 5000, "pending", { pos: 7, pdo: 3248763456, detail: 161, sweep: true })];
  assert.deepEqual(lines(s, { fold: false }), ["PD: PPS 5-21V/3.2A:pending"]);
  const lay = CtGrid.layout(s, { fold: false });
  assert.equal(lay[0].mark, "pending");
  assert.equal(lay[0].markStep, 2);
  assert.ok(!lay.some((l) => l.label === "Sweep"));
  assert.deepEqual(lay[0].cells[0].steps, [0, 1, 2], "the chip's steps: the range steps and the sweep");
  // a skipped sweep leaves no mark; no sweep, no mark
  s[2].result = "skip"; s[2].reason = "cable";
  assert.equal(CtGrid.layout(s, { fold: false })[0].mark, undefined);
  assert.equal(CtGrid.layout(s.slice(0, 2), { fold: false })[0].mark, undefined);
  // the kit draws the S after the badge, in the tone
  s[2].result = "fail"; s[2].reason = "request failed";
  const html = K2Kit.resultGridHtml(CtGrid.layout(s, { fold: false }));
  assert.match(html, /class="k-rg-label"><b class="k-kb k-kb-pps">PPS<\/b><span class="k-rg-s k-mk-fail">\+Sweep<\/span><\/div>/);
});
// Every PPS APDO on one PPS line and SPR + EPR AVS on one AVS line (the FH22 Deep run): each line's S is the worst of its sweeps.
test("the APDOs of one kind share a line, each line marked by its worst sweep", () => {
  const p1 = 0xc0dc3264, p2 = 0xc1a43264, av = 0xd230968c;
  const s = [S("pd3x-fixed", 5000, "pass", { pos: 1, pdo: 0x1912c }),
             S("pps", 5000, "pass", { pos: 5, pdo: p1 }), S("pps", 11000, "pass", { pos: 5, pdo: p1 }),
             S("pps", 5000, "pass", { pos: 6, pdo: p2 }), S("pps", 21000, "pass", { pos: 6, pdo: p2 }),
             S("epr-avs", 15000, "pass", { pos: 9, pdo: av }), S("epr-avs", 28000, "pass", { pos: 9, pdo: av }),
             S("pps", 5000, "pass", { pos: 5, pdo: p1, detail: 161, sweep: true }),
             S("pps", 5000, "pass", { pos: 6, pdo: p2, detail: 161, sweep: true, reason: "output folds back" }),
             S("epr-avs", 15000, "pass", { pos: 9, pdo: av, detail: 161, sweep: true })];
  assert.deepEqual(lines(s, { fold: true }), ["PD: 5V/3A:pass", "PD: PPS 5-11V/5A:pass PPS 5-21V/5A:partial", "PD: AVS 15-28V/5A:pass"]);
  const lay = CtGrid.layout(s, { fold: true });
  assert.deepEqual(lay.map((l) => [l.kind, l.mark || ""]), [["pd", ""], ["pps", "partial"], ["avs", "pass"]]);
  assert.equal(lay[1].markStep, 8, "the S opens the worst sweep");
});

// Deep checks fold into the range chip as a caution (result_layout caution / step_caution): a walk the source did not follow at its
// quantum (Reason::StepResolution, detail = the measured move) or a transition that broke a limit (Reason::ProgCheck, detail = flag bits).
test("a step-walk miss or a transition flag turns the range chip amber and says why", () => {
  const pdo = 3248763456;
  const level = (mv, extra) => S("pps", mv, "pass", { pos: 7, pdo, ...extra });
  const clean = [level(5000), level(21000)];
  const chip = (steps) => CtGrid.layout(steps, { fold: false })[0].cells.find((c) => c.kind === "pps");
  assert.equal(chip(clean).verdict, "pass");
  const walk = chip([...clean, level(11000, { reason: "step resolution", detail: 98 })]);
  assert.equal(walk.verdict, "partial");
  assert.match(walk.title, /partial \(steps 100mV, not 20mV\)/);
  assert.match(chip([...clean, level(11000, { reason: "step resolution", detail: 0 })]).title, /\(steps ignored\)/);
  const avs = S("spr-avs", 15000, "pass", { pos: 2, pdo: 3248763456, reason: "step resolution", detail: 100 });
  assert.match(CtGrid.layout([avs], { fold: false })[0].cells[0].title, /steps 100mV, not 100mV/);
  const plus = S("qc3+", 9000, "pass", { reason: "step resolution", detail: 213 });   // user 2026-12-17: QC3+ in ~200 mV steps
  assert.match(CtGrid.layout([plus], { fold: false })[0].cells[0].title, /steps 210mV, not 20mV/);
  const flagged = chip([level(5000), level(21000, { reason: "transition check", detail: 3 })]);
  assert.equal(flagged.verdict, "partial");
  assert.match(flagged.title, /\(overshoot \+1\)/);
  // a failed level beside a caution: the chip is amber (some reached) with the fail's own reason, as the roll-up says for any mix
  assert.equal(chip([level(5000, { reason: "transition check", detail: 1 }), S("pps", 21000, "fail", { pos: 7, pdo, reason: "request failed" })]).verdict, "partial");
});

// The firmware's sweep chip (src/chargertest/result_layout.cpp sweep_row, 33ecb488): a sweep carrying the fold caution is amber at any depth.
// The wire rows carry no per-point error (no track_err), so the web grades by the fold flag alone: amber, never green, never red for the fold.
test("a deep sweep that folds back is an amber chip, not a green one", () => {
  const swp = (extra) => S("pps", 5000, "pass", { pos: 7, pdo: 3248763456, detail: 161, sweep: true, ...extra });
  const base = [S("pps", 5000, "pass", { pos: 7, pdo: 3248763456 }), S("pps", 21000, "pass", { pos: 7, pdo: 3248763456 })];
  const opts = { fold: false };
  const mark = (steps) => CtGrid.layout(steps, opts)[0].mark;
  assert.deepEqual(lines([...base, swp({ reason: "output folds back" })], opts), ["PD: PPS 5-21V/3.2A:partial"]);
  assert.equal(mark([...base, swp({ reason: "output folds back" })]), "partial");
  // The caution on any part of a split sweep (the part from 5 V up, the part below) colours the one chip.
  const low = S("pps", 5000, "pass", { pos: 7, pdo: 3248763456, detail: 161, sweep: true, reason: "output folds back" });
  assert.deepEqual(lines([...base, swp({}), low], opts), ["PD: PPS 5-21V/3.2A:partial"]);
  // No caution keeps the plain grade; a failed sweep stays red and a fold does not hide it.
  assert.deepEqual(lines([...base, swp({})], opts), ["PD: PPS 5-21V/3.2A:pass"]);
  assert.equal(mark([...base, swp({})]), "pass");
  const failed = [...base, S("pps", 5000, "fail", { pos: 7, pdo: 3248763456, detail: 161, sweep: true, reason: "output folds back" })];
  assert.deepEqual(lines(failed, opts), ["PD: PPS 5-21V/3.2A:fail"]);
  assert.equal(mark(failed), "fail");
});

// A PPS sweep split at 5 V is two steps (the part from 5 V up, the part below it, PdLow) in ONE range chip. The firmware reads the
// two together (sweep_row: Fail when either failed, Pending while either is pending, Skip only when every part skipped, amber when
// either carries the fold caution); the web must not take the verdict of the first part alone.
test("a split deep sweep is graded over both parts, a failure in the second half is red", () => {
  const part = (result, extra) => S("pps", 5000, result, { pos: 7, pdo: 3248763456, detail: 161, sweep: true, ...extra });
  const base = [S("pps", 5000, "pass", { pos: 7, pdo: 3248763456 }), S("pps", 21000, "pass", { pos: 7, pdo: 3248763456 })];
  const opts = { fold: false };
  const sweep = (...parts) => { const l = CtGrid.layout([...base, ...parts], opts)[0]; return fmt([l])[0] + " S:" + l.mark; };
  assert.equal(sweep(part("pass"), part("fail", { reason: "output folds back" })), "PD: PPS 5-21V/3.2A:fail S:fail");
  assert.equal(sweep(part("pass"), part("fail")), "PD: PPS 5-21V/3.2A:fail S:fail");
  assert.equal(sweep(part("fail"), part("pass")), "PD: PPS 5-21V/3.2A:fail S:fail");
  assert.equal(sweep(part("pass"), part("pending")), "PD: PPS 5-21V/3.2A:pending S:pending");
  assert.equal(sweep(part("pass"), part("running")), "PD: PPS 5-21V/3.2A:pending S:pending");
  assert.equal(sweep(part("skip", { reason: "cable" }), part("pass")), "PD: PPS 5-21V/3.2A:pass S:pass");
  assert.equal(sweep(part("pass"), part("pass", { reason: "output folds back" })), "PD: PPS 5-21V/3.2A:partial S:partial");
  assert.equal(sweep(part("pass"), part("pass")), "PD: PPS 5-21V/3.2A:pass S:pass");
  // The tooltip names the part that failed, not the first part.
  const cell = CtGrid.layout([...base, part("pass"), part("fail", { reason: "request failed" })], opts)[0].cells[0];
  assert.match(cell.title, /fail \(request failed\)/);
  // The running dot still sits on the one chip while the second part runs.
  const run = CtGrid.layout([...base, part("pass"), part("running")], { ...opts, live: true, current: 3 });
  assert.equal(run[0].cells[0].verdict, "running");
});

test("legacy levels roll the up and down steps into one cell; a ramp that stops fails its level", () => {
  const s = [S("qc3", 5000, "pass"), S("qc3", 9000, "pass"), S("qc3", 20000, "fail"), S("qc3", 9000, "pass", { cont: true })];
  assert.deepEqual(lines(s, { fold: false }), ["QC3: 5V:pass 9V:pass 20V:fail"]);
  const v = [S("vooc", 5000, "pass", { detail: 14 })];
  assert.deepEqual(lines(v, { fold: false }), ["VOOC: handshake ok:pass"]);
  const u = [S("ufcs", 9000, "pass", { pdo: (3000 / 50 << 25) | (3000 / 50 << 18) | (200 << 9) | 50 })];
  assert.deepEqual(lines(u, { fold: false }), ["UFCS: 9V/27W:pass"]);   // OEM watts: the volts x the mode's 3 A, claimed
});

test("more than five cells wrap onto a continuation line that repeats the label", () => {
  const s = [5, 6, 7, 8, 9, 10, 11].map((v) => S("qc3+", v * 1000, "pass"));
  assert.deepEqual(lines(s, { fold: false }), ["QC3+: 5V:pass 6V:pass 7V:pass 8V:pass 9V:pass", "QC3+: 10V:pass 11V:pass"]);
});

test("a long label takes a wider cell, so fewer fit on a line (the device's width rule)", () => {
  const s = [S("pps", 5000, "pass", { pos: 6, pdo: 3235656292 }), S("pps", 5000, "pass", { pos: 7, pdo: 3248763456 }),
             S("pps", 5000, "pass", { pos: 8, pdo: 0xc1a42164 })];
  // one range chip per APDO slot; the PPS chips share lines as wide as the widest ("3.3-21V": 60 px, two fit 153 px, three do not)
  const blk = CtGrid.layout(s, { fold: false });
  assert.equal(blk.length, 2);
  assert.deepEqual(blk.map((l) => l.label), ["PD", "PD"]);
  assert.deepEqual(blk.map((l) => l.cells.length), [2, 1]);
  assert.ok(blk.every((l) => l.cells.every((c) => c.kind === "pps" && /^[\d.]+-[\d.]+V$/.test(c.label)) && l.kind === "pps"), "every range line wears the badge, the chip reads the range");
  const many = [3, 4, 5, 6].map((v) => S("scp", v * 1000, "pass", { ma: 2250 }));
  // "4.5V" style labels stay narrow: the width rule only bites past 5 characters
  assert.equal(CtGrid.layout(many, { fold: false }).length, 1);
  const wide = [9, 10, 11, 12].map((v) => S("qc3+", v * 1000 + 500, "pass"));   // "9.5V" .. "12.5V": 5 glyphs wide -> 3 per line
  assert.equal(CtGrid.layout(wide, { fold: false }).length, 2);
  assert.deepEqual(CtGrid.layout(wide, { fold: false }).map((l) => l.cells.length), [3, 1]);
});

test("the running dot sits on the pending cell of the step under test; stopped runs lose it", () => {
  const s = [S("pd3x-fixed", 5000, "pass", { pos: 1, pdo: 0x1912c }), S("pd3x-fixed", 9000, "pending", { pos: 2, pdo: 0x2d12c }),
             S("pd3x-fixed", 12000, "pending", { pos: 3, pdo: 0x3c12c })];
  assert.deepEqual(lines(s, { fold: false, live: true, current: 1 }), ["PD: 5V/3A:pass 9V/3A:running 12V/3A:pending"]);
  assert.deepEqual(lines(s, { fold: false, live: false, current: 1 }), ["PD: 5V/3A:pass 9V/3A:pending 12V/3A:pending"]);
  assert.deepEqual(lines(s, { fold: false, stopped: true }), ["PD: 5V/3A:pass 9V/3A:stopped 12V/3A:stopped"]);
  // a probe step has a row of its own: the dot never lands on the fixed row
  const p = s.concat([S("pd3x-fixed", 20000, "pending", { pos: 5, pdo: 0x6412c, ma: 6000 })]);
  const got = lines(p, { fold: false, live: true, current: 3 });
  assert.equal(got[0], "PD: 5V/3A:pass 9V/3A:pending 12V/3A:pending");
  assert.equal(got[1], "-- Xiaomi: 120W:running");
});

test("revision rows are no grid rows", () => {
  const s = [S("pd3.1-revision", 0, "pass"), S("pd3x-fixed", 5000, "pass", { pos: 1, pdo: 0x1912c })];
  assert.deepEqual(lines(s, { fold: false }), ["PD: 5V/3A:pass"]);
});

test("a row's tooltip says why: the skip reason or the measured voltage", () => {
  const rows = CtGrid.layout(baseus(), { fold: false });
  const pps = rows.find((r) => r.kind === "pps" && r.cells[0].label === "5-11V");
  assert.match(pps.cells[0].title, /PPS 5-11V 5A/);
});

// ---- the PD block: one label, fixed levels first, then a chip per PPS / AVS range ----------------------------------------------
test("an EPR source: EPR levels are a line of their own under the EPR badge, a skipped EPR level or AVS range moves to Skipped, AVS is a range chip", () => {
  const apdo = 0xd230968c;
  const s = [S("pd3x-fixed", 5000, "pass", { pos: 1, pdo: 0x1912c }), S("pd3x-fixed", 20000, "pass", { pos: 5, pdo: 0x6412c }),
             S("epr", 28000, "pass", { pos: 6, pdo: 573940 }), S("epr", 36000, "skip", { pos: 7, pdo: 573940, reason: "over voltage cap", detail: 144 }),
             S("epr-avs", 15000, "pass", { pos: 8, pdo: apdo }), S("epr-avs", 28000, "pass", { pos: 8, pdo: apdo })];
  // one family, one line (user 2026-12-08): the EPR levels never share the PD line, as the Offers grid (PD 5-20V, EPR 28V 36V)
  assert.deepEqual(lines(s, { fold: true }), ["PD: 5V/3A:pass 20V/3A:pass", "EPR: 28V/5A:pass", "PD: AVS 15-28V/5A:pass", "Skipped: PD:none 36V/5A:skip"]);
  // the running grid keeps the skipped level (its reason is a tag, the steps page says it)
  assert.deepEqual(lines(s, { fold: false }), ["PD: 5V/3A:pass 20V/3A:pass", "EPR: 28V/5A:pass 36V/5A:skip", "PD: AVS 15-28V/5A:pass"]);
  // an EPR AVS range that was only skipped is listed on the PD block's "Skipped" line with its range
  const refused = s.slice(0, 4).concat([S("epr-avs", 15000, "skip", { pos: 8, pdo: apdo, reason: "EPR entry refused" })]);
  assert.deepEqual(lines(refused, { fold: true }), ["PD: 5V/3A:pass 20V/3A:pass", "EPR: 28V/5A:pass", "Skipped: PD:none 36V/5A:skip", "Skipped: PD:none EAVS 15-28V/5A:skip"]);
  // the tooltip names the kind
  assert.match(CtGrid.layout(s, { fold: true })[2].cells[0].title, /^AVS 15-28V 5A: pass/);
  // the offer-kind badges: PD, EPR, and the range chip's kind word (an EPR AVS reads AVS)
  const lay = CtGrid.layout(s, { fold: true });
  assert.deepEqual([lay[0].kind, lay[1].kind, lay[2].kind, lay[2].cells[0].kind], ["pd", "epr", "avs", "avs"]);
  const html = K2Kit.resultGridHtml(lay);
  assert.match(html, /class="k-rg-label"><b class="k-kb k-kb-pd">PD<\/b><\/div>/);
  assert.match(html, /<div class="k-rg-row( k-two)?"><div class="k-rg-label"><b class="k-kb k-kb-epr">EPR<\/b><\/div>/, "the EPR line: its own badge and rule, no k-rg-cont");
  assert.match(html, /class="k-rg-label"><b class="k-kb k-kb-avs">AVS<\/b><\/div><div class="k-rg-cells"[^>]*><div [^>]*><span class="k-vl">15-28V<\/span>/, "the strip names the kind, the chip reads the range");
  assert.match(html, /aria-label="AVS 15-28V pass"/, "the word stays in the accessible name");
});

test("a source with no PD says it once: No reply (offered nothing) or Skipped (never ran)", () => {
  const none = [S("pd2-fixed", 0, "skip", { reason: NOOFFER }), S("epr", 0, "skip", { reason: NOOFFER }), S("pps", 0, "skip", { reason: NOOFFER })];
  assert.deepEqual(lines(none, { fold: true }), ["No reply: PD:none"]);
  const idle = [S("pd3x-fixed", 0, "skip", { reason: "no contract" }), S("pps", 0, "skip", { reason: "no contract" })];
  assert.deepEqual(lines(idle, { fold: true }), ["Skipped: PD:none"]);
});

test("a PD2.0 fixed-only source is one row of volt chips", () => {
  const s = [5, 9, 12].map((v, i) => S("pd2-fixed", v * 1000, "pass", { pos: i + 1, pdo: (v * 20 << 10) | 150 })).concat([S("epr", 0, "skip", { reason: NOOFFER })]);
  assert.deepEqual(lines(s, { fold: true }), ["PD: 5V/1.5A:pass 9V/1.5A:pass 12V/1.5A:pass", "None: EPR:none"]);
});

test("the Deep checks: Cable, D+/D-, Switch rows before the folded ones (result_layout.cpp emit_deep, test_deep_check_rows)", () => {
  const s = [5, 9].map((v, i) => S("pd2-fixed", v * 1000, "pass", { pos: i + 1, pdo: (v * 20 << 10) | 150 })).concat([S("epr", 0, "skip", { reason: NOOFFER })]);
  const deep = { divider: 4, switching: 1, sw_unit: 3, cable: [{ st: 2, epr: false, top_ma: 0, fp: 0 }, { st: 1, epr: false, top_ma: 3250, fp: 1 },
    { st: 1, epr: true, top_ma: 5000, fp: 2 }] };
  assert.deepEqual(lines(s, { fold: true, deep: deep, pdp_w: 100 }), ["PD: 5V/1.5A:pass 9V/1.5A:pass", "Cable: skip/none:skip 3.25A/3A:partial 5A/EPR:none",
    "D+/D-: Apple 2.4A:none", "Switch: PD:pass QC3:pass PD:pass", "None: EPR:none"]);
  const t = CtGrid.layout(s, { fold: true, deep: deep, pdp_w: 100 })[1].cells.map((c) => c.title);
  assert.deepEqual(t, ["no e-marker: e-marker answered", "3A cable: 3.25A max", "5A EPR cable: 5A max, EPR"]);
  deep.switching = 2;
  assert.equal(lines(s, { fold: true, deep: deep })[3], "Switch: PD:pass QC3:pass no PD:partial");
  assert.deepEqual(lines(s, { fold: true }), ["PD: 5V/1.5A:pass 9V/1.5A:pass", "None: EPR:none"]);
});

test("the running dot lands on the range chip of the step under test", () => {
  const s = [S("pd3x-fixed", 5000, "pass", { pos: 1, pdo: 0x1912c }),
             S("pps", 5000, "pending", { pos: 6, pdo: 3235656292 }), S("pps", 11000, "pending", { pos: 6, pdo: 3235656292 }),
             S("pps", 5000, "pending", { pos: 7, pdo: 3248763456 })];
  assert.deepEqual(lines(s, { fold: false, live: true, current: 3 }), ["PD: 5V/3A:pass", "PD: PPS 5-11V/5A:pending PPS 5-21V/3.2A:running"]);
  assert.deepEqual(lines(s, { fold: false, live: true, current: 1 })[1], "PD: PPS 5-11V/5A:running PPS 5-21V/3.2A:pending");
  // a sweep step under test: the dot on its APDO's chip (the sweep is no row of its own)
  const sw = s.concat([S("pps", 5000, "pending", { pos: 7, pdo: 3248763456, detail: 161, sweep: true })]);
  assert.deepEqual(lines(sw, { fold: false, live: true, current: 4 })[1], "PD: PPS 5-11V/5A:pending PPS 5-21V/3.2A:running");
});

// ---- the kit ---------------------------------------------------------------------------------------------------------------
test("bracket runs: one per run of equal current, none where the current is empty", () => {
  const c = (l, cur) => ({ verdict: "pass", label: l, current: cur });
  assert.deepEqual(K2Kit.bracketRuns([c("5V", "3A"), c("9V", "3A"), c("12V", "3A"), c("15V", "3A"), c("20V", "3.25A")]),
    [{ from: 0, to: 3, text: "3A" }, { from: 4, to: 4, text: "3.25A" }]);
  assert.deepEqual(K2Kit.bracketRuns([c("QC2", ""), c("9V", undefined)]), []);
  assert.deepEqual(K2Kit.bracketRuns([c("5V", "3A"), c("9V", ""), c("12V", "3A")]),
    [{ from: 0, to: 0, text: "3A" }, { from: 2, to: 2, text: "3A" }]);
});

test("the grid html: label column, device verdict classes, brackets, rules, escaping", () => {
  const html = K2Kit.resultGridHtml([
    { label: "PD3.x", cells: [{ verdict: "pass", label: "5V", current: "3A" }, { verdict: "fail", label: "9V", current: "3A" },
                              { verdict: "skip", label: "12V", current: "3A" }, { verdict: "running", label: "15V", current: "3A" }] },
    { label: "QC3", section: true, cells: [{ verdict: "none", label: "<b>x</b>" }, { verdict: "stopped", label: "9V" },
                                         { verdict: "partial", label: "5-21V", current: "5A" }, { verdict: "pending", label: "5V" }] },
  ]);
  for (const k of ["k-pass", "k-fail", "k-skip", "k-running", "k-none", "k-stopped", "k-partial", "k-pending"])
    assert.ok(html.includes("k-vc " + k), k);
  assert.match(html, /class="k-rg-label">PD3\.x</);
  assert.match(html, /k-rg-row k-rg-sec/);
  assert.equal((html.match(/k-rg-row k-rg-sec/g) || []).length, 1);
  assert.ok(!/class="[^"]*\bk-sec\b/.test(html), "the row never wears the page's .k-sec section box");
  // a label-less line continues its unit: no rule above it; a labelled line never does
  const two = K2Kit.resultGridHtml([{ label: "UFCS", cells: [{ verdict: "pass", label: "5V" }] }, { label: "", cells: [{ verdict: "pass", label: "11V" }] }]);
  assert.equal((two.match(/k-rg-cont/g) || []).length, 1);
  assert.match(two, /k-rg-row k-rg-cont"><div class="k-rg-label"><\/div>/);
  // a PD block's wrap keeps its badge and joins it; a range line (a kind cell) under it keeps its own rule
  const pd = K2Kit.resultGridHtml([{ label: "PD", kind: "pd", cells: [{ verdict: "pass", label: "5V" }] }, { label: "", kind: "pd", cells: [{ verdict: "pass", label: "28V" }] },
    { label: "", kind: "pps", cells: [{ verdict: "pass", kind: "pps", label: "5-11V" }] }]);
  assert.equal((pd.match(/k-rg-cont/g) || []).length, 1);
  assert.match(html, /class="k-br"[^>]*>3A</);                // one bracket under the four 3 A cells
  assert.equal((html.match(/class="k-br"/g) || []).length, 2);  // the PD3.x run and the 5 A of the partial chip
  assert.ok(!html.includes("<b>x</b>") && html.includes("&lt;b&gt;x&lt;/b&gt;"));
  assert.match(html, /aria-label="9V fail"/);
  assert.ok(!html.includes("</script>"));
});

test("a strike is on the volts text only; a running cell carries a dot element, never an animation", () => {
  const html = K2Kit.verdictCellHtml({ verdict: "skip", label: "12V", current: "3A" });
  assert.match(html, /class="k-vl">12V</);
  const run = K2Kit.verdictCellHtml({ verdict: "running", label: "9V" });
  assert.match(run, /k-vc k-running/);
  const css = readFileSync(path.join(root, "tools/web/k2kit.css"), "utf8");
  // the one animation is the busy bar's sweep (the Busy block at the end); cells and everything else stay still
  const busyAt = css.indexOf("/* Busy:");
  assert.ok(busyAt > 0, "the Busy block is present");
  assert.ok(!/animation|blink|@keyframes/.test(css.slice(0, busyAt)));
  assert.deepEqual(css.slice(busyAt).match(/@keyframes [\w-]+/g), ["@keyframes k-bz-sweep"]);
  for (const tok of ["--k-ok", "--k-ok-t", "--k-error", "--k-caution", "--k-dim", "--k-faint", "--k-rule", "--k-focus"])
    assert.equal(css.split(tok + ":").length - 1, 1, tok + " is defined once (Classic only)");
});

// ---- the embeds in k2.html (make web-sync) ------------------------------------------------------------------------------------
test("k2.html embeds the kit and the grid layout byte for byte", () => {
  const html = readFileSync(path.join(root, "tools/web/k2.html"), "utf8");
  for (const [tag, id, file] of [["script", "k2kit", "k2kit.js"], ["script", "ctgrid", "ctgrid.js"], ["style", "k2kit", "k2kit.css"]]) {
    const m = html.match(new RegExp(`<${tag} id="${id}">\\n([\\s\\S]*?)</${tag}>`));
    assert.ok(m, `k2.html has no <${tag} id="${id}"> block`);
    assert.equal(m[1], readFileSync(path.join(root, "tools/web", file), "utf8"), file + ": run make web-sync");
  }
});


// ---- the PD spec section joins the grid below the unit rows -----------------------------------------------------------------
test("the spec section is one wide cell per check, with rules above the family blocks", () => {
  const P = require("../tools/web/k2proto.js");
  const fx = JSON.parse(readFileSync(path.join(root, "tests/fixtures/ct_spec_section.json"), "utf8"));
  const sp = P.decodeChargerSpecSection(Uint8Array.from(Buffer.from(fx.wire, "hex")));
  const out = CtGrid.layout([], { spec: sp });
  assert.equal(out.length, 32);
  assert.deepEqual(out.filter((l) => l.section).map((l) => l.label), ["Accept", "PPS mon", "AVS mon", "Src rst"]);
  const cell = (i) => out[i].cells[0];
  assert.equal(out[0].cells.length, 1);
  assert.deepEqual([cell(0).verdict, cell(0).label], ["pass", "2.5 ms"]);
  assert.deepEqual([cell(1).verdict, cell(1).label], ["fail", "40.0 ms, 3 fail"]);
  assert.deepEqual([cell(2).verdict, cell(2).label], ["skip", "no PPS"]);
  assert.deepEqual([cell(3).verdict, cell(3).label], ["none", "1.200 V"]);
  assert.deepEqual([cell(5).verdict, cell(5).label], ["pending", ""]);
  assert.deepEqual([out[27].label, cell(27).verdict, cell(27).label], ["PDO ord", "fail", "AVS after PPS"]);   // the finding in words
  assert.ok(out.every((l) => l.label.length <= 8));
  assert.ok(!/limit/.test(cell(0).title));   // the first form alone: no limit in the title
  // with the detail form (the device kept limit, count and place): the title carries them
  const full = P.decodeChargerSpecSection(Uint8Array.from(Buffer.from(fx.wire, "hex")), Uint8Array.from(Buffer.from(fx.detail, "hex")));
  const withDetail = CtGrid.layout([], { spec: full });
  assert.match(withDetail[0].cells[0].title, /limit <= 25\.0 ms · 12 measured · PDO 2 to 3/);
  assert.match(withDetail[1].cells[0].title, /limit <= 25\.0 ms · 300 measured/);
  assert.equal(withDetail[2].cells[0].title.includes("limit"), false);   // a skipped check keeps none
  // no section, a section that did not begin: no rows
  assert.deepEqual(CtGrid.layout([], {}), []);
  assert.deepEqual(CtGrid.specLines({ end: "not run", cells: [] }), []);
});

// Layout B (src/ui/ui_charger_test.cpp, a finished Deep run with its spec stage): a range line reads "PPS | 5-21V 3.2A | shape", the kind as
// its label and each range's spec word in a cell right after its chip (the APDOs of one kind share the line), a rule above the block's first range line; a split kind's merged spec block
// leaves the check lines (its range lines carry it). While running, or with no spec stage, the range chip keeps its kind word.
test("layout B: each range line carries its spec word, and a split kind's merged block leaves the spec lines", () => {
  const P = require("../tools/web/k2proto.js");
  const fx = JSON.parse(readFileSync(path.join(root, "tests/fixtures/ct_spec_section.json"), "utf8"));
  const steps = [S("pd3x-fixed", 5000, "pass", { pos: 1, pdo: 0x0001912C }), S("pd3x-fixed", 9000, "pass", { pos: 2, pdo: 0x0002D12C }),
    S("pps", 5000, "pass", { pos: 5, pdo: 3248763456 }), S("pps", 21000, "pass", { pos: 5, pdo: 3248763456 }),
    S("spr-avs", 15000, "pass", { pos: 6, pdo: 3248763456 }), S("spr-avs", 15000, "pass", { pos: 9, pdo: 3248763456 })];
  const sp = P.decodeChargerSpecSection(Uint8Array.from(Buffer.from(fx.wire, "hex")));
  sp.split = { pps: true, avs: false };
  sp.ranges = [{ pos: 5, kind: "pps", tone: "fail", word: "shape", cells: [] }, { pos: 6, kind: "avs", tone: "caution", word: "timing", cells: [] },
               { pos: 9, kind: "avs", tone: "pass", word: "spec", cells: [] }];
  const got = lines(steps, { spec: sp });
  assert.deepEqual(got.slice(0, 3), ["PD: 5V/3A:pass 9V/3A:pass", "-- PPS: 5-21V/3.2A:pass shape:fail",
                                     "AVS: 5-21V/3.2A:pass timing:partial 5-21V/3.2A:pass spec:pass"]);
  const checks = got.slice(3);
  assert.equal(checks.length, 32 - 10);                                   // the PPS block (10 checks) left with the split
  assert.ok(!checks.some((l) => /PPS mon|PPS lvl|PPS trk/.test(l)));
  assert.ok(checks.some((l) => /^-- AVS mon:/.test(l)));
  // a range with no spec cells of its own: "-", no fill
  const none = lines(steps.slice(0, 4), { spec: Object.assign({}, sp, { ranges: [] }) });
  assert.equal(none[1], "-- PPS: 5-21V/3.2A:pass -:none");
  // running (live) or no spec stage: the plain chip
  assert.equal(lines(steps.slice(0, 4), { spec: sp, live: true })[1], "PD: PPS 5-21V/3.2A:pass");
  assert.equal(lines(steps.slice(0, 4), {})[1], "PD: PPS 5-21V/3.2A:pass");
  assert.equal(lines(steps.slice(0, 4), { spec: { end: "not run", cells: [] } })[1], "PD: PPS 5-21V/3.2A:pass");
  // the kit draws it: the bracket under the chip only, the word as a verdict cell of its own
  const html = K2Kit.resultGridHtml([CtGrid.layout(steps, { spec: sp })[1]]);
  assert.match(html, /class="k-rg-label"><b class="k-kb k-kb-pps">PPS<\/b></, "the kind label is its offer-kind badge");
  assert.match(html, /class="k-br" style="grid-column:1 \/ 2">3\.2A</);
  assert.equal((html.match(/class="k-br"/g) || []).length, 1);
  assert.match(html, /k-vc k-fail[^>]*grid-column:2/);
  assert.match(html, /aria-label="shape fail"/);
});

// ---- OEM levels by their watts: the golden vectors shared with the firmware and tools/oem_watts.py ----------------------
test("OEM watts match tests/fixtures/oem_watts.txt", () => {
  let labels = 0, claims = 0;
  for (const line of readFileSync(path.join(root, "tests/fixtures/oem_watts.txt"), "utf8").split("\n")) {
    if (!line.trim() || line.trim().startsWith("#")) continue;
    const f = line.split("|").map((x) => x.trim());
    if (f[0] === "label") { assert.equal(CtGrid.oemLabel(f[1], +f[2]), f[3], line); labels++; }
    if (f[0] === "claim") {
      const level = { word: "X", w: +f[4], ceiling: f[5] === "y" };
      assert.equal(CtGrid.oemClaim(level, { end: f[1], vmax_mv: +f[2], word: parseInt(f[3], 16) }), f[6], line);
      claims++;
    }
  }
  assert.ok(labels >= 10 && claims >= 12);
});

test("the level table matches the firmware's", () => {
  const src = readFileSync(path.join(root, "include/k2/chargertest/oem_watts.hpp"), "utf8");
  for (const l of CtGrid.OEM_LEVELS) assert.ok(src.includes(`{Family::Vooc, "${l.word}", ${l.mv}, ${l.ma}, ${l.w}, ${l.ceiling}},`), l.word + l.w);
});

test("VOOC-family cells name the unit, never a 5V level (result_layout legacy_row)", () => {
  const fam = ["vooc", "svooc", "svooc65"].map((p) => S(p, 5000, "pending"));
  assert.deepEqual(lines(fam, { fold: false }), ["VOOC: VOOC:pending", "SVOOC: SVOOC:pending", "SVOOC65: SVOOC65:pending"]);
});
test("the finished grid reads the VOOC family as watts levels", () => {
  const fam = ["vooc", "svooc", "svooc65"].map((p) => S(p, 5000, "pass", { detail: 15 }));
  // Medium: the detection alone, every level not tested (struck)
  assert.deepEqual(lines(fam, { fold: true, oemWatts: true }),
    ["VOOC: detected:pass", "Skipped: VOOC:none 20W:skip", "Skipped: SVOOC:none 50W:skip 65W:skip", "Skipped: SVOOC:none 100W:skip 120W:skip"]);
  // Deep, the hardware ceiling: 0x06D under 11.02 V = 120 W claimed
  const sv = { end: "stopped", word: 0x06D, vmax_mv: 11020 };
  assert.deepEqual(lines(fam, { fold: true, oemWatts: true, svooc: sv }),
    ["VOOC: detected:pass", "SVOOC: 50W:pass 65W:pass 100W:pass 120W:pass", "Skipped: VOOC:none 20W:skip"]);
  // 69 W: the levels above it not reached
  assert.deepEqual(lines(fam, { fold: true, oemWatts: true, svooc: { end: "judged", word: 0x03F, vmax_mv: 11000 } })[1],
    "SVOOC: 50W:pass 65W:pass 100W:none 120W:none");
  const cell = CtGrid.layout(fam, { fold: true, oemWatts: true, svooc: sv })[1].cells[3];
  assert.equal(cell.title, "SVOOC 120W: claimed (no load)");
  // without the option (the Running grid): the plan's unit rows
  assert.equal(lines(fam, { fold: false }).length, 3);
});

test("a VOOC family that was skipped as 'no answer' folds as No reply, not Skipped", () => {
  const row = (alg) => ({ ...S(alg, 5000, "skip", { reason: "request failed", detail: 13 }), detail_reason: "no answer" });
  const got = lines([row("vooc"), row("svooc"), row("svooc65"), S("fcp", 5000, "fail")], { fold: true, oemWatts: true });
  assert.ok(got.some((l) => l === "No reply: FCP:none VOOC:none"), got.join(" | "));
  assert.ok(!got.some((l) => /^Skipped/.test(l)), got.join(" | "));
});

test("units skipped on open D+/D- fold as one No D+/D- word, not Skipped or No reply", () => {
  const open = (alg, mv) => S(alg, mv, "skip", { reason: "D+/D- open: flip or data cable" });
  const got = lines([open("qc2", 5000), open("qc3", 5000), open("ufcs", 5000), S("fcp", 5000, "pass")], { fold: true });
  assert.ok(got.some((l) => /^No D\+\/D-: .*QC2/.test(l) && /UFCS/.test(l)), got.join(" | "));
  assert.ok(!got.some((l) => /^(Skipped|No reply)/.test(l)), got.join(" | "));
  // the Running grid (no fold): the unit's own row says the cause
  const run = lines([open("qc2", 5000)], { fold: false });
  assert.ok(run.some((l) => /No D\+\/D-/.test(l)), run.join(" | "));
});

test("a silent VIVO / UFCS / AFC unit (skipped, no first answer) folds as No reply; a heard one stays a fail row", () => {
  const row = (alg, mv, detail_reason) => ({ ...S(alg, mv, "skip", { reason: "request failed", detail: 7 }), detail_reason });
  const got = lines([row("vivo", 5000, "no response"), row("vivo", 9000, "no response"), row("afc", 5000, "unsupported"), S("fcp", 5000, "fail")], { fold: true });
  assert.ok(got.some((l) => /^No reply: .*VIVO/.test(l) && /AFC/.test(l)), got.join(" | "));
  assert.ok(!got.some((l) => /^Skipped/.test(l)), got.join(" | "));
  const heard = lines([S("vivo", 5000, "pass"), { ...S("vivo", 9000, "fail", { reason: "request failed", detail: 7 }), detail_reason: "no response" }], { fold: true });
  assert.ok(!heard.some((l) => /^No reply/.test(l)), heard.join(" | "));
});

test("a silent QC2 / QC3 / QC3+ / UFCS unit (no first handshake) folds as No reply; a heard one stays a fail row", () => {
  const row = (alg, mv) => ({ ...S(alg, mv, "skip", { reason: "request failed", detail: 6 }), detail_reason: "no handshake" });
  const got = lines([row("qc2", 5000), row("qc2", 9000), row("qc2b", 5000), row("qc3", 5000), row("qc3+", 5000), row("ufcs", 5000), S("fcp", 5000, "fail")], { fold: true });
  const nr = got.filter((l) => /^No reply: /.test(l) || !/^[A-Z][a-z]+:/.test(l)).join(" ");   // the chip list wraps
  for (const w of ["QC2:", "QC2B:", "QC3:", "QC3+:", "UFCS:"]) assert.ok(nr.includes(w), got.join(" | "));
  assert.ok(got.some((l) => /^No reply: /.test(l)), got.join(" | "));
  assert.ok(!got.some((l) => /^Skipped/.test(l)), got.join(" | "));
  const heard = lines([S("qc2", 5000, "pass"), { ...S("qc2", 9000, "fail", { reason: "request failed", detail: 6 }), detail_reason: "no handshake" }], { fold: true });
  assert.ok(!heard.some((l) => /^No reply/.test(l)), heard.join(" | "));
});

test("a VOOC family that never answered folds as one word", () => {
  const fam = [S("vooc", 5000, "fail", { detail: 13 }), S("svooc", 5000, "skip", { reason: "request failed" }),
               S("svooc65", 5000, "skip", { reason: "request failed" }), S("fcp", 5000, "fail")];
  const got = lines(fam, { fold: true, oemWatts: true });
  assert.ok(got.some((l) => l === "No reply: FCP:none VOOC:none"), got.join(" | "));
  assert.ok(!got.some((l) => l.includes("SVOOC")), got.join(" | "));
});

// The engine's own words ride a skipped sibling too (the family shares the first row's detail): the title says "no answer",
// never the bare reason "request failed" the unit never produced itself.
test("a skipped VOOC sibling reads the first row's detail, not 'request failed'", () => {
  const nl = { detail_reason: "no answer" };
  const row = (alg, res) => ({ ...S(alg, 5000, res, { reason: REQ, detail: 13 }), detail_reason: nl.detail_reason });
  const fam = [row("vooc", "fail"), row("svooc", "skip"), row("svooc65", "skip")];
  const cells = CtGrid.layout(fam, { fold: false }).flatMap((r) => r.cells);
  assert.equal(cells.length, 3);
  for (const c of cells) assert.ok(c.title.includes("no answer") && !c.title.includes("request failed"), c.title);
  // a plain skip with no engine detail keeps its reason
  const plain = CtGrid.layout([S("pps", 8000, "skip", { pos: 6, pdo: 3235656292, reason: REQ })], { fold: false })[0].cells[0];
  assert.match(plain.title, /request failed/);
});

test("a PD sweep row names its part of the APDO, split at 5 V (step_label.cpp, ctsweep::part_range)", () => {
  const pps = 3248759140;   // PPS 3.3-21V 5A
  assert.equal(CtGrid.stepLabel(S("pps", 3300, "pending", { pos: 7, pdo: pps, sweep: true })), "PPS 3.3-4.9V");
  assert.equal(CtGrid.stepLabel(S("pps", 5000, "pending", { pos: 7, pdo: pps, sweep: true })), "PPS 5-21V");
  assert.equal(CtGrid.stepLabel(S("pps", 5000, "pending", { pos: 6, pdo: 3235656292, sweep: true })), "PPS 5-11V", "an APDO from 5 V: one part");
  assert.equal(CtGrid.stepLabel(S("spr-avs", 9000, "pending", { pos: 6, pdo: 0xE00001F4, sweep: true, avs: true })), "AVS 9-20V");
});

test("the SCP sweep row names its range, 'SCP sweep' before the limits are read (step_label.cpp)", () => {
  const row = { protocol: "scp", target_mv: 11000, request_ma: 3000, detail: 161, raw_pdo: (12000 * 65536 + 4500) };
  assert.equal(CtGrid.stepLabel(row), "SCP 4.5-12V");
  assert.equal(CtGrid.stepLabel({ ...row, raw_pdo: 0 }), "SCP sweep");
  assert.equal(CtGrid.stepLabel({ ...row, detail: 0, sweep: true }), "SCP 4.5-12V", "newer firmware: the row's sweep flag");
});

test("the SCP sweep is a mark on the SCP label: no cell, the label's tone, the level chips unchanged (result_layout scp_sweep_mark)", () => {
  const run = (res, o = {}) => [S("scp", 5000, "pass"), S("scp", 10000, "pass", { ma: 2250 }), S("scp", 11000, "fail"),
    S("scp", 11000, res, { sweep: true, detail: 71, pdo: 11000 * 65536 + 4500, ma: 3000, reason: o.reason }), S("scp", 5000, "pass")];
  for (const [res, mark] of [["pass", "pass"], ["fail", "fail"], ["pending", "pending"], ["skip", undefined]]) {
    const g = CtGrid.layout(run(res, res === "skip" ? { reason: REQ } : {}), { fold: false });
    const scp = g.find((l) => l.label === "SCP");
    assert.equal(fmt([scp])[0], "SCP: 5V:pass 10V/22.5W:pass 11V:fail", res);
    assert.equal(scp.mark, mark, res);
  }
  // Q3 b (user 2026-12-17): a 10 V row at another current is a chip of its own (result_layout same_level)
  const hi = [S("scp", 5000, "pass"), S("scp", 10000, "pass", { ma: 2250 }), S("scp", 10000, "pass", { ma: 4500 }), S("scp", 11000, "pass", { ma: 4050 })];
  assert.equal(fmt([CtGrid.layout(hi, { fold: false }).find((l) => l.label === "SCP")])[0], "SCP: 5V:pass 10V/22.5W:pass 10V/45W:pass 11V/44.6W:pass");
  const live = CtGrid.layout(run("running").map((r, i) => ({ ...r, index: i, result: i === 4 ? "pending" : r.result })), { live: true, current: 3 });
  const lit = live.flatMap((l) => l.cells).filter((c) => c.verdict === "running");
  assert.deepEqual(lit.map((c) => c.label), ["5V"], "the dot rests on the closing 5V cell while the sweep runs");
  const html = K2Kit.resultGridHtml([{ label: "SCP", mark: "fail", cells: [] }]);
  assert.match(html, /class="k-rg-label">SCP<span class="k-rg-s k-mk-fail">\+Sweep<\/span><\/div>/);
});

test("the QC3 and UFCS deep sweeps mark their label like SCP: no chip, the sweep's tone (result_layout fc_sweep_mark)", () => {
  const s = [S("qc3", 5000, "pass"), S("qc3", 9000, "pass"), S("qc3", 12000, "pass"), S("qc3", 9000, "pass"),
    S("qc3", 3600, "fail", { sweep: true, detail: 0, pdo: 12000 * 65536 + 3600 }), S("qc3", 5000, "pass")];
  const g = CtGrid.layout(s, { fold: false });
  const q = g.find((l) => l.label === "QC3");
  assert.equal(fmt([q])[0], "QC3: 5V:pass 9V:pass 12V:pass");
  assert.equal(q.mark, "fail");
  const skipped = s.map((r, i) => (i === 4 ? { ...r, result: "skip", reason: REQ } : r));
  assert.equal(CtGrid.layout(skipped, { fold: false }).find((l) => l.label === "QC3").mark, undefined, "a skipped sweep leaves no mark");
  // a QC3 charger with a floor (user 2026-12-15): the sweep ran from it and passed, a caution mark, the range from the floor
  const floored = s.map((r, i) => (i === 4 ? { ...r, result: "pass", reason: "floor above QC3 min", target_mv: 5000, pdo: 12000 * 65536 + 5000 } : r));
  assert.equal(CtGrid.layout(floored, { fold: false }).find((l) => l.label === "QC3").mark, "partial");
  assert.equal(CtGrid.stepLabel({ protocol: "qc3", target_mv: 5000, detail: 0, sweep: true, raw_pdo: 12000 * 65536 + 5000 }), "QC3 5-12V");
  // a QC3 sweep that stopped below its top (user 2026-12-29): a pass with "capped below target", a caution mark
  const short = s.map((r, i) => (i === 4 ? { ...r, result: "pass", reason: "capped below target", target_mv: 9000, measured_mv: 8950 } : r));
  const ql = CtGrid.layout(short, { fold: false }).find((l) => l.label === "QC3");
  assert.equal(ql.mark, "partial");
  assert.equal(CtGrid.cautionText({ result: "pass", reason: "capped below target", measured_mv: 13560, pdo: 20000 * 65536 + 3600 }),
    "top 13.6V (QC3 allows 20V)");
  // an SCP sweep whose first point taken lay above the listed min (user 2026-12-17): a caution, the range from that point
  const scp = [S("scp", 5000, "pass"), S("scp", 20000, "pass", { sweep: true, detail: 0, reason: "floor above SCP min", pdo: 20000 * 65536 + 4000 }), S("scp", 5000, "pass")];
  const sl = CtGrid.layout(scp, { fold: false }).find((l) => l.label === "SCP");
  assert.equal(sl.mark, "partial");
  const u = [S("ufcs", 5000, "pass"), S("ufcs", 3600, "pass", { sweep: true, detail: 0, pdo: 11000 * 65536 + 3600 }), S("ufcs", 5000, "pass")];
  assert.equal(CtGrid.layout(u, { fold: false }).find((l) => l.label === "UFCS").mark, "pass");
  const card = s.map((r, i) => (i === 4 ? { ...r, sweep: undefined, detail: 161 } : r));   // a card's steps: the marker in the detail
  assert.equal(CtGrid.layout(card, { fold: false }).find((l) => l.label === "QC3").mark, "fail");
  assert.equal(CtGrid.stepLabel({ protocol: "qc3", target_mv: 3600, detail: 0, sweep: true, raw_pdo: 12000 * 65536 + 3600 }), "QC3 3.6-12V");
  assert.equal(CtGrid.stepLabel({ protocol: "ufcs", target_mv: 5000, detail: 161, raw_pdo: 0 }), "UFCS sweep");
  // while it runs the dot rests on the closing 5V cell, never on the first pending chip (as the K2)
  const live = CtGrid.layout(s.map((r, i) => ({ ...r, index: i, result: i >= 4 ? "pending" : r.result })), { live: true, current: 4 });
  assert.deepEqual(live.flatMap((l) => l.cells).filter((c) => c.verdict === "running").map((c) => c.label), ["5V"]);
});

test("SCP and UFCS chips read the level's claimed watts", () => {
  const s = [S("scp", 5000, "pass"), S("scp", 10000, "pass", { ma: 2250 })];
  assert.deepEqual(lines(s, { fold: false }), ["SCP: 5V:pass 10V/22.5W:pass"]);
  assert.equal(CtGrid.oemWatts(110250), "110W");
});

test("Light run: advertised PD/PPS/AVS steps roll up as pass, not skip; a level not asked is skipped", () => {
  const light = [
    S("pd3x-fixed", 5000, "skip", { pos: 1, pdo: 0x0A01912C, reason: "advertised" }),
    S("pd3x-fixed", 9000, "skip", { pos: 2, pdo: 0x0002D12C, reason: "advertised" }),
    S("pps", 5000, "skip", { pos: 6, pdo: 0xC8DC3264, reason: "advertised" }),
    S("spr-avs", 15000, "skip", { pos: 7, pdo: 0xD001C12C, reason: "advertised" }),
    S("xiaomi-auth", 0, "skip", { reason: "light run: not asked" }),
  ];
  const got = lines(light, { fold: true });
  assert.ok(got.some((l) => l.includes("5V/3A:pass") && l.includes("9V/3A:pass")), got.join(" | "));
  assert.ok(got.some((l) => l.includes("PPS 5-11V/5A:pass")), got.join(" | "));
  assert.ok(got.some((l) => /AVS .*:pass/.test(l)), got.join(" | "));
  assert.ok(got.some((l) => l.includes("xiaomi-auth:none")), got.join(" | "));
  // only a PD offer wears the pass look (result_layout.cpp advertised: group == Pd): an SCP level a Light run lists is skipped
  const scp = lines([S("scp", 10000, "skip", { reason: "advertised" })], { fold: true });
  assert.ok(!scp.some((l) => /:pass/.test(l)), scp.join(" | "));
  const t = CtGrid.tallyOf(light.concat([S("scp", 10000, "skip", { reason: "advertised" }), S("pd3x-fixed", 5000, "pass", { pos: 1, pdo: 0x0A01912C }),
                                    S("qc2", 9000, "skip", { reason: "request failed" })]));
  assert.deepEqual([t.pass, t.fail, t.adv, t.noted, t.skip], [1, 0, 4, 6, 3]);   // skipped: the auth chain, the SCP level, QC2
  assert.equal(CtGrid.tallyText(t), "1 pass · 0 fail · 4 listed · 3 skip");
});

// User 2026-12-23: a level that was not run is Skipped. It leaves its family's row and is listed on a "Skipped" line of the family;
// the watts stay with it; the head counts the skipped steps, not the entries of those lines; a PD offer a Light run listed stays green.
test("a finished grid moves the levels nobody ran to their family's Skipped line", () => {
  const asked = { reason: "light run: not asked" };
  const run = [
    S("pd3x-fixed", 5000, "pass", { pos: 1, pdo: 0x0A01912C }), S("pd3x-fixed", 9000, "skip", { pos: 2, pdo: 0x0002D12C, reason: "advertised" }),
    S("qc3", 5000, "pass"), S("qc3", 9000, "skip", asked), S("qc3", 12000, "skip", asked), S("qc3", 9000, "skip", asked),
    S("qc3b", 20000, "skip", asked), S("qc3b", 5000, "skip", asked),
    S("scp", 5000, "pass"), S("scp", 10000, "skip", { reason: "advertised", ma: 2250 }),
    S("vivo", 5000, "pass", { detail: 15 }), S("vivo", 9000, "skip", asked),
  ];
  for (const fold of [true, false]) {
    const got = lines(run, { fold, split: true }).map((l) => l.replace("-- ", ""));
    assert.deepEqual(got, ["PD: 5V/3A:pass 9V/3A:pass", "QC3: 5V:pass", "SCP: 5V:pass", "VIVO: detected:pass",
      "Skipped: QC3:none 9V:skip 12V:skip", "Skipped: SCP:none 10V/22.5W:skip", "Skipped: VIVO:none 9V:skip", "Skipped: QC3B:none"], "fold " + fold);
  }
  const t = CtGrid.tallyOf(run);
  assert.deepEqual([t.pass, t.fail, t.skip], [4, 0, 7]);   // steps: QC3 9V twice and 12V, QC3B twice, SCP 10V, VIVO 9V
  assert.equal(CtGrid.tallyText(t), "4 pass · 0 fail · 1 listed · 7 skip");
  // while running, a level stays in its unit's row, struck
  const live = lines(run, { fold: false, live: true }).map((l) => l.replace("-- ", ""));
  assert.ok(live.includes("QC3: 5V:pass 9V:skip 12V:skip"), live.join(" | "));
});

test("a wrapped line repeats its family's label", () => {
  const many = [5000, 9000, 12000, 15000, 18000, 20000, 24000].map((mv) => S("qc3", mv, "pass"));
  const got = CtGrid.layout(many, { fold: true, avail: 153, cells: 5 });
  assert.ok(got.length > 1);
  assert.deepEqual(got.map((r) => r.label), got.map(() => "QC3"));
});

test("a wrapped Skipped line names its family again", () => {
  const levels = [6000, 7000, 8000, 9000, 10000, 11000, 12000, 20000];
  const steps = [S("ufcs", 5000, "pass")].concat(levels.map((mv) => S("ufcs", mv, "skip", { reason: "advertised" })));
  const got = CtGrid.layout(steps, { fold: true, avail: 153, cells: 5 }).filter((r) => r.label === "Skipped");
  assert.ok(got.length > 1);
  for (const r of got) assert.equal(r.cells[0].label, "UFCS");
  assert.deepEqual([].concat(...got.map((r) => r.cells.slice(1).map((c) => c.label))), levels.map((mv) => mv / 1000 + "V"));
});

test("the tally's skip leaves out the never-offered PD placeholders, as the device's Results header does", () => {
  // baseus(): EPR, SPR AVS and EPR AVS never offered (the "None" row). The skipped steps: QC2, QC3, the PPS point behind a failed
  // one, and FCP, which never answered (the "No reply" row).
  const t = CtGrid.tallyOf(baseus());
  assert.equal(t.skip, 4);
  assert.equal(CtGrid.tallyText(t), "11 pass · 3 fail · 4 skip");
});

// Baseus FH22 (2026-12-08): QC3 Class B on a Class A charger: 5 / 12 V pass, 20 V and the down leg "Class A only". One neutral
// "Class A" word (result_layout.cpp is_class_a_ramp), never amber partial chips; the skips are never offered; QC3 leads the best line.
test("a Class A charger's QC3B ramp reads one Class A word, not partial chips", () => {
  const CA = "Class A only (no 20 V)";
  const ramp = [S("qc3b", 5000, "pass", { cont: true }), S("qc3b", 12000, "pass", { cont: true }), S("qc3b", 20000, "skip", { reason: CA, cont: true }),
                S("qc3b", 12000, "skip", { reason: CA, cont: true }), S("qc3b", 5000, "skip", { reason: CA, cont: true })];
  for (const fold of [true, false]) assert.deepEqual(lines(ramp, { fold }), ["QC3B: Class A:none"]);
  const t = CtGrid.tallyOf(ramp);
  assert.equal(t.skip, 0, "never offered, never a skip");
  assert.equal(t.capped, 0);
  assert.deepEqual(CtGrid.summary([S("qc3", 12000, "pass")].concat(ramp), 3), ["QC3 12V"]);
  const failed = ramp.map((r, i) => (i === 1 ? { ...r, result: "fail", reason: "voltage" } : r));
  assert.notDeepEqual(lines(failed, { fold: false }), ["QC3B: Class A:none"], "a failed level keeps its chips");
  const passed = ramp.map((r, i) => (i >= 2 ? { ...r, result: "pass", reason: "none" } : r));
  assert.match(lines(passed, { fold: false })[0], /^QC3B: 5V:pass 12V:pass 20V:pass/);
  // The plan since 2026-12-08: 20 V first, the down leg only after it; a Class A charger skips all three.
  const first = [S("qc3b", 20000, "skip", { reason: CA, cont: true }), S("qc3b", 12000, "skip", { reason: CA, cont: true }),
                 S("qc3b", 5000, "skip", { reason: CA, cont: true })];
  for (const fold of [true, false]) assert.deepEqual(lines(first, { fold }), ["QC3B: Class A:none"]);
  const classB = first.map((r) => ({ ...r, result: "pass", reason: "none" }));   // a Class B charger: low to high, as the K2 grid
  assert.match(lines(classB, { fold: false })[0], /^QC3B: 5V:pass 12V:pass 20V:pass/);
  // a failed 20 V first row (QC3 fell short of 12 V) is a real failure: the folded grid keeps the row (result_layout.cpp is_absent)
  const fell = [S("qc3b", 20000, "fail", { reason: "timeout", cont: true }), S("qc3b", 12000, "skip", { reason: "timeout", cont: true }),
                S("qc3b", 5000, "skip", { reason: "timeout", cont: true })];
  assert.match(lines(fell, { fold: false })[0] || "", /^QC3B: 5V:\w+ 12V:\w+ 20V:fail/);
  assert.deepEqual(lines(fell, { fold: true }), ["QC3B: 20V:fail", "Skipped: QC3B:none 5V:skip 12V:skip"]);
});

test("the web lays the grid out at its own width: a family is one line wherever it fits, the K2 metrics keep the K2's wrap", () => {
  const u = [5000, 9000, 12000, 15000, 20000, 21000].map((mv) => S("ufcs", mv, "pass", { ma: 3000 }));
  const scp = [S("scp", 5000, "pass", { detail: 15 }), S("scp", 10000, "pass", { ma: 2250 }), S("scp", 11000, "pass"), S("scp", 4500, "pass", { ma: 4000 })];
  const pd = [5000, 9000, 12000, 15000, 20000].map((mv, i) => S("pd3x-fixed", mv, "pass", { pos: i + 1, pdo: (((mv / 50) << 10) | 300) >>> 0 }))
    .concat([28000, 36000].map((mv, i) => S("epr", mv, "pass", { pos: 6 + i, pdo: (((mv / 50) << 10) | 500) >>> 0 })));
  const fam = (s, o) => CtGrid.layout(s, o).map((l) => (l.label || "+") + ":" + l.cells.length);
  const desk = { fold: true, metrics: CtGrid.webMetrics(720) };
  assert.deepEqual(fam(u, desk), ["UFCS:6"]);
  assert.deepEqual(fam(scp, desk), ["SCP:4"]);
  assert.deepEqual(fam(pd, desk), ["PD:5", "EPR:2"], "PD fixed and EPR fixed: a family each, never a second PD line");
  assert.deepEqual(fam(u, { fold: true }), ["UFCS:5", "UFCS:1"], "the K2's 153 px grid (the golden's metrics) still wraps UFCS");
  // a phone: a line wraps only where its equal cells no longer fit
  const m = CtGrid.webMetrics(300), lay = CtGrid.layout(u, { fold: true, metrics: m });
  assert.ok(lay.length > 1);
  assert.ok(lay[0].cells.length > 5 - 1 && lay.every((l) => l.label === "UFCS" || !l.label), "wrapped by width, one family");   // the browser check (test_ctlayout) proves the fit
  assert.equal(CtGrid.webMetrics(720).cells, 0, "no cell cap on the web");
});

// ---- QC3's maximum (2026-12-28, result_layout.cpp qc3_top_mv): where the run's 20 V climb ended -----------------------------
function qc3Climbed(top, classB) {
  const res = classB ? "pass" : "skip", reason = classB ? undefined : "Class A only (no 20 V)";
  const a = (mv, measured) => S("qc3", mv, "pass", { cont: true, measured });
  const b = (mv, measured) => S("qc3b", mv, res, { cont: true, reason, measured });
  return [a(5000, 5005), a(9000, 8798), a(12000, 11794), a(9000, 8998), a(5000, 5004), b(20000, top), b(12000, 0), b(5000, 0)];
}
const qc3Line = (steps, opts) => lines(steps, opts).find((l) => l.startsWith("QC3: "));
test("a QC3 row whose levels all passed reads the climbed maximum", () => {
  for (const fold of [true, false]) {
    assert.equal(qc3Line(qc3Climbed(11944), { fold }), "QC3: max 11.9V:pass");
    assert.equal(qc3Line(qc3Climbed(13561), { fold }), "QC3: max 13.6V:pass");
    assert.equal(qc3Line(qc3Climbed(19960, true), { fold }), "QC3: max 20V:pass");
  }
  const cell = CtGrid.layout(qc3Climbed(11944), { fold: true }).find((r) => r.label === "QC3").cells[0];
  assert.ok(cell.title !== undefined);
});
test("a QC3 row without a maximum keeps its levels", () => {
  const chips = "QC3: 5V:pass 9V:pass 12V:pass";
  const failed = qc3Climbed(11944); failed[1].result = "fail"; failed[1].reason = "timeout";
  assert.match(qc3Line(failed, { fold: false }), /9V:(fail|partial)/);
  const light = qc3Climbed(11944);
  for (let i = 5; i < 8; i++) { light[i].result = "skip"; light[i].reason = "light run: not asked"; light[i].measured_mv = 0; }
  assert.equal(qc3Line(light, { fold: false }), chips);
  assert.equal(qc3Line(qc3Climbed(11944).slice(0, 5), { fold: false }), chips);
  assert.equal(qc3Line(qc3Climbed(5004), { fold: false }), chips);
  const old = qc3Climbed(11944); old.forEach((s) => { delete s.measured_mv; });   // rows with no readings
  assert.equal(qc3Line(old, { fold: false }), chips);
});
