// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The chargers page (/chargers/): K2Report's index and charger renderers over tests/fixtures/chargers (files as
// tools/charger_export.py writes them; bench-100w holds two lists, the first with the firmware version and the cable seen and
// its PD Spec run; desk-65w holds one list from before them; pocket-30w has them only in the card's copy of its PD Spec section,
// card.pd_spec, with the build hash in fw_hash; baseus-140w is a real export whose PDO list sidecar was lost, 47 / 0 / 12 steps on the K2),
// make site staging them through tools/charger_index.py, and in headless Chrome the index and a charger page at 1280 and 420 px
// with no layout fault. The Chrome part skips without Chrome.
import { test, before, after } from "node:test";
import assert from "node:assert/strict";
import { readFileSync, existsSync, mkdtempSync, rmSync, mkdirSync } from "node:fs";
import { spawnSync } from "node:child_process";
import { createRequire } from "node:module";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { findChrome, launch, sleep } from "./support/chrome.mjs";
import { MEASURE } from "./support/measure.mjs";
import { full, fullOnly } from "./support/tier.mjs";
import { serve } from "../tools/web/shoot_report.mjs";

const root = path.join(path.dirname(fileURLToPath(import.meta.url)), "..");
const require = createRequire(import.meta.url);
const R = require("../tools/web/k2report.js");
const fx = path.join(root, "tests/fixtures/chargers");
const load = (s) => JSON.parse(readFileSync(path.join(fx, s, "charger.json"), "utf8"));
const text = (h) => h.replace(/<[^>]+>/g, " ").replace(/&#39;/g, "'").replace(/\s+/g, " ");

test("an index row is read from the file alone, summed over the lists", () => {
  const P = require("../tools/web/k2proto.js");
  // the run's tally as read at today's rule tables (pdSpecRejudgeRun: the made-up word cells judged again)
  const f = load("bench-100w"), r = R.chargerRow(f), st = R.stepTally(f.lists[0].steps, f.lists[0].card), sp = P.pdSpecRejudgeRun(f.lists[0].pdspec).tally;
  assert.equal(r.name, "Bench 100W");
  assert.equal(r.lists, 2);
  assert.equal(r.fw, "1.4.2-3-abcd1234");
  assert.equal(r.exported, "2026-12-08", "the newest export");
  assert.equal(f.lists[1].steps, null, "list 2 holds no steps");
  assert.deepEqual(r.test, { pass: st.pass, caution: st.caution, fail: st.fail, skip: st.skip, unverified: 0 }, "steps of the lists that hold them");
  assert.equal(r.noSteps, 1);
  assert.deepEqual(r.spec, { pass: sp.pass, caution: 0, fail: sp.fail, skip: sp.skip, unverified: sp.unverified || 0 });
  assert.equal(R.chargerRow(load("desk-65w")).fw, load("desk-65w").lists[0].card.fw, "an old card shows its build hash");
});

// An imported list (tools/charger_import.py): the page says so on that list, with where it came from; other lists show nothing.
test("an imported list shows its provenance note; a list without one shows none", () => {
  const f = load("bench-100w");
  f.lists[1].imported = { from: "K2 backup 2026-11-18 + run logs", fw: "1.0.2-128-14b7b3c7", date: "2026-11-16", note: "steps rebuilt from the stream" };
  const t = text(R.chargerHtml(f, {}));
  assert.equal((t.match(/IMPORTED/g) || []).length, 1, "one note, on that list only");
  for (const s of ["Imported from older firmware logs with an older test plan", "From K2 backup 2026-11-18 + run logs",
                   "Charger test: firmware 1.0.2-128-14b7b3c7, tested 2026-11-16", "steps rebuilt from the stream"]) assert.ok(t.includes(s), s);
  assert.ok(!/PD Spec: firmware/.test(t), "no PD Spec run on that list: none named");
  const fh = JSON.parse(readFileSync(new URL("../docs/charger-tests/baseus-enerfill-fh22-1c-100w/charger.json", import.meta.url), "utf8"));
  assert.match(text(R.chargerHtml(fh, {})), /Charger test: firmware 1\.0\.2-128-14b7b3c7, tested 2026-11-16 PD Spec: firmware 1\.0\.2-62-fdef1abd/);
  assert.ok(t.indexOf("List 2") < t.indexOf("IMPORTED"), "under its list's heading");
  assert.ok(!/IMPORTED/.test(text(R.chargerHtml(load("bench-100w"), {}))));
});

// User 2026-12-08: the charger's own Discover Identity on its page, the vendor named by the USB-IF registrant's shortening
// (vendors.js); every other outcome in words, and a file from before the field says it was not recorded.
test("a charger page shows the charger's identity, or the outcome in words", () => {
  const P = require("../tools/web/k2proto.js");
  const ack = Object.assign({ outcome: "ack", vdos: [0x01802B01, 0x123, 0x00200100] }, P.identFields([0x01802B01, 0x123, 0x00200100]));
  const none = { vdos: [], vid: null, pid: null, xid: null, bcd: null, ufp: null, dfp: null, certified: null };
  const page = (ident) => {
    const f = JSON.parse(JSON.stringify(load("bench-100w")));
    f.lists.forEach((e) => { if (ident === undefined) delete e.card.identity; else e.card.identity = ident; });
    return f;
  };
  for (const nw of [false, true]) {
    const f = page(ack), t = text(R.chargerHtml(f, { narrow: nw }));
    const brand = require("../docs/site/r/vendors.js")[0x2B01];
    assert.ok(t.includes("Charger identity"), "section");
    assert.ok(t.includes("VID:PID 2B01:0020" + (brand ? " (" + brand + ")" : "")), t.slice(0, 200));
    assert.ok(t.includes("XID 291 (USB-IF certified)") && t.includes("bcdDevice 0100") && t.includes("Product type power brick"));
    assert.equal(R.chargerRow(f).id, "2B01:0020", "the index takes the identity's VID:PID");
    assert.doesNotMatch(t, /undefined|NaN|null/);
  }
  const words = { nak: "NAK: the charger refuses the question", "not-supported": "Not_Supported", "no-reply": "no reply",
                  reset: "the charger reset during the query", "not-asked": "not asked in this run", resumed: "not asked (a resumed run)",
                  busy: "BUSY", stopped: "cut short by the run", "tx-fail": "not delivered" };
  for (const [o, w] of Object.entries(words)) {
    const t = text(R.chargerHtml(page(Object.assign({ outcome: o }, none)), {}));
    assert.ok(t.includes("Charger identity") && t.includes(w), o);
    assert.doesNotMatch(t, /undefined|NaN/, o);
    assert.doesNotMatch(text(R.identityHtml(Object.assign({ outcome: o }, none))), /VID:PID|XID/, o);
  }
  assert.ok(text(R.chargerHtml(page(undefined), {})).includes("An older export without Discover Identity"), "an older file");
  const nox = Object.assign({ outcome: "ack", vdos: [0x01802B01, 0] }, P.identFields([0x01802B01, 0]));
  assert.ok(text(R.chargerHtml(page(nox), {})).includes("XID none (not certified)"));
});

test("the index lists every charger with a link to its page, and says when there is none", () => {
  const list = [{ slug: "bench-100w", file: load("bench-100w") }, { slug: "desk-65w", file: load("desk-65w") }, { slug: "gone", file: null }];
  for (const n of [false, true]) {
    const h = R.chargersHtml(list, { narrow: n });
    assert.match(h, /href="\?c=bench-100w"/);
    assert.match(h, /href="\?c=desk-65w"/);
    assert.match(text(h), /3 chargers/);
    assert.match(text(h), /2 lists/);
    assert.match(text(h), /did not load/);
  }
  assert.match(text(R.chargersHtml([])), /No charger has been exported yet/);
});

test("a charger page stacks every list with its offers, charger test and PD Spec run, each with its firmware and cable", () => {
  for (const nw of [false, true]) {
    const t = text(R.chargerHtml(load("bench-100w"), { narrow: nw, raw: "bench-100w/charger.json" }));
    for (const w of ["2 lists", "List 1", "List 2", "Offers", "Scan protocols", "Validate PD Spec", "Steps", "Caps rules", "1.4.2-3-abcd1234",
                     "e-marker, 50V 5A, EPR", "Cable id 2B1D:1512, USB 3.2 Gen2", "spoof, Xiaomi, 50V 5A, EPR", "No PD Spec run was exported with this list", "raw JSON"])
      assert.ok(t.includes(w), w + (nw ? " (narrow)" : ""));
    assert.ok(t.indexOf("List 1") < t.indexOf("List 2"));
    assert.doesNotMatch(t, /undefined|NaN/);
  }
  const old = text(R.chargerHtml(load("desk-65w"), {}));
  assert.match(old, /Firmware unknown Cable seen unknown/, "a PD Spec run without the facts says unknown");
});

test("the PD Spec facts come from the run, else from the card's PD Spec section; the card shows its build hash without a version", () => {
  const p = load("pocket-30w"), t = text(R.chargerHtml(p, {}));
  assert.match(t, /Firmware 1\.4\.2-5-0123abcd Cable seen no e-marker, 20V 3A/, "card.pd_spec fills the PD Spec facts");
  assert.match(t, new RegExp("Firmware " + p.lists[0].card.fw_hash), "the card's Firmware row: the build hash");
  assert.doesNotMatch(t, /\bnull\b/);
  assert.equal(R.chargerRow(p).fw, "1.4.2-5-0123abcd");
  const b = load("bench-100w");
  b.lists[0].card.pd_spec = { fw: "9.9.9-0-ffffffff", cable_seen: { kind: "not-read" } };
  const tb = text(R.chargerHtml(b, {}));
  assert.match(tb, /Firmware 1\.4\.2-3-abcd1234 Cable seen spoof, Xiaomi/, "the run's own facts win");
  assert.doesNotMatch(tb, /9\.9\.9/);
  delete b.lists[0].pdspec.fw;
  assert.match(text(R.chargerHtml(b, {})), /Firmware 9\.9\.9-0-ffffffff Cable seen spoof, Xiaomi/, "per fact");
});

test("every value from the file is escaped", () => {
  const f = load("bench-100w"), e = f.lists[0];
  e.card.name = "<img src=x onerror=alert(1)>";
  e.card.fw = "1.0<b>";
  e.card.cable_seen.speed = "<script>";
  e.exported = "<i>";
  e.card.list.cls = "<u>";
  const h = R.chargerHtml(f, { raw: "x/charger.json" }) + R.chargersHtml([{ slug: "a", file: f }]);
  assert.doesNotMatch(h, /<img|<script|1\.0<b>|<i>|<u>/);
  assert.match(h, /1\.0&lt;b&gt;/);
});

// ---- the Baseus 140W after a deep EPR run (tests/fixtures/baseus-epr-list6.json, 2026-12-08): the 1.4.2 sidecar kept 6 SPR words ----
const BASEUS_EPR = [176263468, 184620, 307500, 410100, 3369874020, 3382981220, 0, 0x0008C1F4, 0xD230968C];
const eprFile = (list) => { const f = JSON.parse(readFileSync(path.join(root, "tests/fixtures/baseus-epr-list6.json"), "utf8")); if (list) f.lists[0].card.list = list(f.lists[0].card.list); return f; };
const offersOf = (t) => t.slice(t.indexOf("Offers source") >= 0 ? t.indexOf("Offers source") : t.indexOf(" PDP "), t.indexOf("Caps rules"));
test("an EPR charger's offers read 140W and 8 offers from a whole list, a 6-word list plus the steps, or the steps alone", () => {
  const six = eprFile(), nine = eprFile((l) => Object.assign({}, l, { n: 9, w: 140, pdos: BASEUS_EPR })), none = load("baseus-140w");
  assert.equal(six.lists[0].card.list.n, 6);
  for (const [name, f, src] of [["6 words + steps", six, /Offers source the list and the steps PDOs 1-6 are the card's PDO list and match its fingerprint\. PDO 7 is the empty slot before EPR\. The list was kept without its EPR part, so PDO 8-9 comes from the steps' raw words\./],
                                 ["9 words", nine, null], ["no list", none, /Offers source the steps/]]) {
    for (const n of [false, true]) {
      const t = offersOf(text(R.chargerHtml(f, { narrow: n })));
      assert.match(t, /PDP 140 W/, name);
      assert.doesNotMatch(t, /PDP 100 W/, name + ": never the SPR part's 100W");
      assert.match(t, /Offers 8 PDOs/, name);   // the empty slot 7 is no offer
      assert.match(t, /EPR 28V 5A/, name);
      assert.match(t, /Fingerprint F9B73CB9/, name + ": the SPR part's hash is the card's");
      if (src) assert.match(t, src, name); else assert.doesNotMatch(t, /Offers source/, name);
    }
    assert.equal(R.chargerRow(f).w, 140, name + ": the index's best offer");
  }
  // a run that never entered EPR (6 PDOs) of an EPR-capable charger: its 6 words, the card's PDP (PDO 1 says EPR capable)
  const light = eprFile(); light.lists[0].card.pdos = 6;
  const lt = offersOf(text(R.chargerHtml(light, {})));
  assert.match(lt, /Offers 6 PDOs/); assert.match(lt, /PDP 140 W , from the card/); assert.match(lt, /Fingerprint F9B73CB9/);
  assert.equal(R.chargerRow(light).w, 140);
  // a list whose SPR part is not the card's is shown as it is: no steps merged, no fingerprint claimed, the card's PDP
  const other = eprFile((l) => Object.assign({}, l, { pdos: l.pdos.map((w, i) => i === 1 ? 0x0002D0C8 : w) }));
  const t = offersOf(text(R.chargerHtml(other, {})));
  assert.doesNotMatch(t, /Offers source/); assert.match(t, /Offers 6 PDOs/); assert.match(t, /PDP 140 W , from the card/);
  assert.doesNotMatch(t, /F9B73CB9/);
});

// A Light run that heard the EPR list in SPR mode (user 2026-12-08, "Store it, marked"): the whole list, PDP and best offer 140W, a dim
// "EPR listed only" note in the list header and the offers; an entered list says nothing.
test("a listed-only EPR list reads 140W and says EPR listed only", () => {
  const light = eprFile((l) => Object.assign({}, l, { cls: "plain", n: 9, w: 140, pdos: BASEUS_EPR, listed: true }));
  light.lists[0].card.pdos = 6; light.lists[0].card.level = "Light";
  for (const n of [false, true]) {
    const h = R.chargerHtml(light, { narrow: n }), t = text(h), o = offersOf(t);
    assert.match(t, /List 1: plain cable, 140W/, "the header");
    assert.match(h, /card #\d+, Light run, 9 PDOs, EPR listed only/, "the header's dim line");
    assert.match(o, /PDP 140 W/); assert.doesNotMatch(o, /PDP 100 W/); assert.match(o, /Fingerprint F9B73CB9/);
    assert.match(o, /Offers 8 PDOs, EPR listed only/);
  }
  assert.equal(R.chargerRow(light).w, 140);
  const entered = eprFile((l) => Object.assign({}, l, { n: 9, w: 140, pdos: BASEUS_EPR }));
  assert.doesNotMatch(R.chargerHtml(entered, {}), /listed only/);
});

// ---- the Baseus 140W export (tests/fixtures/chargers/baseus-140w) ----------------------------------------------------------
test("the charger-test counts are the K2's Results header: steps, the never-offered row apart; PD Spec counts checks", () => {
  const f = load("baseus-140w"), e = f.lists[0], st = R.stepTally(e.steps, e.card);
  assert.deepEqual(st, { pass: 47, caution: 0, fail: 0, skip: 8, listed: 0, none: 5, steps: 60 },
                   "47 / 0 / 8 and 5 are the 60 steps: skip = three VOOC versions, VIVO and four QC3+ levels; SPR AVS and the four Class A only QC Class B steps not offered");
  const r = R.chargerRow(f);
  assert.deepEqual(r.test, { pass: 47, caution: 0, fail: 0, skip: 8, unverified: 0 });
  for (const n of [false, true]) {
    const t = text(R.chargersHtml([{ slug: "baseus-140w", file: f }], { narrow: n }));
    assert.match(t, /47 steps pass 0 fail 8 skip/, "the unit is in the count");
    assert.match(t, /34 checks pass 3 fail 9 skip 2 notes/, "the notes are counted too");
    assert.match(t, n ? /test steps spec checks/i : /charger test steps PD Spec checks/i, "the headers as before (user 2026-12-08)");
  }
  const h = text(R.chargerHtml(f, {}));
  assert.match(h, /47 pass 0 fail 8 skip 47 steps pass, 0 fail, 8 skipped\. 5 steps not run because the charger does not offer that mode/);
  assert.match(h, /34 pass 3 fail 9 skip 2 note 34 checks pass, 3 fail, 9 skipped, 2 notes/);
  assert.doesNotMatch(h, /as on the K2|Counted in steps/);
  assert.doesNotMatch(h, /\b4 pass 0 fail 5 skip/, "never the group count");
  const rows = R.stepRows(e.steps), avs = rows.filter((x) => x.reason === "not offered");
  assert.equal(avs.length, 5, "the SPR AVS row and the Class A only QC Class B rows read not offered");
  assert.ok(avs.every((x) => x.verdict === "none"));
  assert.equal(rows.filter((x) => x.verdict === "skip").length, 8, "the table lists every skipped step, 'no QC3+' and each VOOC version too");
});

test("the index counts the ports the charger has (the form), its absence dim, never guessed from the lists", () => {
  for (const n of [false, true]) {
    const h = R.chargersHtml([{ slug: "baseus-140w", file: load("baseus-140w") }, { slug: "bench-100w", file: load("bench-100w") }], { narrow: n });
    assert.match(text(h), /Baseus EnerFill FH22 2C1A 140W.*3 ports/);
    assert.match(h, /<span class="k-dim">2 lists, ports not given<\/span>/, "bench: no ports in the file");
    assert.doesNotMatch(text(h), /port C1|ports: /, "the tested port is no port count");
  }
  assert.match(text(R.chargerHtml(load("baseus-140w"), {})), /E01255, 2717:0000, PD 3\.2, best 140W, 1 list, 3 ports \(2C1A\)/);
  assert.match(text(R.chargerHtml(load("bench-100w"), {})), /2 lists, ports not given/);
  assert.deepEqual(["2C1A", "4", "1A", "9C9A", "2A1C", "", null].map(R.portsCount), [3, 4, 1, 18, null, null, null]);
});

test("lists with truly equal results on different ports show once as C1/C2; any other difference keeps them apart", () => {
  const b = load("baseus-140w"), two = (fix) => {
    const f = structuredClone(b), e2 = structuredClone(f.lists[0]);
    e2.card.no = 2; e2.meta = Object.assign({}, e2.meta, { port: "C2" }); e2.exported = "2026-12-09";
    if (fix) fix(e2);
    f.lists.push(e2);
    return f;
  };
  const f = two((e) => { e.steps[5].measured_mv += 37; });   // a measured value differs, no verdict: equal
  assert.deepEqual(R.equalGroups(f.lists), [[0, 1]]);
  for (const n of [false, true]) {
    const t = text(R.chargerHtml(f, { narrow: n }));
    assert.match(t, /Port C1\/C2, other ports idle/);
    assert.match(t, /Ports C1 and C2 were tested separately with equal results \(cards #1, #2\)/);
    assert.doesNotMatch(t, /List 2/);
    assert.match(t, /1 list, 3 ports/);
  }
  assert.deepEqual(R.chargerRow(f).test, R.chargerRow(b).test, "counted once");
  assert.equal(R.chargerRow(f).exported, "2026-12-09", "the newest export of the group");
  const apart = { "a step verdict": (e) => { e.steps[5].verdict = 3; }, "a PD Spec verdict": (e) => { e.pdspec.checks[0].verdict = "fail"; },
                  "the notes": (e) => { e.meta.notes = "other"; }, "the same port": (e) => { e.meta.port = "C1"; e.meta.notes = "x"; },
                  "no steps": (e) => { e.steps = null; }, "another identity": (e) => { e.card.identity = { outcome: "ack", vdos: [], vid: 1, pid: 2 }; } };
  for (const [what, fix] of Object.entries(apart)) {
    const g = two(fix);
    assert.deepEqual(R.equalGroups(g.lists), [[0], [1]], what);
    assert.match(text(R.chargerHtml(g, {})), /List 2/, what);
  }
});

test("a list's variant (a re-submission's own version / model number / link) shows in its setup", () => {
  const f = structuredClone(load("baseus-140w"));
  f.lists[0].meta.variant = { version: "V2", model_no: "E01256" };
  assert.match(text(R.chargerHtml(f, {})), /Variant version V2, model number E01256 \(this list only, the charger's own facts are above\)/);
});

test("the empty PDO slot before EPR keeps its row, all grey", () => {
  for (const n of [false, true]) {
    const h = R.chargerHtml(load("baseus-140w"), { narrow: n }), m = /role="cell">(?:<span class="k-dim">)?7(?:<\/span>)?<\/div>((?:<div class="r-td"[^>]*>.*?<\/div>){2,6})/.exec(h);
    assert.ok(m, "PDO 7 row");
    const cells = m[1].split('<div class="r-td" role="cell">').slice(1).map((c) => c.replace(/<\/div>$/, ""));
    assert.ok(cells.length >= 2 && cells.every((c) => /^<span class="k-dim">[^<]*<\/span>$/.test(c)), cells.join(" | "));
    assert.ok(cells[0].includes("Empty"));
  }
});

test("a caution, a capped fail and a deviating sweep count as on the K2; a record without steps counts groups, named so", () => {
  const e = structuredClone(load("baseus-140w").lists[0]);
  const at = (alg, pos, mv) => e.steps.findIndex((s) => s.alg === alg && s.pos === pos && s.mv === mv);
  e.steps[at(1, 4, 20000)].verdict = 3; e.steps[at(1, 4, 20000)].reason = require("../tools/web/k2proto.js").TEST_REASONS.indexOf("capped below target");
  e.card.ranges[0].sweep.worst_mv = -150;   // PPS 5-11V: the pos 5 sweep and its parts read caution
  const st = R.stepTally(e.steps, e.card);
  assert.equal(st.fail, 1, "a capped step is a fail");
  assert.equal(st.caution, 1, "the sweep past 100 mV is a caution");
  assert.equal(st.pass, 45);
  const h = R.cardReportHtml(e.card, { cardSteps: e.steps });
  assert.match(text(h), /45 pass 1 caution 1 fail 8 skip/);
  assert.match(text(R.cardReportHtml(e.card, {})), /4 groups pass, 0 fail, 5 skipped\. No steps recorded, so groups are counted/);
  // a Light run's advertised PD offers are counted apart; a level it never asked is a skip like any other
  const lt = structuredClone(load("baseus-140w").lists[0]), why = require("../tools/web/k2proto.js").TEST_REASONS;
  lt.steps.filter((s) => s.alg === 1 && s.verdict === 2).slice(0, 2).forEach((s) => { s.verdict = 4; s.reason = why.indexOf("advertised"); });
  assert.match(text(R.cardReportHtml(lt.card, { cardSteps: lt.steps })), /2 steps listed but not tested\. A Light run only reads the offer/);
});

test("offers come from the steps when the list sidecar is gone, proven by the card's fingerprint, else say what is missing", () => {
  const f = load("baseus-140w");
  let t = text(R.chargerHtml(f, {}));
  assert.match(t, /Offers source the steps The card's PDO list was not recorded\. These are the raw words its steps carry\. PDOs 1-6 match the card's fingerprint\. PDO 7 is the empty slot before EPR\. The PD Spec run stores no PDO words\./);
  assert.match(t, /Offers 8 PDOs/);
  assert.match(t, /Fingerprint F9B73CB9/);
  for (const w of ["0A81912C", "C9A43264", "0008C1F4", "D230968C"]) assert.ok(t.includes(w), w);
  assert.doesNotMatch(t, /holds no PDO list/);
  const g = structuredClone(f);
  g.lists[0].steps = g.lists[0].steps.filter((s) => s.pos !== 2);
  t = text(R.chargerHtml(g, {}));
  assert.match(t, /No step asked for PDO 2, 7\./, "without the proof the padding slot is unknown too");
  assert.match(t, /Offers 7 of 9 PDOs/);
  assert.match(t, /Caps rules not judged Not judged\. The list is incomplete/);
  const h = structuredClone(f);
  h.lists[0].card.fp = "00000000";
  assert.match(text(R.chargerHtml(h, {})), /No step asked for PDO 7\./);
  const c = structuredClone(f), s5 = c.lists[0].steps.find((s) => s.pos === 5);
  c.lists[0].steps.push({ ...s5, pdo: s5.pdo ^ 1 });
  t = text(R.chargerHtml(c, {}));
  assert.match(t, /The steps carry two words for PDO 5, so it is unknown\. No step asked for PDO 7\./, "two words for one place are never merged");
  assert.match(t, /Caps rules not judged/);
  const k = structuredClone(f);
  k.lists[0].steps = k.lists[0].steps.filter((s) => !s.pos);
  assert.match(text(R.chargerHtml(k, {})), /Offers not recorded The card holds no PDO list and no step carries a PDO word\. The PD Spec run stores no PDO words\./);
});

test("inside a list the charger is named once: the list header, not the card's own heading", () => {
  const f = load("baseus-140w"), h = R.chargerHtml(f, {});
  assert.equal((h.match(/class="(?:r-chn1|k-id1)">[^<]*Baseus/g) || []).length, 1, "the page heading only");
  assert.doesNotMatch(h, /class="k-id1">Baseus 140W</, "the K2's own title is not a heading");
  assert.match(text(h), /deep run, PD 3\.x 140W XIAOMI, 9 PDOs/, "the card's facts stay");
  assert.match(R.cardReportHtml(f.lists[0].card, { cardSteps: f.lists[0].steps }), /class="k-id1">Baseus 140W</, "a lone card keeps its heading");
});

test("the user's facts: Brand Model, the model number, link and label photo in the header, each list's port, cable and notes", () => {
  const f = load("baseus-140w");
  f.meta.link = "https://www.example.com/fh22?ref=1";
  const h = R.chargerHtml(f, { base: "baseus-140w/" }), t = text(h);
  assert.equal(R.chargerRow(f).name, "Baseus EnerFill FH22 2C1A 140W");
  assert.match(t, /Baseus EnerFill FH22 2C1A 140W E01255, 2717:0000, PD 3\.2, best 140W, 1 list, 3 ports \(2C1A\)/);
  assert.match(h, /<a class="r-photo" href="baseus-140w\/label\.png" target="_blank"><img src="baseus-140w\/label\.png" alt="Label of the charger"/);
  assert.match(h, /<a class="r-lnk" href="https:\/\/www\.example\.com\/fh22\?ref=1" rel="noopener noreferrer nofollow" target="_blank">example\.com<\/a>/);
  assert.match(t, /Test setup as the tester told it Port Port C1, other ports idle Cable used Anker 240W USB-C \(EPR 5A 50V\) Notes USB-A port carries Xiaomi HyperCharge 11V 4A/);
  f.lists[0].meta = { port: "C2", other_ports: true, other_ports_what: "A1 phone" };
  assert.match(text(R.chargerHtml(f, {})), /Port C2, other ports loaded: A1 phone Cable used not given/);
  for (const n of [false, true]) assert.match(text(R.chargersHtml([{ slug: "baseus-140w", file: load("baseus-140w") }], { narrow: n })), /Baseus EnerFill FH22 2C1A 140W .*3 ports/);
  const old = text(R.chargerHtml(load("desk-65w"), {}));
  assert.match(old, /Name from the K2\. The tester gave no brand or model/);
  assert.match(old, /Test setup not given No port, cable or notes were given for this list/);
});

test("hostile facts reach the page inert: escaped text, no non-https link, no photo outside the folder", () => {
  const f = load("baseus-140w");
  f.meta = { brand: "<script>alert(1)</script>", model: '"><img src=x onerror=alert(1)>', link: "javascript:alert(1)", photo: "../../evil.png" };
  f.lists[0].meta = { port: "<b>C1</b>", cable_used: "<i>x</i>", notes: "<svg onload=alert(1)>", other_ports: true, other_ports_what: "<u>A1</u>" };
  const h = R.chargerHtml(f, { base: "x/" }) + R.chargersHtml([{ slug: "x", file: f }]);
  assert.doesNotMatch(h, /<script|<img src=x|<svg onload|<b>C1|<i>x|<u>A1|javascript:|evil\.png/);
  assert.match(h, /&lt;script&gt;/);
});

let site = null;
before(() => {
  mkdirSync(path.join(root, "runs"), { recursive: true });
  site = mkdtempSync(path.join(root, "runs", "chargers-test-"));
  const r = spawnSync("make", ["-s", "site", "BUILD_DIR=" + path.join(site, "build"), "SITE_DIR=" + path.join(site, "out"), "CHARGER_DATA=" + fx],
                      { cwd: root, encoding: "utf8" });
  assert.equal(r.status, 0, r.stdout + r.stderr);
});
after(() => { if (site) rmSync(site, { recursive: true, force: true }); });

test("make site stages the page, its scripts and every charger with the slug list", () => {
  const out = path.join(site, "out"), page = readFileSync(path.join(out, "chargers/index.html"), "utf8");
  for (const m of page.matchAll(/(?:src|href)="([^"#:]+)"/g)) assert.ok(existsSync(path.join(out, "chargers", m[1])), m[1] + " is not staged");
  assert.deepEqual(JSON.parse(readFileSync(path.join(out, "chargers/index.json"), "utf8")), { chargers: ["baseus-140w", "bench-100w", "desk-65w", "pocket-30w"] });
  assert.deepEqual(JSON.parse(readFileSync(path.join(out, "chargers/desk-65w/charger.json"), "utf8")), load("desk-65w"));
  assert.match(page, /connect-src 'self'/, "the page fetches its JSON");
});

const skip = findChrome() ? false : "no chrome";
const published = path.join(root, "docs", "charger-tests");
// No table cell clips its text (the cells hide their overflow, so the layout check cannot see it) and the page does not scroll sideways.
const CLIPPED = '(function(){var o=[];document.querySelectorAll(".r-tb > .r-td, .r-tb > .r-th, .r-ck > .r-bx").forEach(function(e){if(e.offsetParent&&e.scrollWidth>e.clientWidth+1)o.push(e.textContent.trim().slice(0,30))});' +
  'if(document.documentElement.scrollWidth>innerWidth+1)o.push("page");return o})()';
test("/chargers/ draws the index and a charger page without layout faults", { skip, timeout: 180000 }, async () => {
  const srv = await serve(path.join(site, "out"));
  const ready = 'document.getElementById("c-report").innerHTML.length > 0';
  try {
    for (const w of full ? [1280, 1024, 420] : [1280, 420]) {
      const page = await launch({ width: w, height: 900 });
      try {
        await page.size(w, 900);
        await page.goto(srv.url + "/chargers/");
        await page.until('document.querySelectorAll("#c-report a.r-lnk").length === 4', 8000, "the index at " + w);
        await sleep(150);
        assert.deepEqual(await page.eval(MEASURE), [], "index at " + w);
        assert.deepEqual(await page.eval(CLIPPED), [], "index cells at " + w);
        await page.goto(srv.url + "/chargers/?c=baseus-140w");
        await page.until(ready + ' && /Offers source/.test(document.getElementById("c-report").textContent)', 8000, "baseus-140w at " + w);
        await sleep(150);
        assert.deepEqual(await page.eval(MEASURE), [], "baseus-140w at " + w);
        assert.deepEqual(await page.eval(CLIPPED), [], "baseus-140w cells at " + w);
        await page.goto(srv.url + "/chargers/");
        await page.until('document.querySelectorAll("#c-report a.r-lnk").length === 4', 8000, "the index again at " + w);
        await page.eval('document.querySelector("#c-report a.r-lnk[href=\'?c=bench-100w\']").click()');
        await page.until(ready + ' && /List 2/.test(document.getElementById("c-report").textContent)', 8000, "bench-100w at " + w);
        await sleep(150);
        assert.equal(await page.eval("document.getElementById('c-name').textContent"), "Bench 100W");
        assert.deepEqual(await page.eval(MEASURE), [], "bench-100w at " + w);
        assert.deepEqual(await page.eval(CLIPPED), [], "bench-100w cells at " + w);
        // the identity rows: an ACK with a vendor name on list 1, the longest outcome on list 2
        const ok = await page.eval('fetch("bench-100w/charger.json").then(function(r){return r.json()}).then(function(f){' +
          'var v=[0x01802B01,0x123,0x00200100],a=Object.assign({outcome:"ack",vdos:v},K2Proto.identFields(v));' +
          'f.lists[0].card.identity=a;f.lists[1].card.identity={outcome:"reset",vdos:[],vid:null,pid:null,xid:null,bcd:null,ufp:null,dfp:null,certified:null};' +
          'document.getElementById("c-report").innerHTML=K2Report.chargerHtml(f,{narrow:document.getElementById("c-page").clientWidth<700});' +
          'return /2B01:0020/.test(document.getElementById("c-report").textContent)})');
        assert.equal(ok, true, "identity drawn at " + w);
        await sleep(150);
        assert.deepEqual(await page.eval(MEASURE), [], "bench-100w identity at " + w);
        assert.deepEqual(await page.eval(CLIPPED), [], "bench-100w identity cells at " + w);
        await page.goto(srv.url + "/chargers/?c=../r");
        await page.until('!document.getElementById("c-problem").hidden', 4000, "a bad slug");
        await page.goto(srv.url + "/chargers/?c=nope");
        await page.until('!document.getElementById("c-problem").hidden', 4000, "an unknown slug");
      } finally { await page.close(); }
    }
  } finally { await srv.close(); }
});

// Every published charger (docs/charger-tests) as the site serves it: no layout fault, no clipped cell, at 1280 / 960 / 420 px.
test("every published charger page draws without layout faults", { skip: skip || fullOnly, timeout: 300000 }, async () => {
  const td = mkdtempSync(path.join(root, "runs", "chargers-pub-"));
  try {
    const r = spawnSync("make", ["-s", "site", "BUILD_DIR=" + path.join(td, "build"), "SITE_DIR=" + path.join(td, "out"), "CHARGER_DATA=" + published],
                        { cwd: root, encoding: "utf8" });
    assert.equal(r.status, 0, r.stdout + r.stderr);
    const slugs = JSON.parse(readFileSync(path.join(td, "out", "chargers", "index.json"), "utf8")).chargers;
    assert.ok(slugs.includes("baseus-enerfill-fh22-1c-100w"), slugs.join(" "));
    const srv = await serve(path.join(td, "out"));
    try {
      for (const w of [1280, 960, 420]) {
        const page = await launch({ width: w, height: 900 });
        try {
          await page.size(w, 900);
          for (const s of slugs) {
            await page.goto(srv.url + "/chargers/?c=" + s);
            await page.until('document.getElementById("c-report").innerHTML.length > 0 && /STEPS/i.test(document.getElementById("c-report").textContent)', 8000, s + " at " + w);
            await sleep(200);
            assert.deepEqual(await page.eval(MEASURE), [], s + " at " + w);
            assert.deepEqual(await page.eval(CLIPPED), [], s + " cells at " + w);
          }
        } finally { await page.close(); }
      }
    } finally { await srv.close(); }
  } finally { rmSync(td, { recursive: true, force: true }); }
});
