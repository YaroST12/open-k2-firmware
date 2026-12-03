// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The dashboard's one loading indicator: the kit's busy state (tools/web/k2kit.js busy*) with an injected clock (delay, minimum
// show, ref count, n/m and elapsed text, stall and clear, reduced motion) and the request-queue hook in tools/web/k2proto.js
// (Link.onActivity / Link.track) over a fake transport.
import { test } from "node:test";
import assert from "node:assert/strict";
import { createRequire } from "node:module";

const require = createRequire(import.meta.url);
const K = require("../tools/web/k2kit.js");
const P = require("../tools/web/k2proto.js");

test("busy: hidden for the first 250 ms, so a fast reply never shows a bar", () => {
  const b = K.busyNew();
  K.busyBegin(b, 1000);
  assert.equal(K.busyShown(b, 1249), false);
  assert.equal(K.busyNextMs(b, 1100), 150);
  K.busyEnd(b, 1200, true);
  assert.equal(K.busyShown(b, 1200), false);
  assert.equal(K.busyShown(b, 1300), false, "ended before the delay: never shown");
  assert.equal(K.busyNextMs(b, 1300), -1);
});

test("busy: once shown it holds at least 300 ms after it appeared", () => {
  const b = K.busyNew();
  K.busyBegin(b, 0);
  assert.equal(K.busyShown(b, 250), true);
  K.busyEnd(b, 260, true);
  assert.equal(K.busyShown(b, 260), true, "held");
  assert.equal(K.busyNextMs(b, 260), 290);
  assert.equal(K.busyShown(b, 549), true);
  assert.equal(K.busyShown(b, 550), false);
  // a late tick still measures from when it appeared, not from the tick
  const c = K.busyNew();
  K.busyBegin(c, 0); K.busyEnd(c, 900, true);
  assert.equal(K.busyShown(c, 900), false, "work 900 ms long, first looked at after it ended: shown 250..900, past the hold");
});

test("busy: ref-counted; the bar stays until the last holder ends", () => {
  const b = K.busyNew();
  K.busyBegin(b, 0, "Reading");
  K.busyBegin(b, 100);
  K.busyEnd(b, 400, true);
  assert.equal(b.n, 1);
  assert.equal(K.busyShown(b, 2000), true);
  K.busyEnd(b, 2000, true);
  assert.equal(K.busyShown(b, 2000), false, "shown 1.75 s already: the 300 ms hold is long past, it goes at once");
  K.busyEnd(b, 2400, true);
  assert.equal(b.n, 0, "an extra end never goes below zero");
});

test("busy: n/m from the K2 fills the bar; the elapsed seconds show past 2 s", () => {
  const b = K.busyNew();
  K.busyBegin(b, 0, "Reading charger");
  K.busyProgress(b, 3, 7);
  let v = K.busyView(b, 1500);
  assert.equal(v.text, "Reading charger 3/7");
  assert.match(v.cls, /k-bz-on/); assert.match(v.cls, /k-bz-det/);
  assert.ok(Math.abs(v.p - 3 / 7) < 1e-9);
  v = K.busyView(b, 4200);
  assert.equal(v.text, "Reading charger 3/7 \xb7 4 s");
  assert.equal(K.busyNextMs(b, 4200), 800, "the next whole second");
  K.busyProgress(b, 0, 0, "Scanning");
  v = K.busyView(b, 4200);
  assert.doesNotMatch(v.cls, /k-bz-det/, "no total: indeterminate, never an invented fill");
  assert.equal(v.p, 0);
  assert.equal(K.busyText(K.busyBegin(K.busyNew(), 0), 3000), "3 s");
});

test("busy: a stall turns it amber with the reason until the next user action clears it", () => {
  const b = K.busyNew();
  K.busyBegin(b, 0, "Reading");
  K.busyBegin(b, 10);
  K.busyFail(b, "No answer from the K2");
  assert.equal(b.n, 0, "every holder is released");
  const v = K.busyView(b, 5000);
  assert.equal(v.shown, true); assert.match(v.cls, /k-bz-err/); assert.equal(v.text, "No answer from the K2");
  assert.equal(K.busyNextMs(b, 5000), -1, "nothing to wait for: it stays");
  K.busyClear(b, 6000);
  assert.equal(K.busyShown(b, 6000), false);
  // a later good answer ends the stall too
  K.busyFail(b, "x"); K.busyBegin(b, 7000); K.busyEnd(b, 7100, true);
  assert.equal(b.err, "");
  // a failed end (ok false) keeps it
  K.busyFail(b, "y"); K.busyBegin(b, 8000); K.busyEnd(b, 8100, false);
  assert.equal(b.err, "y");
});

test("busy: reduced motion gives the still class; attrs carry the place and the fill", () => {
  const b = K.busyBegin(K.busyNew(), 0);
  assert.match(K.busyView(b, 300, { still: true }).cls, /k-bz-still/);
  assert.doesNotMatch(K.busyView(b, 300).cls, /k-bz-still/);
  K.busyProgress(b, 1, 4);
  const a = K.busyAttrs(K.busyView(b, 300), "bot");
  assert.equal(a.cls, "k-bz k-bz-bot k-bz-on k-bz-det");
  assert.equal(a.style, "--k-bz-p:0.250");
  assert.equal(K.busyAttrs(null, "top").cls, "k-bz k-bz-top");
});

test("busy: an ActionCell keeps its label, is disabled and carries the bar inside its bottom edge", () => {
  const b = K.busyBegin(K.busyNew(), 0);
  const html = K.actCell({ id: "emscan", label: "SCAN CABLE" }, null, 300, "busy", K.busyView(b, 300));
  assert.match(html, /class="k-act k-busy k-bz k-bz-bot k-bz-on"/);
  assert.match(html, /aria-busy="true"/);
  assert.match(html, / disabled/);
  assert.match(html, />SCAN CABLE</);
  assert.doesNotMatch(K.actCell({ id: "x", label: "X" }, null, 0, false, K.busyView(b, 300)), /k-bz/, "an idle cell shows no bar");
  const stalled = K.busyFail(K.busyNew(), "No answer from the K2");
  assert.match(K.actCell({ id: "x", label: "X" }, null, 0, false, K.busyView(stalled, 0)), /k-bz-err/, "a stall stays on the idle cell");
});

// ---- the request-queue hook (k2proto.js Link) --------------------------------------------------------------------------------
const pad64 = (bytes) => { const o = new Uint8Array(64); o.set(bytes); return o; };
// A transport that answers each request when the test says so, like a slow K2.
function slowTransport() {
  const t = { sent: [], link: null, attach(l) { t.link = l; }, send(f) { t.sent.push(f); },
    answer(i) { const f = t.sent[i]; t.link.feed(pad64([0xA6, 0x4B, f[2], f[3], 0, 0])); } };
  return t;
}
const tick = () => new Promise((r) => setTimeout(r, 0));

test("Link.onActivity counts every request from queue to settle (queued ones too)", async () => {
  const t = slowTransport(), link = new P.Link(t, { timeoutMs: 0 }), seen = [];
  link.onActivity = (n) => seen.push(n);
  const a = link.call(P.CMD.PING), b = link.call(P.CMD.GET_STATE);
  assert.deepEqual(seen, [1, 2], "queued and in flight both count");
  await tick(); t.answer(0); await a; await tick();
  assert.deepEqual(seen, [1, 2, 1]);
  t.answer(1); await b; await tick();
  assert.deepEqual(seen, [1, 2, 1, 0]);
  assert.equal(link.active, 0);
});

test("Link.onActivity: an error, a timeout and an abort all bring the count back to zero", async () => {
  const t = slowTransport(), link = new P.Link(t, { timeoutMs: 20 }), seen = [];
  link.onActivity = (n) => seen.push(n);
  await assert.rejects(link.call(P.CMD.PING), P.RemoteTimeout);
  await tick();
  assert.equal(link.active, 0);
  const c = link.call(P.CMD.PING);
  await tick(); link.abort(new P.RemoteTimeout("disconnected"));
  await assert.rejects(c, P.RemoteTimeout);
  await tick();
  assert.equal(link.active, 0);
  const bad = new P.Link({ send() { throw new Error("gone"); } }, { timeoutMs: 0 });
  await assert.rejects(bad.call(P.CMD.PING), /gone/);
  await tick();
  assert.equal(bad.active, 0);
  assert.equal(seen[seen.length - 1], 0);
});

test("Link.track counts work that skips call (a transport's own screenshot)", async () => {
  const link = new P.Link({ send() {} }, { timeoutMs: 0 }), seen = [];
  link.onActivity = (n) => seen.push(n);
  let done; const p = new Promise((r) => { done = r; });
  link.track(p);
  assert.equal(link.active, 1);
  done(1); await p; await tick();
  assert.deepEqual(seen, [1, 0]);
  const r = new P.K2Remote(new P.Link({ send() {}, screenshot() { return Promise.resolve("png"); } }, { timeoutMs: 0 }));
  assert.equal(await r.screenshot(), "png");
});
