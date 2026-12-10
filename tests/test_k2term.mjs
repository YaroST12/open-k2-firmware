// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Node tests for tools/web/k2term.js (the dashboard's Terminal page): the command table, parser, completion, history and
// key map, plus the k2.html embed. Run: node --test tests/test_k2term.mjs
import test from "node:test";
import assert from "node:assert/strict";
import { createRequire } from "node:module";
import { readFileSync } from "node:fs";
import { fileURLToPath } from "node:url";
import path from "node:path";

const require = createRequire(import.meta.url);
const here = path.dirname(fileURLToPath(import.meta.url));
const P = require("../tools/web/k2proto.js");
const T = require("../tools/web/k2term.js");
const table = T.commands(P);

test("tokenize: blanks split, quotes group, an open quote throws", () => {
  assert.deepEqual(T.tokenize("  press  ok 200 "), ["press", "ok", "200"]);
  assert.deepEqual(T.tokenize('a "b c" \'\''), ["a", "b c", ""]);
  assert.throws(() => T.tokenize('a "b'), /unclosed/);
});

test("every command has a k2_remote-style name, help and a handler; names are unique", () => {
  const names = table.map((c) => c.name);
  assert.equal(new Set(names.concat(T.BUILTINS.map((b) => b.name))).size, names.length + T.BUILTINS.length);
  for (const c of table) { assert.match(c.name, /^[a-z][a-z-]*$/); assert.ok(c.help); assert.equal(typeof c.run, "function"); }
  for (const n of ["state", "pdos", "emarker", "identity", "memory", "page", "press", "stop"]) assert.ok(names.includes(n), n);
});

test("only press, page, stop, action and fs-scrub drive the K2", () => {
  assert.deepEqual(table.filter((c) => c.drives).map((c) => c.name).sort(), ["action", "fs-scrub", "page", "press", "stop"]);
});

test("parse: empty, help, unknown, watch rules", () => {
  assert.equal(T.parse(table, "   ").kind, "empty");
  assert.match(T.parse(table, "help").text, /^ping\s+firmware/m);
  assert.match(T.parse(table, "help press").text, /^press back\|minus\|ok\|plus \[ms\].*drives the K2/);
  assert.throws(() => T.parse(table, "help nope"), /no command nope/);
  assert.throws(() => T.parse(table, "frob"), /unknown command frob/);
  const w = T.parse(table, "watch 0.5 state");
  assert.deepEqual([w.kind, w.watch.ms, w.watch.argv], ["watch", 500, ["state"]]);
  assert.throws(() => T.parse(table, "watch 1 press ok"), /read commands only/);
  assert.throws(() => T.parse(table, "watch 0 state"), /watch <secs/);
  assert.throws(() => T.parse(table, "watch 1 help"), /read command/);
  assert.equal(T.parse(table, "pdos").cmd.name, "pdos");
});

test("exec: not connected, argument checks, calls the existing K2Remote method", async () => {
  const calls = [];
  const k2 = { button: async (b, ms) => calls.push(["button", b, ms]), setPage: async (n) => calls.push(["page", n]),
    state: async () => ({ page: 0, page_name: "home", vbus_mv: 5012 }), action: async (a) => calls.push(["action", a]) };
  const run = (line) => { const p = T.parse(table, line); return T.exec(p.cmd, p.argv, k2, P); };
  await assert.rejects(T.exec(T.parse(table, "state").cmd, [], null, P), /not connected/);
  assert.equal(await run("state"), "page:      0\npage_name: home\nvbus_mv:   5012");
  assert.equal(await run("press ok 800"), "pressed ok");
  await assert.rejects(run("press up"), /back\|minus/);
  await assert.rejects(run("press ok 5"), /ms must be 30..10000/);
  assert.equal(await run("page detail"), "page detail");
  assert.equal(await run("page 2"), "page chargertest");
  await assert.rejects(run("page x"), /page must be/);
  assert.equal(await run("action emarker"), "action emarker sent");
  assert.deepEqual(calls, [["button", "ok", 800], ["page", 1], ["page", 2], ["action", "emarker"]]);
});

test("format: objects as aligned lines, arrays and nested values as JSON", () => {
  assert.equal(T.format({ a: 1, bb: { c: 2 } }), "a:  1\nbb: {\"c\":2}");
  assert.equal(T.format([1]), "[\n  1\n]");
  assert.equal(T.format(undefined), "ok");
});

test("complete: command names, then argument words, after help and watch", () => {
  assert.deepEqual(T.complete(table, "pd"), { line: "pd", options: ["pd-status", "pdos"] });
  assert.deepEqual(T.complete(table, "emar"), { line: "emarker ", options: [] });
  assert.deepEqual(T.complete(table, "press o"), { line: "press ok ", options: [] });
  assert.deepEqual(T.complete(table, "page "), { line: "page ", options: [...P.PAGES].sort() });
  assert.deepEqual(T.complete(table, "help wa"), { line: "help watch ", options: [] });
  assert.deepEqual(T.complete(table, "watch 1 me"), { line: "watch 1 memory ", options: [] });
  assert.deepEqual(T.complete(table, "zzz"), { line: "zzz", options: [] });
  assert.deepEqual(T.complete(table, "press ok 2"), { line: "press ok 2", options: [] });
});

function store(init) {
  const m = new Map(Object.entries(init || {}));
  return { getItem: (k) => (m.has(k) ? m.get(k) : null), setItem: (k, v) => m.set(k, v), m };
}

test("history: Up/Down walk, the draft comes back, dupes collapse, bounded and persisted", () => {
  const s = store();
  const h = new T.History(s, "k", 3);
  ["a", "b", "b", "c", "d"].forEach((l) => h.push(l));
  assert.deepEqual(h.items, ["b", "c", "d"]);
  assert.equal(h.up("typed"), "d");
  assert.equal(h.up("d"), "c");
  assert.equal(h.up("c"), "b");
  assert.equal(h.up("b"), "b", "stays at the oldest");
  assert.equal(h.down("b"), "c");
  assert.equal(h.down("c"), "d");
  assert.equal(h.down("d"), "typed");
  assert.equal(h.down("typed"), "typed");
  assert.deepEqual(new T.History(s, "k", 3).items, ["b", "c", "d"]);
});

test("history: broken or throwing storage is ignored", () => {
  assert.deepEqual(new T.History(store({ k: "{not json" }), "k").items, []);
  const bad = { getItem() { throw new Error("blocked"); }, setItem() { throw new Error("full"); } };
  const h = new T.History(bad, "k");
  h.push("state");
  assert.deepEqual(h.items, ["state"]);
  assert.equal(new T.History(null).up(""), "");
});

test("keyAction: arrows, Tab, Enter, Ctrl-L, Ctrl-C; other keys go to the input", () => {
  assert.equal(T.keyAction({ key: "ArrowUp" }), "up");
  assert.equal(T.keyAction({ key: "ArrowDown" }), "down");
  assert.equal(T.keyAction({ key: "Tab" }), "tab");
  assert.equal(T.keyAction({ key: "Enter" }), "enter");
  assert.equal(T.keyAction({ key: "l", ctrlKey: true }), "clear");
  assert.equal(T.keyAction({ key: "C", ctrlKey: true }), "cancel");
  assert.equal(T.keyAction({ key: "a" }), null);
  assert.equal(T.keyAction({ key: "ArrowUp", altKey: true }), null);
  assert.equal(T.keyAction({ key: "v", ctrlKey: true }), null);
});

test("scroll: keeps the newest lines under the cap", () => {
  const b = [];
  T.scroll(b, "1\n2\n3", 4); T.scroll(b, "4\n5", 4);
  assert.deepEqual(b, ["2", "3", "4", "5"]);
});

test("k2.html embeds k2term.js byte for byte and is on the rail", () => {
  const html = readFileSync(path.join(here, "../tools/web/k2.html"), "utf8");
  const m = html.match(/<script id="k2term">\n([\s\S]*?)<\/script>/);
  assert.ok(m, "k2.html has no <script id=\"k2term\"> block");
  assert.equal(m[1], readFileSync(path.join(here, "../tools/web/k2term.js"), "utf8"));
  assert.match(html, /K2Kit\.railHtml/);
  assert.match(html, /data-page="terminal"[^>]*>\s*<section class="k-sec" id="c-term"/);
});
