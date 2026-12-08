// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// tools/web/chargerfile.js against tools/charger_export.py's outputs (tests/fixtures/charger_export_golden.json, frozen from the Python
// tool on a fake K2 answering CARDS / PD_SPEC from fixture bytes): the same entry and note for every --pdspec mode, the same merges
// (refresh in place, sibling lists stack, another charger refused, the stored PD Spec run kept), the slug, and the validator on
// real files and on hostile ones.
import { test } from "node:test";
import assert from "node:assert/strict";
import { createRequire } from "node:module";
import { readFileSync, writeFileSync, mkdirSync, mkdtempSync, rmSync } from "node:fs";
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
export function fakeK2(cards, specHex) {
  const spec = hex(specHex), deep = hex(deepHex);
  const chunk = (b, k) => Uint8Array.from([0, k, ...b.slice(48 * k, 48 * (k + 1))]);
  const answer = (cmd, p) => {
    if (cmd === P.CMD.PD_SPEC) {
      const at = p[1] | (p[2] << 8), part = spec.slice(at, at + 40);
      return Uint8Array.from([0, 0, spec.length & 255, spec.length >> 8, part.length, ...part]);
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
    const blob = op === 5 ? (c.steps ? hex(c.steps) : null) : op === 7 && c.deep ? deep : null;
    return blob ? chunk(blob, p[3]) : Uint8Array.from([2]);
  };
  const link = { calls: 0, call: async (cmd, p) => { link.calls++; return { payload: answer(cmd, Uint8Array.from(p || [])) }; } };
  return new P.K2Remote(link);
}
const plain = (v) => JSON.parse(JSON.stringify(v));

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

test("place: this charger's <slug> or <slug>-N folder, else the first free one", () => {
  const b = fx("bench-100w"), mine = b.lists[1], other = plain(fx("desk-65w"));
  other.lists[0].card.fp = "0BADBEEF"; other.lists[0].lists = []; delete other.lists[0].card.list;
  const at = (folders) => F.place(mine, "x", (s) => folders[s] || null);
  assert.deepEqual(at({}), { slug: "x", old: null });
  assert.deepEqual(at({ x: other }), { slug: "x-2", old: null });
  assert.equal(at({ x: other, "x-3": b }).slug, "x-3", "its own folder wins over a free one before it");
  assert.equal(at({ x: other, "x-2": other, "x-4": other }).slug, "x-3", "the first gap");
  assert.equal(at({ x: b, "x-2": b }).slug, "x");
  const full = {}; for (let n = 1; n <= 99; n++) full[n === 1 ? "x" : "x-" + n] = other;
  assert.throws(() => at(full), (e) => e.refused);
  assert.ok(F.holds(b, mine) && !F.holds(other, mine) && !F.holds(null, mine));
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

test("the validator takes every real file", () => {
  for (const s of ["bench-100w", "desk-65w", "pocket-30w"]) assert.deepEqual(F.validate(fx(s)), [], s);
  for (const c of G.export) assert.deepEqual(F.validate({ format: 2, lists: [c.entry] }), [], c.name);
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
    assert.equal(exportMain([one, "--out-dir", dir], out), 0);
    assert.equal(exportMain([two, "--out-dir", dir], out), 0);
    assert.equal(exportMain([one, "--out-dir", dir], out), 0);
    assert.deepEqual(read("bench-100w"), b, "both lists, in order, refresh in place");
    const o = plain(fx("desk-65w"));
    o.lists[0].card.name = "Bench 100W"; o.lists[0].card.fp = "0BADBEEF"; o.lists[0].lists = []; delete o.lists[0].card.list;
    const other = put("c.json", o);
    assert.equal(exportMain([other, "--out-dir", dir], out), 0, "another charger of the same title: the next free folder");
    assert.equal(read("bench-100w-2").lists[0].card.fp, "0BADBEEF");
    assert.equal(exportMain([other, "--out-dir", dir], out), 0, "again: its own folder, refreshed");
    assert.equal(read("bench-100w-2").lists.length, 1);
    assert.deepEqual(read("bench-100w"), b, "the first charger untouched");
    assert.equal(exportMain([other, "--out-dir", dir, "--slug", "bench-100w"], out), 1, "--slug fixes the folder: refused there");
    assert.match(msgs.at(-1), /another charger/);
    assert.equal(exportMain([other, "--out-dir", dir, "--slug", "bench-100w", "--force"], out), 0);
    assert.equal(read("bench-100w").lists[0].card.fp, "0BADBEEF");
    assert.equal(exportMain([put("d.json", { format: 2, lists: [] }), "--out-dir", dir], out), 1);
    assert.equal(exportMain([one, "--slug", "../x", "--out-dir", dir], out), 2);
    assert.equal(exportMain([], out), 2);
  } finally { rmSync(td, { recursive: true, force: true }); }
});
