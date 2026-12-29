// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The relay link (tools/k2_web_relay.py, K2Proto.relayTransport): in node against a scripted fetch, then tools/web_qa_real.mjs end to
// end in headless Chrome with the relay's frame-level fake K2 (tools/k2_fake_wire.py: the K2's recorded card answers) behind it.
// The real page, Link and decoders run; only the device is fake. Skips the Chrome part without Chrome.
import { test } from "node:test";
import assert from "node:assert/strict";
import { mkdtempSync, rmSync, mkdirSync } from "node:fs";
import { createRequire } from "node:module";
import path from "node:path";
import { findChrome, root } from "./support/chrome.mjs";
import { fullOnly } from "./support/tier.mjs";

const require = createRequire(import.meta.url);
const P = require("../tools/web/k2proto.js");

// A relay in a few lines: /relay/hello, /relay/send (answers PING), /relay/recv (long poll on a queue).
function fakeRelay() {
  const r = { frames: [], sent: [], waiters: [], closed: false };
  r.push = (hex) => { r.frames.push(hex); r.waiters.splice(0).forEach((w) => w()); };
  r.fetch = async (url, init) => {
    const u = new URL(url, "http://x");
    if (u.pathname === "/relay/hello") return { ok: true, json: async () => ({ next: 0, device: "fake" }) };
    if (u.pathname === "/relay/send") {
      assert.equal(init.method, "POST"); assert.equal(init.headers["X-K2"], "1");
      const f = Buffer.from(u.searchParams.get("hex"), "hex");
      r.sent.push(f);
      const rsp = Buffer.alloc(64); rsp[0] = 0xA6; rsp[1] = 0x4B; rsp[2] = f[2]; rsp[3] = f[3];
      const pay = Buffer.concat([Buffer.from([1, 0x40, 0xE2, 1, 0]), Buffer.alloc(24), Buffer.from("1.0.0-relay")]);
      rsp[5] = pay.length; pay.copy(rsp, 6);
      r.push(rsp.toString("hex"));
      return { ok: true, json: async () => ({}) };
    }
    if (u.pathname === "/relay/recv") {
      const after = Number(u.searchParams.get("after"));
      if (r.frames.length <= after) {
        await new Promise((res, rej) => {
          r.waiters.push(res);
          if (init && init.signal) init.signal.addEventListener("abort", () => rej(new Error("aborted")));
        });
      }
      return { ok: true, json: async () => ({ next: r.frames.length, frames: r.frames.slice(after) }) };
    }
    return { ok: false, status: 404 };
  };
  return r;
}

test("relay transport: a request and its answer, a pushed change event, close ends the poll", async () => {
  const r = fakeRelay();
  const t = P.relayTransport("", { fetch: r.fetch });
  await t.open();
  assert.equal(t.kind, "relay", "a push link: onChange arms the events");
  const link = new P.Link(t, { timeoutMs: 0 });
  const k2 = new P.K2Remote(link);
  const ping = await k2.ping();
  assert.equal(ping.version, "1.0.0-relay");
  assert.deepEqual(r.sent.map((f) => f[2]), r.sent.map(() => P.CMD.PING), "PING frames only (the hardware part too)");
  const seen = [];
  link.onEvent = (ev) => seen.push(ev);
  const ev = Buffer.alloc(64); ev[0] = 0xA8; ev[1] = 0x4B; ev[2] = 1; ev[3] = 5; ev[5] = 1; ev[6] = 1;
  r.push(ev.toString("hex"));
  for (let i = 0; i < 50 && !seen.length; i++) await new Promise((res) => setTimeout(res, 5));
  assert.equal(seen.length, 1);
  assert.equal(seen[0].bits.cards, true);
  let closed = null;
  t.onClose = (e) => { closed = e; };
  await t.close();
  await new Promise((res) => setTimeout(res, 20));
  assert.equal(closed, null, "a close of ours is not a lost relay");
});

test("relay transport: a dead relay aborts the request in flight and reports the close once", async () => {
  let n = 0;
  const fetch = async (url) => {
    if (url.indexOf("/relay/hello") >= 0) return { ok: true, json: async () => ({ next: 7, device: "hid" }) };
    if (url.indexOf("/relay/recv") >= 0) { n++; return { ok: false, status: 503 }; }
    return { ok: true, json: async () => ({}) };
  };
  const t = P.relayTransport("http://127.0.0.1:1", { fetch });
  await t.open();
  assert.equal(t.next, 7);
  const closes = [];
  t.onClose = (e) => closes.push(e.message);
  const link = new P.Link(t, { timeoutMs: 0 });
  await assert.rejects(new P.K2Remote(link).ping(), /relay HTTP 503|relay link is closed/);
  assert.deepEqual(closes, ["relay HTTP 503"]);
  assert.equal(n, 1, "no poll after the relay is gone");
  await assert.rejects(t.send(new Uint8Array(64)), /closed/);
});

test("web_qa_real.mjs sections: hardware ones only by name, a typo refused, rename brings the library", async () => {
  const { pickSections } = await import("../tools/web_qa_real.mjs");
  assert.deepEqual([...pickSections(null)], ["home", "library", "rename", "results", "settings"], "no flag: nothing switches the output on");
  assert.deepEqual([...pickSections(["guard", "ripple"])], ["guard", "ripple"]);
  assert.ok(pickSections(["rename"]).has("library"));
  assert.throws(() => pickSections(["ripples"]), /unknown section ripples/);
});

test("guard: the found rules go back; an empty set only by a reboot, and the run reads it after", async () => {
  const { restorePlan } = await import("../tools/web_qa_sections.mjs");
  const { clearByReboot } = await import("../tools/web_qa_real.mjs");
  const none = { fuse: { ov_mv: 0, uv_mv: 0, oc_ma: 0, op_mw: 0, delay_ms: 100 }, limit: { mwh: 0, mah: 0, secs: 0, tail_ma: 0, start_ma: 1000 } };
  const left = { fuse: { ...none.fuse, ov_mv: 5100 }, limit: { ...none.limit, secs: 10 } };
  assert.deepEqual(restorePlan(none, left), { send: [], empty: ["fuse", "limit"] }, "empty before: nothing to arm, a reboot");
  assert.deepEqual(restorePlan(none, none), { send: [], empty: [] }, "untouched: no reboot");
  const had = restorePlan(left, { fuse: { ...left.fuse, ov_mv: 9000 }, limit: left.limit });
  assert.deepEqual([had.empty, had.send.map((a) => a.slice(0, 2))], [[], [["fuse", "arm"], ["fuse", "off"]]], "rules before: armed again");

  const sent = [];
  let down = 2, rules = none;
  const remote = async (argv) => {
    sent.push(argv.join(" "));
    if (argv[0] === "reboot") return { rc: 0, out: "", err: "" };
    if (down-- > 0) return { rc: 1, out: "", err: "no K2" };   // still enumerating
    const kind = argv[1] === "fuse" ? "fuse" : "limit";
    return { rc: 0, out: JSON.stringify({ [kind]: { cfg: rules[kind] } }), err: "" };
  };
  const ok = await clearByReboot(["fuse", "limit"], remote, async () => {});
  assert.equal(ok.pass, true, ok.error);
  assert.deepEqual(sent, ["reboot", "--json fuse status", "--json fuse status", "--json fuse status", "--json charge-limit status"]);
  rules = left;
  const bad = await clearByReboot(["fuse"], remote, async () => {});
  assert.match(bad.error, /fuse rules are not empty/);
});

const skip = findChrome() ? false : "no chrome";

test("web_qa_real.mjs through the relay and its fake K2: every check passes", { skip: skip || fullOnly, timeout: 300000 }, async () => {
  const { run } = await import("../tools/web_qa_real.mjs");
  mkdirSync(path.join(root, "runs"), { recursive: true });
  const dir = mkdtempSync(path.join(root, "runs", "webrelay-"));
  try {
    const v = await run({ runs: dir, fake: true, idle: 3, renameAny: false });
    const by = Object.fromEntries(v.checks.map((c) => [c.name.replace(/ \d+ s/, ""), c]));
    assert.deepEqual(v.checks.filter((c) => !c.pass).map((c) => c.name + ": " + c.error), [], "every check passes");
    assert.equal(by["home live values"].detail.volts, "5.01V");
    assert.deepEqual(by["library lists cards"].detail.cards, ["1"]);
    const rn = by["library rename: exactly one re-read"].detail;
    assert.equal(rn.skipped, undefined, "the fake's card has a given name: renamed and named back");
    assert.equal(rn.events, 1);
    assert.equal(rn.list_reads, 1);
    assert.equal(rn.list_frames, 1);
    assert.equal(rn.restored, "Baseus 140W");
    assert.equal(v.stats.device, "fake");
  } finally { rmSync(dir, { recursive: true, force: true }); }
});
