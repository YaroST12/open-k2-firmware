// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// tools/web/chargerfile.js against tools/charger_export.py's outputs (tests/fixtures/charger_export_golden.json, frozen from the Python
// tool on a fake K2 answering CARDS / PD_SPEC from fixture bytes): the same entry and note for every --pdspec mode, the same merges
// (refresh in place, sibling lists stack, another charger refused, the stored PD Spec run kept), the slug, and the validator on
// real files and on hostile ones.
import { test } from "node:test";
import assert from "node:assert/strict";
import { createRequire } from "node:module";
import { readFileSync, writeFileSync, mkdirSync, mkdtempSync, rmSync, existsSync } from "node:fs";
import path from "node:path";
import { main as exportMain } from "../tools/charger_export.mjs";

const require = createRequire(import.meta.url);
const F = require("../tools/web/chargerfile.js");
const P = require("../tools/web/k2proto.js");
const G = JSON.parse(readFileSync(new URL("./fixtures/charger_export_golden.json", import.meta.url), "utf8"));
const fx = (s) => JSON.parse(readFileSync(new URL("./fixtures/chargers/" + s + "/charger.json", import.meta.url), "utf8"));
const hex = (h) => Uint8Array.from((h || "").match(/../g) || [], (x) => parseInt(x, 16));
const deepHex = readFileSync(new URL("./fixtures/deep_form31.hex", import.meta.url), "utf8").trim();

// The Python test's fake K2, op for op: chunked get / steps / deep, list sidecars, provenance, the PD Spec blob in 40-byte pieces.
// saved: card no -> the hex of the run saved with it (PD_SPEC op 4; none = total 0).
export function fakeK2(cards, specHex, saved) {
  const spec = hex(specHex), deep = hex(deepHex);
  const chunk = (b, k) => Uint8Array.from([0, k, ...b.slice(48 * k, 48 * (k + 1))]);
  const answer = (cmd, p) => {
    if (cmd === P.CMD.PD_SPEC) {
      const op4 = p[0] === 4, blob = op4 ? hex((saved || {})[p[1] | (p[2] << 8)] || "") : spec;
      const at = op4 ? p[3] | (p[4] << 8) : p[1] | (p[2] << 8), part = blob.slice(at, at + 40);
      return Uint8Array.from([at & 255, at >> 8, blob.length & 255, blob.length >> 8, part.length, ...part]);
    }
    const op = p[0], no = p.length > 2 ? p[1] | (p[2] << 8) : 0;
    if (op === 0) {
      const nos = Object.keys(cards).map(Number).sort((a, b) => a - b);
      return Uint8Array.from([0, nos.length, nos.length, ...nos.flatMap((n) => [n & 255, n >> 8])]);
    }
    const c = cards[no];
    if (!c) return Uint8Array.from([2]);
    if (op === 1) return chunk(hex(c.payload), p[3]);
    if (op === 6) return c.tag ? hex(c.tag) : Uint8Array.from([2]);
    if (op === 8) { const r = (c.prov || {})[p[3]]; return r ? Uint8Array.from([0, ...hex(r)]) : Uint8Array.from([2]); }
    if (op === 9) return c.ident ? Uint8Array.from([0, ...hex(c.ident)]) : Uint8Array.from([2]);
    const blob = op === 5 ? (c.steps ? hex(c.steps) : null) : op === 7 && c.deep ? deep : null;
    return blob ? chunk(blob, p[3]) : Uint8Array.from([2]);
  };
  const link = { calls: 0, call: async (cmd, p) => { link.calls++; return { payload: answer(cmd, Uint8Array.from(p || [])) }; } };
  return new P.K2Remote(link);
}
const plain = (v) => JSON.parse(JSON.stringify(v));

test("the charger identity decodes and validates as the Python tool", () => {
  assert.ok(G.ident.length >= 8 && G.ident_checks.length >= 10);
  for (const c of G.ident) assert.deepEqual(plain(P.decodeIdent(hex(c.hex))), c.decoded, c.hex);
  for (const c of G.ident_checks) assert.deepEqual(F.identErrors(c.in, "identity"), c.errors, JSON.stringify(c.in));
});

test("every export case equals the Python tool's entry and note", async () => {
  assert.ok(G.export.length >= 9);
  for (const c of G.export) {
    const wire = c.bare ? G.wire.bare : G.wire.cards;
    const cards = c.bare ? wire : Object.fromEntries(c.cards.map((n) => [n, wire[n]]));
    const r = await F.read(fakeK2(cards, c.spec || ""), c.no, { pdspec: c.pdspec, today: G.wire.day });
    assert.deepEqual(plain(r.entry), c.entry, c.name);
    assert.equal(r.note, c.note, c.name);
  }
});

// The K2 keeps the run with its card (PD_SPEC op 4) since 2026-12-09: after a reboot, a flash or another charger's run, Publish still
// takes the card's own run, and the raw records carry it to the bot's rebuild. Real data: card 1 (Baseus 140W) and its run.
test("auto takes the run saved with the card; the raw records carry it", async () => {
  const real = JSON.parse(readFileSync(new URL("./fixtures/k2raw_card1_140w.json", import.meta.url), "utf8"));
  const fh = readFileSync(new URL("./fixtures/pdspec/psc3_fh22_140w.hex", import.meta.url), "utf8").trim();
  const blob = hex(fh);
  const link = { call: async (cmd, p) => {
    p = Array.from(p || []);
    if (cmd === P.CMD.PD_SPEC && p[0] === 4) {
      const b = (p[1] | (p[2] << 8)) === real.no ? blob : new Uint8Array(0), at = p[3] | (p[4] << 8), part = b.slice(at, at + 48);
      return { payload: Uint8Array.from([at & 255, at >> 8, b.length & 255, b.length >> 8, part.length, ...part]) };
    }
    const x = real.answers[cmd + ":" + Buffer.from(p).toString("hex")];
    if (!x) throw new Error("not recorded " + cmd + ":" + Buffer.from(p).toString("hex"));
    return { payload: hex(x.ans) };
  } };
  const r = await F.capture(new P.K2Remote(link), real.no, { pdspec: "auto", today: "2026-12-09" });
  assert.equal(r.note, null);
  assert.ok(r.entry.pdspec, "the saved run is in the entry");
  assert.equal(r.entry.pdspec.fp, 0xF9B73CB9);
  assert.deepEqual(plain(r.entry.pdspec), plain(P.decodePdSpecBlob(blob)));
  assert.ok(r.records.some((x) => x.cmd === P.CMD.PD_SPEC && x.req[0] === 4), "op 4 answers are kept");
  assert.equal(JSON.stringify(await F.rebuild(F.rawBytes(r.records, r.entry, real.no))), JSON.stringify({ format: F.FORMAT, lists: [r.entry] }));
  // an older build answers op 4 BadArg: no run, the same note as before
  const old = { call: async (cmd, p) => {
    if (cmd === P.CMD.PD_SPEC && p[0] === 4) throw new P.RemoteError(3, cmd);
    return link.call(cmd, p);
  } };
  const o = await F.read(new P.K2Remote(old), real.no, { pdspec: "auto", today: "2026-12-09" });
  assert.equal(o.entry.pdspec, null);
  assert.equal(o.note, "no PD Spec run on the K2");
});

test("a list with no charger id (sid 0) has no siblings and names no charger", async () => {
  const cards = plain(G.wire.cards);
  for (const n of Object.keys(cards)) if (cards[n].tag) cards[n].tag = cards[n].tag.slice(0, 16) + "00000000" + cards[n].tag.slice(24);
  const no = Number(Object.keys(cards).find((n) => cards[n].tag));
  const r = await F.read(fakeK2(cards, ""), no, { pdspec: "no", today: G.wire.day });
  assert.equal(r.entry.card.list.sid, 0);
  assert.deepEqual(r.entry.lists.map((t) => t.no), [no]);
  const others = Object.keys(cards).map(Number).filter((n) => n !== no && cards[n].tag);
  assert.ok(others.length > 0);
  for (const o of others) {
    const e = (await F.read(fakeK2(cards, ""), o, { pdspec: "no", today: G.wire.day })).entry;
    if (e.card.fp === r.entry.card.fp) continue;
    assert.equal(F.holds({ lists: [r.entry] }, e), false, "card " + o);
  }
});

test("merges as the Python tool: refresh in place, siblings stack, another charger refused, force starts over, stored run kept", async () => {
  let file = null;
  for (const [i, s] of G.merge.entries()) {
    const { entry } = await F.read(fakeK2(G.wire.cards, s.spec), s.no, { pdspec: s.pdspec, today: G.wire.day });
    if (s.refused) { assert.throws(() => F.merge(entry, file, s.force), (e) => e.refused, "step " + i); continue; }
    const r = F.merge(entry, file, s.force);
    file = plain(r.file);
    assert.equal(r.note, s.note, "step " + i);
    assert.equal(file.format, s.format);
    assert.deepEqual(file.lists.map((e) => ({ no: e.card.no, has_pdspec: !!e.pdspec, pdspec_fp: e.pdspec ? e.pdspec.fp ?? null : null })), s.lists, "step " + i);
    assert.deepEqual(F.validate(file), [], "step " + i);
  }
});

test("the merge says what it did", async () => {
  const k = fakeK2(G.wire.cards, "");
  const a = (await F.read(k, 3, { pdspec: "no", today: "2026-12-07" })).entry, b = (await F.read(k, 9, { pdspec: "no", today: "2026-12-07" })).entry;
  const r1 = F.merge(a, null), r2 = F.merge(b, r1.file), r3 = F.merge(plain(a), r2.file);
  assert.deepEqual([r1.action.kind, r2.action.kind, r3.action.kind], ["new", "add", "replace"]);
  assert.equal(r3.action.fp, a.card.fp);
});

test("place without a name: this charger's <slug> or <slug>-N folder, else the first free one", () => {
  const b = fx("bench-100w"), mine = b.lists[1], other = plain(fx("desk-65w"));
  other.lists[0].card.fp = "0BADBEEF"; other.lists[0].lists = []; delete other.lists[0].card.list;
  const at = (folders) => F.place(mine, "x", (s) => folders[s] || null);
  const so = (r) => ({ slug: r.slug, old: r.old });
  assert.deepEqual(so(at({})), { slug: "x", old: null });
  assert.match(at({}).why, /no brand \+ model/);
  assert.deepEqual(so(at({ x: other })), { slug: "x-2", old: null });
  assert.match(at({ x: other }).why, /x holds another charger/);
  assert.equal(at({ x: other, "x-3": b }).slug, "x-3", "its own folder wins over a free one before it");
  assert.equal(at({ x: other, "x-2": other, "x-4": other }).slug, "x-3", "the first gap");
  assert.equal(at({ x: b, "x-2": b }).slug, "x");
  const full = {}; for (let n = 1; n <= 99; n++) full[n === 1 ? "x" : "x-" + n] = other;
  assert.throws(() => at(full), (e) => e.refused);
  assert.ok(F.holds(b, mine) && !F.holds(other, mine) && !F.holds(null, mine));
});

// User 2026-12-08: the brand + model name decides the folder: the same name the same folder (its lists merged by fingerprint +
// identity), another name with the same PDOs its own; a brand + model number already in another folder is warned about, not merged.
test("place by name: the same name the same folder, the same brand + model number its folder, conflicts refused", () => {
  const b = fx("bench-100w"), mine = b.lists[1], other = plain(fx("desk-65w"));
  other.lists[0].card.fp = "0BADBEEF"; other.lists[0].lists = []; delete other.lists[0].card.list;
  const folders = { "baseus-fh22": Object.assign(plain(other), { meta: { brand: "Baseus", model: "FH22", model_no: "E01255" } }) };
  const read = (s) => folders[s] || null, all = Object.keys(folders);
  const r = F.place(mine, "baseus-fh22", read, all, { brand: "Baseus", model: "FH22" });
  assert.equal(r.slug, "baseus-fh22"); assert.equal(r.old, folders["baseus-fh22"]); assert.equal(r.warn, null);
  assert.match(r.why, /this brand \+ model's folder/);
  const merged = F.merge(plain(mine), r.old, false, true);   // another charger's lists: still this name's folder
  assert.equal(merged.action.kind, "add");
  assert.deepEqual(F.validate(merged.file), []);
  assert.throws(() => F.merge(plain(mine), r.old, false, false), (e) => e.refused, "without a name another charger is refused");
  // issue #5: the same brand + model number under another name is that charger: its folder, its published name
  const n = F.place(mine, "baseus-enerfill-140w", read, all, { brand: " baseus ", model: "EnerFill 140W", model_no: "e01255" });
  assert.deepEqual([n.slug, n.old, n.warn, n.published], ["baseus-fh22", folders["baseus-fh22"], null, { brand: "Baseus", model: "FH22", model_no: "E01255" }]);
  assert.equal(n.why, "this brand + model number's folder: published as Baseus FH22; given as baseus EnerFill 140W");
  assert.equal(F.place(mine, "baseus-x", read, all, { brand: "Baseus", model: "X", model_no: "E9" }).slug, "baseus-x");
  // the number under another brand, or in two folders (the name's own and another): refused, the folders named
  assert.throws(() => F.place(mine, "anker-x", read, all, { brand: "Anker", model: "X", model_no: "E01255" }),
    (e) => e.refused && e.message === "model number E01255 is published under another brand (baseus-fh22: Baseus): check it, or edit by hand");
  folders["baseus-y"] = Object.assign(plain(other), { meta: { brand: "Baseus", model: "Y" } });
  assert.throws(() => F.place(mine, "baseus-y", read, Object.keys(folders), { brand: "Baseus", model: "Y", model_no: "E01255" }),
    (e) => e.refused && e.message === "model number E01255 is in two folders (baseus-y, baseus-fh22): edit by hand");
});

test("the list key: fingerprint + identity VID:PID; a list without identity is replaced by its identity", async () => {
  const k = fakeK2(G.wire.cards, "");
  const a = (await F.read(k, 3, { pdspec: "no", today: "2026-12-07" })).entry;
  assert.equal(F.identKey(a.card), "2B01:0020");
  const old = plain(a); delete old.card.identity;
  const r1 = F.merge(plain(a), { format: 2, lists: [old] }, false, true);
  assert.equal(r1.action.kind, "replace");
  assert.equal(r1.file.lists[0].card.identity.outcome, "ack");
  const nak = plain(a); nak.card.identity = { outcome: "nak", vdos: [], vid: null, pid: null, xid: null, bcd: null, ufp: null, dfp: null, certified: null };
  assert.equal(F.merge(nak, r1.file, false, true).action.kind, "replace", "a NAK names no VID:PID: the same list");
  const twin = plain(a); twin.card.identity = Object.assign({}, a.card.identity, P.identFields([0x01800001, 0, 0x00010000]), { vdos: [0x01800001, 0, 0x00010000] });
  const r3 = F.merge(twin, r1.file, false, true);
  assert.equal(r3.action.kind, "add", "the same PDOs, another identity: another list");
  assert.deepEqual(F.validate(r3.file), []);
  r3.file.lists[1].card.identity = a.card.identity;
  assert.ok(F.validate(r3.file).some((e) => /the same list twice/.test(e)));
  const bad = plain(r1.file); bad.lists[0].card.identity.vid = 1;
  assert.ok(F.validate(bad).some((e) => /identity.vid: does not match the VDOs/.test(e)));
});

test("auto keeps only this list's own run", () => {
  const card = { fp: "1A2B3C4D" };
  assert.ok(F.sameList(card, { fp: 0x1A2B3C4D }));
  assert.ok(!F.sameList(card, { fp: 0x0BADF009 }));
  assert.ok(!F.sameList(card, { fp: 0 }));
  assert.ok(!F.sameList(card, { fp: null }));
});

test("slug from the card title, as the Python tool", () => {
  for (const [card, slug] of G.slugs) assert.equal(F.slugOf(card), slug);
  assert.equal(F.slugOf({ name: "../../etc N3", no: 3 }), "etc");
  for (const [card] of G.slugs) assert.match(F.slugOf(card), F.SLUG);
});

test("the download name and the prefilled issue", () => {
  const e = G.export[0].entry;
  assert.equal(F.fileName(e), F.slugOf(e.card) + "-card3.json");
  const u = new URL(F.issueUrl("owner/repo", e));
  assert.equal(u.origin + u.pathname, "https://github.com/owner/repo/issues/new");
  assert.equal(u.searchParams.get("template"), "add-charger.yml");
  assert.match(u.searchParams.get("title"), /^Add charger: /);
  assert.doesNotMatch(u.searchParams.get("title"), / N3$/);
});

test("list sidecars read as the Python tool: up to 11 words (a whole EPR list)", async () => {
  assert.ok(G.tags.length >= 5 && G.tags.some((t) => t.decoded && t.decoded.n === 9) && G.tags.some((t) => t.decoded === null));
  for (const t of G.tags) assert.deepEqual(plain(await F.cardTag(fakeK2({ 1: { payload: G.wire.cards[3].payload, tag: t.hex } }), 1)), t.decoded, t.hex);
});

test("a listed-only EPR list reads, validates and is refused where it cannot be", () => {
  assert.ok(G.tags.some((t) => t.decoded && t.decoded.listed === true), "the golden pins a listed list");
  assert.ok(G.tags.every((t) => !t.decoded || t.decoded.listed === undefined || t.decoded.n > 7));
  const e = plain(G.export.find((c) => c.name === "listed epr list").entry);
  assert.equal(e.card.list.listed, true); assert.equal(e.lists[0].listed, true);
  assert.deepEqual(F.validate({ format: 2, lists: [e] }), G.publish.find((c) => c.name === "listed epr list").errors, "a Light run: refused for its level only");
  const bad = (f) => F.validate(f).filter((m) => /\.listed/.test(m));
  let f = { format: 2, lists: [plain(e)] }; f.lists[0].card.list.listed = false;
  assert.ok(bad(f).length, "only true");
  f = { format: 2, lists: [plain(e)] }; f.lists[0].card.list.listed = 1;
  assert.ok(bad(f).length, "a boolean");
  f = { format: 2, lists: [plain(e)] }; Object.assign(f.lists[0].card.list, { n: 6, pdos: e.card.list.pdos.slice(0, 6) });
  assert.ok(bad(f).length, "only on an EPR list");
});

test("the validator takes an EPR list and refuses a list longer than PD allows", () => {
  const e = G.export.find((c) => c.name === "epr list").entry;
  assert.equal(e.card.list.n, 9);
  assert.deepEqual(F.validate({ format: 2, lists: [e] }), []);
  const bad = (f) => F.validate(f).filter((m) => /\.pdos|\.n:/.test(m));
  let f = { format: 2, lists: [plain(e)] }; f.lists[0].card.list.pdos.push(0, 0, 0); f.lists[0].card.list.n = 12;
  assert.ok(bad(f).length, "12 words");
  f = { format: 2, lists: [plain(e)] }; f.lists[0].card.list.n = 6;
  assert.ok(bad(f).some((m) => /not n words/.test(m)), "n is not the word count");
});

test("the validator takes every real file", () => {
  for (const s of ["bench-100w", "desk-65w", "pocket-30w"]) assert.deepEqual(F.validate(fx(s)), [], s);
  for (const c of G.publish) assert.deepEqual(F.validate(c.file), c.errors, c.name);
});

test("PD chargers, Deep runs only: publishErrors equals the Python tool's, validate refuses the rest", () => {
  assert.ok(G.publish.some((c) => c.errors.length) && G.publish.some((c) => !c.errors.length));
  for (const c of G.publish) assert.deepEqual(F.publishErrors(c.file), c.errors, c.name);
  assert.ok(G.publish.some((c) => c.errors.some((m) => /\.card\.pdos: card \d+ has no USB PD/.test(m))), "the golden pins a no-PD card");
  assert.equal(F.publishError({ no: 4, level: "deep", pdos: 0 }), "card 4 has no USB PD: " + F.PD_ONLY);
  assert.equal(F.publishError({ no: 4, level: "light" }), "card 4 has no USB PD: " + F.PD_ONLY, "no PD first, whatever the level");
  assert.equal(F.publishError({ no: 4, level: "deep", pdos: 3 }), null);
  assert.equal(F.PD_ONLY, "the charger database takes PD chargers only for now");
  assert.equal(F.publishError({ no: 4, level: "Deep", pdos: 1 }), null, "the dashboard's spelling");
  assert.equal(F.publishError({ no: 4, level: "Light", pdos: 1 }), "card 4 is a light run: " + F.DEEP_ONLY);
  assert.match(F.DEEP_ONLY, /^the charger database takes Deep runs only \(run a Deep test/);
  assert.match(F.DEEP_ONLY, /latest run/, "an earlier Deep run of the card does not count");
  for (const s of ["bench-100w", "desk-65w", "pocket-30w", "baseus-140w"]) assert.deepEqual(F.publishErrors(fx(s)), [], s);
});

test("charger_export.mjs refuses a Light or Medium run and writes nothing", () => {
  const root = new URL("..", import.meta.url).pathname;
  mkdirSync(path.join(root, "runs"), { recursive: true });
  const td = mkdtempSync(path.join(root, "runs", "chargerexport-test-"));
  try {
    const msgs = [], out = { log: (m) => msgs.push(m), error: (m) => msgs.push(m) }, dir = path.join(td, "out");
    const name = ["--brand", "Bench", "--model", "100W", "--ports", "1C"];
    for (const [lvl, word] of [["light", "a light"], [undefined, "a medium"], ["Light", "a light"], ["deep", null]]) {
      const f = fx("bench-100w"); f.lists = [f.lists[0]];
      if (lvl === undefined) delete f.lists[0].card.level; else f.lists[0].card.level = lvl;
      if (!word) f.lists[0].card.pdos = 0;   // a Deep run on a charger with no USB PD
      const p = path.join(td, "x.json"); writeFileSync(p, JSON.stringify(f));
      assert.equal(exportMain([p, "--out-dir", dir].concat(name), out), 1, String(lvl));
      const want = word ? " is " + word + " run: the charger database takes Deep runs only (run a Deep test" : " has no USB PD: the charger database takes PD chargers only for now";
      assert.ok(msgs.some((m) => m.startsWith("not written: ") && m.includes("card " + f.lists[0].card.no + want)), msgs.join("\n"));
      assert.equal(existsSync(dir), false, "nothing written");
    }
  } finally { rmSync(td, { recursive: true, force: true }); }
});

test("the validator refuses hostile and broken files", () => {
  const good = () => fx("bench-100w");
  const bad = (name, f) => { const errs = F.validate(f); assert.ok(errs.length, name); assert.ok(errs.length <= 20, name); };
  bad("not an object", []);
  bad("null", null);
  bad("no lists", { format: 2, lists: [] });
  bad("format", Object.assign(good(), { format: 3 }));
  bad("extra top key", Object.assign(good(), { slug: "x" }));
  let f = good(); f.lists[0].evil = 1; bad("extra entry key", f);
  f = good(); f.lists[0].card.fp = "../x"; bad("fp", f);
  f = good(); f.lists[0].card.no = -1; bad("card no", f);
  f = good(); f.lists[0].card.name = "x".repeat(21); bad("long name", f);
  f = good(); f.lists[0].exported = "<b>"; bad("date", f);
  f = good(); f.lists[0].card.notes = "x".repeat(401); bad("long string", f);
  f = good(); f.lists[0].card.list.pdos = new Array(17).fill(1); bad("pdos", f);
  f = good(); f.lists[0].lists[0].fp = 2 ** 33; bad("u32", f);
  f = good(); f.lists[0].pdspec.tally = { pass: "1" }; bad("tally", f);
  f = good(); f.lists[0].card.x = JSON.parse('{"__proto__": {"polluted": 1}}'); bad("__proto__", f);
  assert.equal({}.polluted, undefined);
  f = good(); f.lists[0].card["bad key"] = 1; bad("key charset", f);
  f = good(); let d = {}; const top = d; for (let i = 0; i < 40; i++) d = d.x = {}; f.lists[0].deep = top; bad("depth", f);
  f = good(); f.lists[0].steps = new Array(5000).fill(0); bad("array size", f);
  f = good(); f.lists = new Array(17).fill(f.lists[0]); bad("list count", f);
  f = good(); f.lists[1] = plain(f.lists[0]); bad("same list twice", f);
  f = good(); const o = plain(fx("desk-65w").lists[0]); o.card.list = undefined; delete o.card.list; o.lists = []; f.lists.push(o); bad("another charger", f);
  f = good(); f.lists[0].card.big = new Array(1000).fill(0).map(() => new Array(300).fill(0)); bad("too many values", f);
});

test("tools/charger_export.mjs merges a saved file: new, sibling, refresh, another charger refused, --force, bad input", () => {
  const root = new URL("..", import.meta.url).pathname;
  mkdirSync(path.join(root, "runs"), { recursive: true });
  const td = mkdtempSync(path.join(root, "runs", "chargerexport-test-"));
  try {
    const b = fx("bench-100w"), put = (name, f) => { const p = path.join(td, name); writeFileSync(p, JSON.stringify(f)); return p; };
    const msgs = [], out = { log: (m) => msgs.push(m), error: (m) => msgs.push(m) }, dir = path.join(td, "out");
    const one = put("a.json", { format: 2, lists: [b.lists[0]] }), two = put("b.json", { format: 2, lists: [b.lists[1]] });
    const read = (s) => JSON.parse(readFileSync(path.join(dir, s, "charger.json"), "utf8"));
    const name = ["--brand", "Bench", "--model", "100W", "--ports", "1C"];
    assert.equal(exportMain([one, "--out-dir", dir], out), 1, "no name: refused, as the form");
    assert.match(msgs.at(-1), /brand and model are needed/);
    assert.equal(exportMain([one, "--out-dir", dir].concat(name), out), 0);
    assert.equal(exportMain([two, "--out-dir", dir, "--brand", "Bench", "--model", "100W"], out), 1, "a second list with the same (empty) setup");
    assert.match(msgs.at(-1), /have the same test setup/);
    assert.equal(exportMain([two, "--out-dir", dir, "--brand", "Bench", "--model", "100W", "--port", "C2"], out), 0, "the name's folder keeps its facts");
    assert.equal(exportMain([one, "--out-dir", dir, "--brand", "Bench", "--model", "100W"], out), 0);
    const b2 = Object.assign({ format: 2, meta: { brand: "Bench", model: "100W", ports: "1C" } }, { lists: plain(b).lists });
    b2.lists[1].meta = { port: "C2" };
    assert.deepEqual(read("bench-100w"), b2, "both lists, in order, refresh in place");
    const o = plain(fx("desk-65w"));
    o.lists[0].card.name = "Bench 100W"; o.lists[0].card.fp = "0BADBEEF"; o.lists[0].lists = []; delete o.lists[0].card.list;
    const other = put("c.json", o);
    assert.equal(exportMain([other, "--out-dir", dir, "--slug", "bench-100w"], out), 1, "--slug without a name: refused");
    assert.equal(exportMain([other, "--out-dir", dir, "--slug", "bench-100w", "--force"].concat(name), out), 0);
    assert.equal(read("bench-100w").lists[0].card.fp, "0BADBEEF");
    assert.equal(exportMain([put("d.json", { format: 2, lists: [] }), "--out-dir", dir], out), 1);
    assert.equal(exportMain([one, "--slug", "../x", "--out-dir", dir], out), 2);
    assert.equal(exportMain([], out), 2);
  } finally { rmSync(td, { recursive: true, force: true }); }
});

// ---- the user's facts (file.meta, each list's meta) ---------------------------------------------------------------------------
test("the user's facts: applyMeta, the messages and the folder base equal the Python tool's", () => {
  assert.ok(G.meta.length >= 7);
  for (const c of G.meta) {
    if (c.out && c.entry) {   // a refresh through merge keeps the charger's and the list's facts
      assert.deepEqual(plain(F.merge(plain(c.entry), plain(c.old)).file), c.out, c.name);
      continue;
    }
    if (c.out) {
      const out = F.applyMeta(c.file, c.meta, c.list_meta, c.whole, c.fps);
      assert.deepEqual(out, c.out, c.name);
      assert.equal(F.baseOf(out), c.base, c.name);
    }
    assert.deepEqual(F.metaErrors(c.out || c.file), c.errors, c.name);
    if (c.submit !== undefined) assert.deepEqual(F.submitErrors(c.file), c.submit, c.name);
  }
});

test("the list key: PDOs + identity + setup (variant in it); no setup on a side matches by PDOs + identity, as Python", () => {
  assert.deepEqual(G.keys.map((k) => k.same), [true, true, true, false, false, true, false]);
  for (const k of G.keys) assert.equal(F.sameEntry(k.a, k.b), k.same, JSON.stringify([k.a.meta, k.b.meta]));
});

test("two lists with one setup are refused when either is new, named as the Python tool names them", () => {
  assert.equal(G.clash.length, 3);
  for (const c of G.clash) assert.deepEqual(F.setupClashes(c.file, c.fps), c.errors, JSON.stringify(c.fps));
  assert.equal(G.clash[0].errors.length, 0, "an older published pair alone");
  assert.match(G.clash[1].errors[0], /^list 1 \(card 3, [0-9A-F]{8}\) and list 2 \(card 9, [0-9A-F]{8}\) have the same test setup/);
  const f = F.fillListMeta({ format: 2, lists: [{ card: { fp: "1" } , meta: { port: "C2", other_ports: true, other_ports_what: "A1 phone" } }, { card: { fp: "2" } }] },
    { port: "C1", other_ports: false, cable_used: "X" });
  assert.deepEqual(f.file.lists.map((e) => e.meta), [{ port: "C2", other_ports: true, other_ports_what: "A1 phone", cable_used: "X" }, { port: "C1", other_ports: false, cable_used: "X" }]);
  assert.deepEqual(f.unused, [{ list: 0, field: "port", kept: "C2", form: "C1" }, { list: 0, field: "other_ports", kept: true, form: false }]);
});

test("the validator takes the facts and refuses a bad one; an old file without them still loads", () => {
  const b = fx("baseus-140w");
  assert.deepEqual(F.validate(b), [], "the real export with its facts");
  assert.deepEqual(F.validate(fx("desk-65w")), [], "a file from before the facts");
  const bad = (f, re) => assert.ok(F.validate(f).some((e) => re.test(e)), re + ": " + F.validate(f).join("; "));
  bad(Object.assign(plain(b), { meta: "x" }), /meta: not an object/);
  bad(Object.assign(plain(b), { meta: { brand: "B" } }), /brand and model are needed/);
  bad(Object.assign(plain(b), { meta: Object.assign({}, b.meta, { link: "data:text/html,x" }) }), /link: not an https link/);
  bad(Object.assign(plain(b), { meta: Object.assign({}, b.meta, { photo: "label.svg" }) }), /photo: not label/);
  const l = plain(b); l.lists[0].meta.port = "x".repeat(41); bad(l, /port: not a text of 1 to 40/);
  const l2 = plain(b); l2.lists[0].meta.port = "C1\nA1"; bad(l2, /port: holds control characters/);
  assert.equal(F.photoType(Uint8Array.from(readFileSync(new URL("./fixtures/chargers/baseus-140w/label.png", import.meta.url)))), "png");
  assert.equal(F.photoType(Uint8Array.from([0x47, 0x49, 0x46, 0x38, 0x39, 0x61, 0, 0, 0, 0, 0, 0])), null);
  assert.equal(F.baseOf(b), "baseus-enerfill-fh22-2c1a-140w");
  assert.equal(F.baseOf(fx("desk-65w")), "desk-65w", "no facts: the K2's title");
  assert.equal(F.baseOf({ meta: { brand: "../..", model: "<x>" }, lists: [{ card: { name: "Y", no: 1 } }] }), "x");
});

test("the prefilled issue carries every text setup field the user typed, not the dropdown, nothing else", () => {
  const e = G.export[0].entry;
  const all = { port: "C1", other_ports: true, other_ports_what: "A1 phone", cable_used: "Baseus 240W", notes: "warm & quiet" };
  const u = new URL(F.issueUrl("o/r", e, all));
  for (const k of ["port", "other_ports_what", "cable_used", "notes"]) assert.equal(u.searchParams.get(k), all[k], k);
  // GitHub prefills text fields only; the form preselects "No" (issue #5)
  assert.equal(u.searchParams.get("other_ports"), null);
  assert.equal(new URL(F.issueUrl("o/r", e, { other_ports: false })).searchParams.get("other_ports"), null);
  const none = new URL(F.issueUrl("o/r", e, {}));
  assert.deepEqual([...none.searchParams.keys()], ["template", "title"], "nothing typed: no field prefilled");
  for (const k of ["brand", "model", "model_no", "ports", "version", "link"]) assert.equal(u.searchParams.get(k), null, k + ": the dashboard has no such fact");
});

// User 2026-12-09: the form's link carries the K2's raw records, not the file; the bot rebuilds the file Publish saves from them with
// the same read(). Checked on the golden wire cases and a real Deep card (card 1, Baseus 140W, as the K2 answered).
function cacheK2(answers) {
  const link = { call: async (cmd, p) => {
    const x = answers[cmd + ":" + Buffer.from(p || []).toString("hex")];
    if (!x) { if (cmd === P.CMD.PD_SPEC) return { payload: new Uint8Array([0, 0, 0, 0, 0]) }; throw new Error("not recorded"); }
    if (x.err !== undefined) throw new P.RemoteError(x.err, cmd);
    return { payload: hex(x.ans) };
  } };
  return new P.K2Remote(link);
}
test("raw records: rebuild equals Publish's file (golden cases, a real Deep card), the link takes them under URL_MAX, damage is one error", async () => {
  const S = await import("../tools/charger_submission.mjs");
  const zlib = await import("node:zlib");
  const meta = { port: "C1", other_ports: false, cable_used: "Anker 240W USB-C (EPR 5A 50V)", notes: "UFCS 5.5-11V 4A on C1" };
  const real = JSON.parse(readFileSync(new URL("./fixtures/k2raw_card1_140w.json", import.meta.url), "utf8"));
  const cases = G.export.filter((c) => c.cards).map((c) => [c.name, fakeK2(Object.fromEntries(c.cards.map((n) => [n, G.wire.cards[n]])), c.spec || ""), c.no])
    .concat([["real card 1", cacheK2(real.answers), real.no]]);
  let sawSpec = false, sawSteps = false;
  for (const [name, k2, no] of cases) {
    const r = await F.capture(k2, no, { pdspec: "auto", today: "2026-12-09" });
    r.entry.meta = meta;
    const want = JSON.stringify({ format: F.FORMAT, lists: [r.entry] });
    assert.equal(JSON.stringify(await F.rebuild(F.rawBytes(r.records, r.entry, no))), want, name);
    const pack = await F.packRaw(r.records, r.entry, no);
    assert.match(pack, new RegExp("^" + F.RAW_HEAD + "\\n[A-Za-z0-9_-]+$"));
    assert.equal((await S.pastedFile(pack)).toString("utf8"), want, name + ": the bot's rebuild");
    assert.equal((await S.pastedFile("```\n" + pack.replace("\n", "\r\n  ") + "\n```")).toString("utf8"), want, "fenced, whitespace");
    const l = F.issueLink("o/r", r.entry, meta, pack);
    assert.equal(l.packed, true, name + ": " + l.url.length + " chars");
    assert.ok(l.url.length <= F.URL_MAX);
    sawSpec = sawSpec || !!r.entry.pdspec; sawSteps = sawSteps || !!(r.entry.steps && r.entry.deep);
    if (name === "real card 1") process.stdout.write("# real card 1: file " + want.length + " B, records " + F.rawBytes(r.records, r.entry, no).length + " B, link " + l.url.length + "\n");
  }
  assert.ok(sawSpec && sawSteps, "a case with a PD Spec run and one with steps + Deep");
  // without meta: none in the rebuilt file either
  const r0 = await F.capture(cacheK2(real.answers), 1, { pdspec: "auto", today: "2026-12-09" });
  assert.equal(JSON.stringify(await F.rebuild(F.rawBytes(r0.records, r0.entry, 1))), JSON.stringify({ format: F.FORMAT, lists: [r0.entry] }));
  // over URL_MAX: no records in the link (the user pastes)
  const fat = F.RAW_HEAD + "\n" + "A".repeat(F.URL_MAX);
  const lf = F.issueLink("o/r", r0.entry, {}, fat);
  assert.equal(lf.packed, false);
  assert.equal(new URL(lf.url).searchParams.get("file"), null);
  // cut, damaged, not deflate, not records
  const good = await F.packRaw(r0.records, r0.entry, 1);
  const junk = F.RAW_HEAD + "\n" + zlib.deflateRawSync(Buffer.from("hello")).toString("base64url");
  for (const bad of [good.slice(0, good.length - 10), good.slice(0, -3) + "!!!", F.RAW_HEAD + "\n", F.RAW_HEAD + "\nAAAA", junk])
    await assert.rejects(S.pastedFile(bad), /charger records in the form are cut or damaged/, JSON.stringify(bad.slice(-20)));
  // long notes stay out of the link (the file holds them), said
  const n = F.issueLink("o/r", G.export[0].entry, { port: "C1", notes: "\u{e9}".repeat(2000) }, null);
  assert.equal(n.cut, true);
  assert.ok(n.url.length <= F.URL_MAX);
  assert.equal(new URL(n.url).searchParams.get("notes"), null);
  assert.equal(new URL(n.url).searchParams.get("port"), "C1");
});

test("charger_export.mjs writes the flags as the page reads them, names the folder, refuses a bad flag", () => {
  mkdirSync(new URL("../runs/", import.meta.url), { recursive: true });
  const dir = mkdtempSync(path.join(new URL("../runs/", import.meta.url).pathname, "export-meta-"));
  try {
    const saved = path.join(dir, "saved.json"), b = plain(fx("baseus-140w")), out = path.join(dir, "out"), png = new URL("./fixtures/chargers/baseus-140w/label.png", import.meta.url).pathname;
    delete b.meta; delete b.lists[0].meta;
    writeFileSync(saved, JSON.stringify(b));
    const quiet = { log() {}, error() {} };
    assert.equal(exportMain([saved, "--out-dir", out], quiet), 1, "no name: refused");
    assert.equal(exportMain([saved, "--out-dir", out, "--brand", "Baseus", "--model", "140W", "--ports", "3"], quiet), 0);
    assert.equal(exportMain([saved, "--out-dir", out, "--brand", "Baseus", "--model", "EnerFill FH22 2C1A 140W", "--model-no", "E01255", "--ports", "2c 1a", "--port", "C1",
                             "--other-ports", "no", "--cable-used", "Anker 240W USB-C (EPR 5A 50V)", "--notes", "USB-A: Xiaomi 11V 4A", "--photo", png], quiet), 0);
    const named = "baseus-enerfill-fh22-2c1a-140w";   // the name's folder; the title's one from the first export stays as it was
    const f = JSON.parse(readFileSync(path.join(out, named, "charger.json"), "utf8"));
    assert.deepEqual(JSON.parse(readFileSync(path.join(out, "baseus-140w/charger.json"), "utf8")).meta, { brand: "Baseus", model: "140W", ports: "3" });
    assert.deepEqual(f.meta, { brand: "Baseus", model: "EnerFill FH22 2C1A 140W", model_no: "E01255", ports: "2C1A", photo: "label.png" }, "the name's folder, the facts in");
    assert.deepEqual(f.lists[0].meta, { port: "C1", other_ports: false, cable_used: "Anker 240W USB-C (EPR 5A 50V)", notes: "USB-A: Xiaomi 11V 4A" });
    assert.deepEqual(readFileSync(path.join(out, named, "label.png")), readFileSync(png));
    const R = require("../tools/web/k2report.js");
    assert.equal(R.chargerRow(f).name, "Baseus EnerFill FH22 2C1A 140W", "the page reads what the tool wrote");
    const errs = [];
    const say = { log() {}, error(m) { errs.push(m); } };
    assert.equal(exportMain([saved, "--out-dir", out, "--brand", "Baseus", "--model", "EnerFill FH22 2C1A 140W", "--link", "javascript:x"], say), 1);
    assert.equal(exportMain([saved, "--out-dir", out, "--brand", "Baseus", "--model", "EnerFill FH22 2C1A 140W", "--ports", "2X"], say), 1);
    assert.equal(exportMain([saved, "--out-dir", out, "--brand", "Other", "--model", "One"], say), 1);
    assert.equal(exportMain([saved, "--out-dir", out, "--port", "x".repeat(41)], say), 1);
    assert.equal(exportMain([saved, "--out-dir", out, "--other-ports", "yes"], say), 2);
    assert.equal(exportMain([saved, "--out-dir", out, "--photo", saved], say), 2);
    assert.match(errs.join("\n"), /link: not an https link[\s\S]*ports: not a count[\s\S]*ports: needed[\s\S]*port: not a text of 1 to 40[\s\S]*--other-ports[\s\S]*not a PNG/);
    assert.ok(!existsSync(path.join(out, "other-one")), "a name without the ports writes nothing");
    const f2 = JSON.parse(readFileSync(path.join(out, named, "charger.json"), "utf8"));
    assert.deepEqual(f2, f, "a refused run writes nothing");
  } finally { rmSync(dir, { recursive: true, force: true }); }
});

// Imported lists (user 2026-12-08, tools/charger_import.py): the provenance's shape as the Python rule, taken by validate() in a committed
// file, refused on every submission path (importedErrors: the issue workflow, charger_export.mjs, the dashboard's Publish).
test("an imported list: validate takes its provenance, every submission path refuses it, as the Python rule", () => {
  const I = G.imported;
  assert.ok(I.shapes.some((c) => !c.errors.length) && I.shapes.some((c) => c.errors.length));
  for (const c of I.shapes) assert.deepEqual(F.importedShape(c.in, "lists[1].imported"), c.errors, JSON.stringify(c.in));
  assert.deepEqual(F.validate(I.file), [], "a committed file with an imported list is valid");
  assert.deepEqual(F.importedErrors(I.file), I.hand_only);
  assert.equal(F.HAND_ONLY, I.message);
  for (const c of I.shapes.filter((x) => x.errors.length)) {
    const f = plain(I.file); f.lists[1].imported = c.in;
    assert.deepEqual(F.validate(f), c.errors, "validate names a bad provenance: " + JSON.stringify(c.in));
  }
  assert.deepEqual(F.importedErrors({ format: 2, lists: [I.file.lists[0]] }), [], "an export without it is never refused for it");
});

test("charger_export.mjs refuses a file with an imported list and writes nothing", () => {
  const root = new URL("..", import.meta.url).pathname;
  mkdirSync(path.join(root, "runs"), { recursive: true });
  const td = mkdtempSync(path.join(root, "runs", "chargerexport-test-"));
  try {
    const msgs = [], out = { log: (m) => msgs.push(m), error: (m) => msgs.push(m) }, dir = path.join(td, "out");
    const p = path.join(td, "x.json"); writeFileSync(p, JSON.stringify(G.imported.file));
    assert.equal(exportMain([p, "--out-dir", dir, "--brand", "Bench", "--model", "100W", "--ports", "1C"], out), 1);
    assert.ok(msgs.some((m) => m.includes(G.imported.hand_only[0])), msgs.join("\n"));
    assert.equal(existsSync(dir), false, "nothing written");
  } finally { rmSync(td, { recursive: true, force: true }); }
});

test("the committed imported charger (Baseus FH22 100W) validates and keeps its provenance", () => {
  const f = JSON.parse(readFileSync(new URL("../docs/charger-tests/baseus-enerfill-fh22-1c-100w/charger.json", import.meta.url), "utf8"));
  assert.deepEqual(F.validate(f), []);
  assert.deepEqual(F.importedShape(f.lists[0].imported, "x"), []);
  assert.equal(F.importedErrors(f).length, 1, "a submission of it would be refused");
  assert.equal(F.baseOf(f), "baseus-enerfill-fh22-1c-100w", "the folder is the brand + model's");
  assert.equal(f.lists[0].card.level, "deep", "the backup's card is a Deep run");
});

test("a folder with an imported list: another list stacks beside it, a real export of the same list replaces it", () => {
  const I = plain(G.imported.file), imp = I.lists[1], other = plain(I.lists[0]);
  const old = { format: 2, lists: [imp] };
  const add = F.merge(other, old).file;
  assert.equal(add.lists.length, 2);
  assert.deepEqual(add.lists.find((e) => e.card.fp === imp.card.fp).imported, imp.imported, "the imported list stays as committed");
  assert.deepEqual(F.validate(add), []);
  const fresh = plain(imp); delete fresh.imported;
  const rep = F.merge(fresh, old).file;
  assert.equal(rep.lists.length, 1);
  assert.equal(rep.lists[0].imported, undefined, "the K2's own export replaces the imported list");
});

// A re-publish with part of a setup (issue #8: cable left blank to add PD Spec) fills the blanks from the one published list of the
// same card whose given fields agree, so it replaces that list; two such lists, or a clashing field, leave it as given.
test("inheritSetup: blank setup fields take the one matching published list's values", () => {
  const card = { fp: 0xC0D60F53 };
  const pub = (meta) => ({ card: { fp: 0xC0D60F53 }, meta });
  const old = { lists: [pub({ port: "1C", other_ports: false, cable_used: "Built in pull out cable" })] };
  const e = F.inheritSetup({ card, meta: { port: "1C", other_ports: false } }, old);
  assert.deepEqual(e.meta, { port: "1C", other_ports: false, cable_used: "Built in pull out cable" });
  assert.equal(F.setupKey(e), F.setupKey(old.lists[0]));
  const clash = F.inheritSetup({ card, meta: { port: "2C", other_ports: false } }, old);
  assert.equal(clash.meta.cable_used, undefined, "another port is another list");
  const two = { lists: [old.lists[0], pub({ port: "1C", other_ports: false, cable_used: "USB-C 5A" })] };
  assert.equal(F.inheritSetup({ card, meta: { port: "1C", other_ports: false } }, two).meta.cable_used, undefined, "ambiguous: left as given");
  const what = { lists: [pub({ port: "1C", other_ports: true, other_ports_what: "A: phone" })] };
  assert.deepEqual(F.inheritSetup({ card, meta: { port: "1C" } }, what).meta, { port: "1C", other_ports: true, other_ports_what: "A: phone" });
  const other = F.inheritSetup({ card: { fp: 0x11111111 }, meta: { port: "1C", other_ports: false } }, old);
  assert.equal(other.meta.cable_used, undefined, "another card");
});
