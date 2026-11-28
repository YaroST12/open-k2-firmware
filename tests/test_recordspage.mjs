// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The results page's decoders for the records that are not a charger test card (docs/site/r/records.js) against the same goldens
// as the card: tests/fixtures/qrlink.tsv (the links the firmware encodes) and tests/fixtures/qrlink_decoded.json (what the
// independent Python decoders, tools/k2_qr.py, give for each; tests/test_qrlink.py pins it).
import test from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { createRequire } from "node:module";

const require = createRequire(import.meta.url);
const K2Card = require("../docs/site/r/card.js");
const K2Records = require("../docs/site/r/records.js");

const rows = readFileSync(new URL("./fixtures/qrlink.tsv", import.meta.url), "utf8")
  .split("\n").filter((l) => l && !l.startsWith("#")).map((l) => l.split("\t"));
const golden = Object.fromEntries(rows.map(([name, packed, hex, link, json]) => [name, { link, card: json !== "-" }]));
const pinned = JSON.parse(readFileSync(new URL("./fixtures/qrlink_decoded.json", import.meta.url), "utf8"));
const others = Object.keys(golden).filter((n) => !golden[n].card);
const BASE = "https://yarost12.github.io/open-k2-firmware/r/#";

const plain = (x) => JSON.parse(JSON.stringify(x));   // undefined keys gone, as the pinned file has none

test("every non-card golden decodes to what the Python decoders give", () => {
  assert.equal(others.length, Object.keys(pinned).length);
  for (const name of others) {
    const r = K2Records.read(golden[name].link);
    assert.equal(Number(r.version), pinned[name].version, name);   // '1' rows stay version 1, the cable's v2 rows are '2', 't' is '1'
    assert.equal(r.kind, pinned[name].kind, name);
    assert.deepEqual(plain(r.data), pinned[name].data, name);
  }
});

test("the boot report's Rd marker, session and SRAM probe fields read as the Python twin gives them", () => {
  // tools/k2_remote.py parse_bootinfo_text on the same lines (the golden boot rows only carry ri=- sr=0 bp=0:0).
  const base = "K2B1 fw=1.0 g=fcb3128-dirty p=1 t=12345 vb=5012 c1=3290 c2=0 pl=1 m=plus k=8 pa=D rf=24000000 w=0 pin=2,1,1,0 " +
    "mk=- ra=0:- ri=RI sr=32 bp=3:1 mv=- sw=- n=-";
  const read = (ri) => plain(K2Records.decode("boot", Buffer.from(base.replace("RI", ri), "ascii")));
  const a = read("s1yn");
  assert.deepEqual(a.rd_marker, { read: true, record: "session", pin: 1, canary: true, host: false });
  assert.deepEqual(a.session, { boots: 3, previous: true });
  assert.equal(a.sram_probe_words, 32);
  assert.deepEqual(read("0").rd_marker, { read: true, record: null });
  assert.deepEqual(read("-").rd_marker, { read: false });
});

test("every kind has a golden", () => {
  assert.deepEqual([...new Set(others.map((n) => K2Records.read(golden[n].link).kind))].sort(),
    ["boot", "emarker", "identity", "pdcaps", "pdspec", "text"]);
});

test("a version '2' cable link gives the same record as the version '1' packed link of the same cable", () => {
  const v2 = K2Records.read(golden.emk_rows4.link);
  const v1 = K2Records.read(golden.emk_rows4_lz.link);
  assert.equal(v2.version, "2");
  assert.equal(v1.version, "1");
  assert.deepEqual(plain(v2.data), plain(v1.data));
  assert.deepEqual(v2.view, v1.view);
});

test("the kind 't' row (the QR scan test) decodes to the trimmed text and renders one test tile", () => {
  const r = K2Records.read(golden.qrtest.link);
  assert.equal(r.version, "1");
  assert.equal(r.kind, "text");
  assert.deepEqual(plain(r.data), pinned.qrtest.data);
  assert.equal(r.data.text, "QR scan test v11 3px");   // the record is NUL padded; the text reads up to the first NUL
  assert.equal(r.view.header.title, "QR scan test");
  assert.equal(r.view.badges.length, 1);
  assert.equal(r.view.badges[0].label, "QR scan test");
  assert.equal(r.view.badges[0].status, "QR scan test v11 3px");
});

test("a card link reads through the same entry point as a card", () => {
  const r = K2Records.read(golden.fh22.link);
  assert.equal(r.kind, "card");
  assert.equal(r.view.header.title, K2Card.view(K2Card.parseLink(golden.fh22.link).card).header.title);
});

test("every view has the shape the page draws, and its words are plain", () => {
  for (const name of others) {
    const v = K2Records.read(golden[name].link).view;
    assert.ok(v.header.title && v.header.ident && v.header.facts.length, name);
    assert.ok(v.badges.length && v.sections.length && v.badges_title && v.full_title, name);
    for (const b of v.badges) {
      assert.ok(b.label && b.status !== undefined && ["info", "pass", "partial", "fail", "skip", "noted"].includes(b.tone), name);
    }
    for (const s of v.sections) {
      assert.ok(s.title, name);
      assert.ok(s.groups.length || s.empty, name + " " + s.title);
      for (const g of s.groups) for (const r of g.rows) assert.ok(r.label && typeof r.value === "string" && r.value !== "undefined", name);
    }
    const text = JSON.stringify(v);
    assert.doesNotMatch(text, /undefined|NaN|\[object/, name);
  }
});

test("the cable: current, voltage, speed and quirks as a phone shows them", () => {
  const v = K2Records.read(golden.emk_rows2.link).view;
  assert.equal(v.header.title, "OnePlus 100W mag");
  assert.ok(v.badges.some((b) => b.label === "Current"));
  assert.ok(v.badges.some((b) => b.label === "Voltage"));
  assert.ok(v.badges.some((b) => b.label === "USB speed"));
  assert.ok(v.badges.find((b) => b.label === "Response quirks").status.startsWith("2 rows"));
  assert.ok(v.sections.find((s) => s.title === "Response quirks").groups.length === 3);   // policy + 2 rows
  const plainCable = K2Records.read(golden.emk_plain.link).view;
  assert.equal(plainCable.badges.find((b) => b.label === "Response quirks").status, "none");
  assert.equal(plainCable.badges.find((b) => b.label === "Record check").tone, "pass");
});

test("the charger's offers: one tile per PDO, power worked out", () => {
  const d = K2Records.read(golden.pdcaps_epr.link);
  const live = d.data.pdos.filter((p) => p.kind !== "empty");
  assert.equal(d.view.badges.length, live.length);
  assert.ok(d.view.header.facts.includes("EPR"));
  const text = JSON.stringify(d.view);
  assert.match(text, /EPR AVS/);
  assert.match(text, /\b28V\b/);
  const spr = K2Records.read(golden.pdcaps_spr.link).view;
  assert.ok(spr.badges.some((b) => /^5V /.test(b.label)));
  assert.ok(!spr.header.facts.includes("EPR"));
});

test("the PD Spec run: a tile per family, every check with its verdict, limit, count, fails and penalty", () => {
  const P = require("../tools/web/k2proto.js");
  const r = K2Records.read(golden.pdspec.link);
  assert.equal(r.kind, "pdspec");
  assert.equal(r.letter, "s");
  assert.equal(r.version, "1");
  const v = r.view;
  assert.deepEqual(v.badges.map((b) => b.label), ["Caps order", "Caps R2.0", "Caps R3.0", "Caps R3.1", "Caps R3.2", "Caps R3.3"].concat(P.PDSPEC_TOOL_GROUPS.slice(1)));   // the caps group is split by revision
  assert.deepEqual(v.badges.map((b) => b.tone), ["fail", "pass", "pass", "pass", "partial", "pass", "fail", "fail", "fail", "pass", "fail", "skip"]);
  assert.match(v.badges[6].status, /^6 pass, 1 fail, 1 skipped\. Worst: Rise time, 7\.0 ms$/);
  assert.match(v.badges[0].status, /^1 fail\. Worst: PDO order, in order$/);
  assert.match(v.badges[4].status, /^2 notes$/);
  assert.match(v.header.ident, /families: all .* cable: EPR 50V 5A .* source revision: 3\.2/);
  assert.match(v.header.facts.join(" "), /Finished.*Score 367 \(0 = ideal\).*25 pass, 7 fail, 15 skipped/);
  assert.equal(v.sections.length, 2 + P.PDSPEC_TOOL_SIZES.length);
  assert.equal(v.sections[1].title, "Caps by PD revision");
  assert.equal(v.sections[1].groups.length, 6);
  assert.deepEqual(v.sections.slice(2).map((s) => s.groups.length), P.PDSPEC_TOOL_SIZES);
  const rows = (title) => Object.fromEntries(v.sections.flatMap((s) => s.groups).find((g) => g.title === title).rows.map((x) => [x.label, x.value]));
  const acc = rows("PPS accuracy");
  assert.deepEqual(acc, { Verdict: "failed", Worst: "1.050 V", Limit: "-0.650 V .. 0.950 V", "Seen at": "APDO 2 20 mV up to 1.5 V",
    Count: "46", Fails: "17", Penalty: "34 (weight 2)" });
  assert.equal(rows("PPS monotonic").Verdict, "skipped: no SCE");
  assert.equal(rows("Fixed per PDP").Verdict, "passed with a note");
  assert.match(rows("Fixed per PDP").Note, /PD R3\.2/);
  // The run's score is the sum of the checks' penalties, the same sum the K2's Results page shows.
  assert.equal(r.data.checks.reduce((s, c) => s + c.penalty, 0), 367);
});

test("a v1 PD Spec record (41 cells) and the LZ4-packed link read to the same words as the plain one", () => {
  const plainV = K2Records.read(golden.pdspec.link), lz = K2Records.read(golden.pdspec_lz.link);
  assert.equal(lz.letter, "S");
  assert.deepEqual(plain(lz.data), plain(plainV.data));
  assert.deepEqual(plain(lz.view), plain(plainV.view));
  const v1 = K2Records.read(golden.pdspec_v1.link);
  assert.equal(v1.data.version, 1);
  assert.equal(v1.data.checks.length, plainV.data.checks.length);
});

test("a damaged PD Spec record says what is wrong", () => {
  const code = (s) => { try { K2Records.read(s); return "none"; } catch (e) { assert.equal(e.name, "CardError"); return e.code; } };
  assert.equal(code(BASE + "1s.AAAA"), "bad-record");
  const frag = golden.pdspec.link.slice(BASE.length);
  assert.equal(code(BASE + frag.slice(0, frag.length - 8)), "bad-record");
  assert.equal(code(BASE + "2" + frag.slice(1)), "bad-version");   // version '2' exists only for the card and the cable
});

// The page as index.html builds it: its scripts in order on a stub DOM (no network, no browser).
function pageRun(hash) {
  const vm = require("node:vm");
  const nodes = {}, asked = [];
  const node = () => ({ hidden: false, textContent: "", children: [], appendChild(c) { this.children.push(c); return c; },
    setAttribute() {}, addEventListener() {}, className: "" });
  for (const id of ["welcome", "problem", "card", "title", "facts", "ident", "kicker", "badges-title", "badges", "full-title", "full",
    "paste-form", "paste", "problem-text"]) nodes[id] = node();
  nodes.card.hidden = nodes.problem.hidden = true;   // as index.html starts
  const document = { readyState: "complete", getElementById: (id) => nodes[id], createElement: () => node(),
    createElementNS: () => node(), addEventListener() {}, head: node(), title: "" };
  document.head.appendChild = (s) => { asked.push(s); return s; };
  const win = { addEventListener() {}, scrollTo() {} };
  const ctx = vm.createContext({ document, location: { hash }, window: win, history: {} });
  const html = readFileSync(new URL("../docs/site/r/index.html", import.meta.url), "utf8");
  const scripts = [...html.matchAll(/<script src="([^"]+)"><\/script>/g)].map((m) => m[1]);
  for (const f of scripts) vm.runInContext(readFileSync(new URL("../docs/site/r/" + f, import.meta.url), "utf8"), ctx, { filename: f });
  return { nodes, asked, ctx, scripts };
}

test("the page loads the protocol tables for a PD Spec link only, then draws it", () => {
  const p = pageRun("#" + golden.pdspec.link.slice(BASE.length));
  assert.ok(p.scripts.indexOf("pdspec.js") > p.scripts.indexOf("card.js") && p.scripts.indexOf("pdspec.js") < p.scripts.indexOf("records.js"));
  assert.deepEqual(p.asked.map((s) => s.src), ["../k2proto.js"]);
  assert.notEqual(p.nodes.card.hidden, false, "nothing is drawn before the tables arrive");
  require("node:vm").runInContext(readFileSync(new URL("../tools/web/k2proto.js", import.meta.url), "utf8"), p.ctx, { filename: "k2proto.js" });
  p.asked[0].onload();
  assert.equal(p.nodes.card.hidden, false);
  assert.equal(p.nodes.title.textContent, "PD Spec check");
  assert.equal(p.nodes.badges.children.length, 12);
  assert.equal(p.asked.length, 1, "the tables load once");
  const card = pageRun("#" + golden.pdcaps_spr.link.slice(BASE.length));
  assert.equal(card.asked.length, 0, "a charger's offers draw without the tables");
  assert.equal(card.nodes.card.hidden, false);
});

test("the tables failing to load is said, not drawn as an empty page", () => {
  const p = pageRun("#" + golden.pdspec.link.slice(BASE.length));
  p.asked[0].onerror();
  assert.equal(p.nodes.problem.hidden, false);
  assert.match(p.nodes["problem-text"].textContent, /did not load/);
});

test("the firmware and the boot report", () => {
  const id = K2Records.read(golden.identity.link).view;
  assert.ok(id.badges.some((b) => b.label === "Working tree" && b.tone === "partial"), "-dirty is shown as amber");
  const boot = K2Records.read(golden.boot.link);
  assert.equal(boot.data.fw, "1.0");
  assert.ok(boot.view.sections.some((s) => s.title === "Boot decision"));
});

test("a link of a kind this page does not know, a cut link and a damaged record say what is wrong", () => {
  const code = (s) => { try { K2Records.read(s); return "none"; } catch (e) { assert.equal(e.name, "CardError"); return e.code; } };
  const frag = golden.pdcaps_spr.link.slice(BASE.length);
  assert.equal(code(BASE + "1q." + frag.slice(3)), "bad-link");
  assert.equal(code(BASE + "2" + frag.slice(1)), "bad-version");   // version '2' exists only for the card and the cable
  assert.equal(code(BASE + "2t." + frag.slice(3)), "bad-version");  // kind 't' is a version '1' form
  assert.equal(code(BASE + "3" + frag.slice(1)), "bad-version");
  assert.equal(code(BASE + frag.slice(0, 19)), "bad-record");    // the length no longer fits the PDO count
  assert.equal(code(BASE + "1p.AAAA"), "bad-record");
  assert.equal(code(BASE + "1i."), "bad-record");
  assert.equal(code(BASE), "missing");
  assert.equal(code(BASE + "1e." + Buffer.from(new Uint8Array(40)).toString("base64url")), "bad-record");
  assert.equal(code(BASE + "2e." + Buffer.from(new Uint8Array(40)).toString("base64url")), "bad-record");   // not a schema 2 record
  const kinds = { ...K2Card.splitLink(golden.boot.link) };
  assert.equal(kinds.kind, "boot");
  assert.equal(K2Card.splitLink(golden.boot_lz.link).kind, "boot");
});

test("decodePdo agrees with the decoder of tools/pd_trace.py on every type", () => {
  const t = (raw) => K2Records.decodePdo(raw)[1];
  assert.equal(t(0x0001912C), "fixed 5 V 3 A");
  assert.equal(t(0), "empty (all-zero word, padding)");
  assert.equal(t(0xC0A0C8B4 >>> 0).startsWith("PPS"), true);
  assert.match(t(0xD0000000 >>> 0), /^EPR-AVS/);
  assert.match(t(0xE0000000 >>> 0), /^SPR-AVS/);
  assert.match(t(0xF0000000 >>> 0), /^APDO\(reserved\) 0xF0000000/);
  assert.match(t(0x4000A0C8), /^battery/);
  assert.match(t(0x8000A0C8 >>> 0), /^variable/);
});
