// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The power split (tools/web/k2split.js) on walks recorded on real chargers (tests/support/split_walks.json) and the
// measurement (tools/web/k2measure.js) on simulated ones (tests/support/fakemulti.js).
import { test } from "node:test";
import assert from "node:assert/strict";
import { createRequire } from "node:module";

const require = createRequire(import.meta.url);
const P = require("../tools/web/k2proto.js");
const M = require("../tools/web/k2multi.js");
const S = require("../tools/web/k2split.js");
const X = require("../tools/web/k2measure.js");
const F = require("./support/fakemulti.js");
const walks = require("./support/split_walks.json");

const name = (id) => "C" + id;
const w = (x) => Object.fromEntries(Object.entries(x.ports).map(([id, p]) => [id, Math.round(p.w)]));
const gets = (x) => Object.fromEntries(Object.entries(x.ports).map(([id, p]) => [id, Math.round(p.gets)]));

function walk(key, n) {
  const f = walks[key], look = (i) => { const [watt, epr, offers, c, more] = f.looks[i]; return { w: watt, epr: !!epr, offers, got: c ? { mv: c[0], ma: c[1] } : null, ...(more ? { eprOffers: more } : {}) }; };
  const map = (o, fn) => Object.fromEntries(Object.entries(o).map(([k, v]) => [k, fn(v)]));
  return S.build(f.steps.slice(0, n).map(([id, what, mv, settled, ports, other]) => ({ act: { id, what, mv }, settled: !!settled, ports: map(ports, look),
    other: map(other, (v) => ({ total_ms: v[0], dark_ms: v[1], hit: null })) })), ["1", "2"]);
}
const rows = (m) => S.joinRows(m).map((r) => [r.high, r.held, r.n, ...r.splits.map((s) => s.w.map(Math.round).join("/") + " x" + s.n)]);

// the same counts as tools/k2_rig_model.py on the same recordings, the races at the end included
test("a real 140 W charger with 28 V: the first one's highest level decides", () => {
  const m = walk("fixed-28v");
  assert.deepEqual(rows(m), [[5000, true, 5, "70/70 x5"], [9000, true, 12, "70/70 x12"], [20000, false, 4, "100/40 x3", "70/70 x1"], [20000, true, 13, "100/40 x13"],
                             [28000, false, 12, "100/20 x10", "100/40 x2"], [28000, true, 54, "120/20 x54"]]);
  assert.equal(m.rule.kind, "high");
  for (const [a, b] of [["1", "2"], ["2", "1"]]) {
    for (const [mv, one, two] of [[28000, 120, 20], [20000, 100, 40], [9000, 70, 70], [5000, 70, 70]])
      assert.deepEqual(w(S.lookup(m, [a, b], { [a]: mv, [b]: 5000 })), { [a]: one, [b]: two }, a + " first at " + mv);
  }
  const text = S.words(m, name);
  assert.equal(text.headline, "140 W for two ports. The highest level the first device asked for decides the split.");
  assert.equal(text.facts[0], "First device at 28 V: 120 W and 20 W; at 20 V: 100 W and 40 W; at 9 V or less: 70 W and 70 W.");
  assert.equal(text.facts[1], "The split then stays until a device leaves, whatever either asks for.");
  assert.equal(text.facts[2], "If the first device drops to a lower level before the second plugs in, the charger sometimes treats it as if it never asked for more.");
  assert.equal(text.timing, "The other port gets its new offer 0.22 s after a device plugs in and 1.59 s after one leaves; power stays on.");
  assert.ok(S.orderMatters(m));
});

test("this page's own run on that charger: the first ten cases are the answer, the rest refines it", () => {
  const first = walk("page-28v", 52), all = walk("page-28v");
  assert.deepEqual(first.levels, { 1: [5000, 9000, 20000, 28000], 2: [5000, 9000, 20000, 28000] });
  assert.equal(S.words(first, name).headline, "140 W for two ports. The level of the first device decides the split.");
  assert.equal(S.words(all, name).headline, "140 W for two ports. The highest level the first device asked for decides the split.");
  for (const m of [first, all]) {
    assert.equal(S.words(m, name).facts[0], "First device at 28 V: 120 W and 20 W; at 20 V: 100 W and 40 W; at 9 V or less: 70 W and 70 W.");
    const at28 = S.lookup(m, ["1", "2"], { 1: 28000, 2: 28000 });
    assert.deepEqual([gets(at28), at28.ports[2].mv], [{ 1: 120, 2: 20 }, 12000]);
    assert.deepEqual(gets(S.lookup(m, ["2", "1"], { 1: 20000, 2: 20000 })), { 1: 40, 2: 100 });
  }
  assert.equal(S.words(first, name).facts.length, 2, "nothing about a drop yet");
  assert.match(S.words(all, name).facts[2], /sometimes treats it as if it never asked for more\.$/);
  // that run had its main answers after 119 s
  const g = S.guess(2, [5000, 9000, 20000, 28000], 1);
  assert.ok(Math.abs(g.first - 119) < 20, g.first + " s");
});

test("the same charger without EPR, and without a 5 A cable", () => {
  const five = walk("fixed-20v"), three = walk("fixed-3a");
  assert.deepEqual(rows(five), [[5000, true, 11, "70/70 x11"], [9000, true, 10, "70/70 x10"], [20000, false, 18, "100/40 x14", "70/70 x4"], [20000, true, 18, "100/40 x18"]]);
  assert.equal(five.rule.kind, "high");
  assert.equal(S.words(three, name).headline, "120 W for two ports. The highest level the first device asked for decides the split.");
});

test("a real even splitter: half each, the order does not matter", () => {
  const m = walk("even"), text = S.words(m, name);
  assert.equal(m.rule.kind, "even");
  assert.match(text.headline, /Each port gets half\. The order does not matter\.$/);
  assert.equal(S.orderMatters(m), false);
  assert.deepEqual(w(S.lookup(m, ["2", "1"], { 1: 20000, 2: 5000 })), { 1: 17, 2: 17 });
});

test("the lookup guesses nothing", () => {
  const look = (watt, epr) => ({ w: watt, epr: !!epr, offers: [[5000, 3000], [9000, 3000], [20000, watt * 50]], got: null });
  const at = (l, mv, ma) => ({ ...l, got: { mv, ma } });
  const m = S.build([{ act: { id: "1", what: "attach" }, ports: { 1: at(look(100), 5000, 3000) } },
                     { act: { id: "2", what: "attach" }, ports: { 1: at(look(65), 5000, 3000), 2: at(look(30), 5000, 3000) } },
                     { act: { id: "2", what: "ask", mv: 20000 }, ports: { 1: at(look(65), 5000, 3000), 2: at(look(30), 20000, 1500) } }], ["1", "2"]);
  assert.equal(S.lookup(m, ["1", "2"], { 1: 5000, 2: 20000 }).via, "seen");
  const mid = S.lookup(m, ["1", "2"], { 1: 5000, 2: 9000 });
  assert.equal(mid.via, "offers", "both levels around it had the same offers");
  assert.deepEqual([mid.ports[2].mv, mid.ports[2].ma], [9000, 3000]);
  assert.equal(S.lookup(m, ["2", "1"], { 1: 5000, 2: 5000 }), null, "the other order was not tried");
  assert.equal(S.lookup(m, ["1", "2"], { 1: 20000, 2: 5000 }), null, "nor the first at 20 V");
});

// a measurement on simulated K2s, as fast as it goes
async function measure(charger, n, o = {}) {
  const world = new F.World({ charger, ...o.world });
  let k = 0, rig = null, run = null;
  const flush = () => new Promise((r) => setImmediate(r));
  const env = { now: () => world.t, random: () => (k++ % 29) / 29, timeoutMs: 0, sleep: async (ms) => {
    for (let t = 0; t < ms; t += 25) { world.advance(25); await flush(); if (rig) rig.tick(); await flush(); }
    if (run && o.during) await o.during({ run, rig, world, devs });
  } };
  rig = new M.Rig(env);
  const devs = [];
  for (let i = 1; i <= n; i++) devs.push(new F.FakeK2(world, { port: i, uptime: 1e5 + 5000 * i, features: o.features }));
  devs.forEach((d) => d.plug());
  await env.sleep(2000);
  for (const d of devs) await rig.connect(P.hidTransport(d), d);
  await env.sleep(3000);
  const slots = rig.slots.filter((s) => s.unit), why = X.refusal(slots);
  if (why) return { why, devs };
  run = new X.Run(rig, slots, o);
  await run.start();
  return { run, rig, devs, res: run.result(), m: run.result().model };
}
const down = (r) => r.devs.filter((d) => !d.unplugged).forEach((d) => { assert.equal(d.detached, false, "attached again"); assert.equal(d.mv, 5000, "back at 5 V"); });

test("measured: the memory charger, its table in both orders", async () => {
  const r = await measure("baseus", 2);
  assert.equal(r.run.state, "done", r.run.error);
  assert.ok(r.res.took_s < 300, r.res.took_s + " s");
  assert.deepEqual(r.m.levels[1], [5000, 9000, 20000, 28000]);
  assert.equal(r.m.rule.kind, "high");
  assert.deepEqual(w(S.lookup(r.m, ["1", "2"], { 1: 28000, 2: 28000 })), { 1: 120, 2: 20 });
  assert.deepEqual(w(S.lookup(r.m, ["2", "1"], { 1: 28000, 2: 28000 })), { 1: 20, 2: 120 });
  assert.deepEqual(gets(S.lookup(r.m, ["2", "1"], { 1: 20000, 2: 20000 })), { 1: 40, 2: 100 });
  assert.deepEqual(gets(S.lookup(r.m, ["1", "2"], { 1: 9000, 2: 20000 })), { 1: 27, 2: 70 });
  assert.equal(S.lookup(r.m, ["1"], { 1: 28000 }).ports[1].w, 140);
  assert.match(S.words(r.m, name).timing, /0\.\d+ s after a device plugs in and 1\.\d+ s after one leaves; power stays on\.$/);
  assert.deepEqual([r.m.back[28000].forgot, r.m.back[20000].forgot], [0, 0]);
  assert.ok(r.run.first_s < r.run.took_s, "the result shows before the refinement");
  assert.match(S.words(r.m, name).facts[2], /the second gets the same as without the drop \(8 of 8 tries\)\.$/);
  down(r);
});

test("measured: an even splitter, an order rule, a charger that follows the requests, ports apart", async () => {
  const even = await measure("even", 2, { world: { leaveMs: 2000 } });
  assert.equal(even.m.rule.kind, "even");
  assert.equal(S.orderMatters(even.m), false);
  const first = await measure("first", 2);
  assert.equal(S.words(first.m, name).headline, "95 W for two ports. The device that was plugged in first gets 65 W, the second 30 W.");
  assert.ok(S.orderMatters(first.m));
  const live = await measure("live", 2);
  assert.equal(live.m.rule.kind, "live");
  assert.deepEqual(w(S.lookup(live.m, ["1", "2"], { 1: 5000, 2: 20000 })), { 1: 20, 2: 80 });
  assert.deepEqual(w(S.lookup(live.m, ["1", "2"], { 1: 5000, 2: 9000 })), { 1: 50, 2: 50 }, "the level between was tried");
  const apart = await measure("apart", 2);
  assert.equal(S.words(apart.m, name).headline, "The ports do not take power from each other.");
  [even, first, live, apart].forEach(down);
});

test("measured: a Hard Reset and a supply cut on the other port are said", async () => {
  const reset = S.words((await measure("baseus", 2, { world: { reset: { 1: true } } })).m, name);
  assert.match(reset.facts[0], /^C1 got a Hard Reset: no power for 0\.7\d s when another device plugged in\.$/);
  assert.doesNotMatch(reset.timing, /power stays on/);
  const cut = S.words((await measure("baseus", 2, { world: { cut: { 2: 600 } } })).m, name);
  assert.match(cut.facts[0], /^C2 lost power for 0\.6 s when another device plugged in\.$/);
});

test("measured: three ports", async () => {
  const even = await measure("even", 3);
  assert.equal(even.run.state, "done");
  const any = S.lookup(even.m, ["2", "3", "1"], { 1: 20000, 2: 9000, 3: 20000 });
  assert.equal(any.via, "rule");
  assert.deepEqual(w(any), { 1: 20, 2: 20, 3: 20 });
  const memory = await measure("baseus", 3);
  assert.equal(memory.run.state, "done");
  assert.ok(memory.res.took_s < S.CAP_S + 60, "the time is capped: " + memory.res.took_s);
  assert.deepEqual(w(S.lookup(memory.m, ["3", "1", "2"], { 1: 28000, 2: 28000, 3: 28000 })), { 1: 35, 2: 35, 3: 65 });
  [even, memory].forEach(down);
});

test("a charger that forgets now and then: it is said, and a settled level is not tried again", async () => {
  let joins = 0;
  const moody = (world, cause) => {
    const back = cause === "join" && world.order.length === 2 && world.high[world.order[0]] > world.want[world.order[0]];
    if (back && joins++ % 3 === 1) world.high[world.order[0]] = world.want[world.order[0]];
    return F.CHARGERS.baseus(world, cause);
  };
  const r = await measure(moody, 2);
  assert.equal(r.m.rule.kind, "high");
  assert.match(S.words(r.m, name).facts[2], /sometimes treats it as if it never asked for more\.$/);
  assert.ok(Object.values(r.m.back).reduce((n, b) => n + b.kept + b.forgot, 0) < 8, "stopped once both were seen");
});

test("Stop half way: 5 V on every port, and what was learnt stays", async () => {
  const r = await measure("baseus", 2, { during: ({ run, devs }) => { if (Object.keys(run.done).length >= 3 && devs.some((d) => d.mv > 20000)) run.stop(); } });
  assert.equal(r.run.state, "stopped");
  assert.equal(r.res.complete, false);
  assert.ok(S.lookup(r.m, ["1", "2"], { 1: 28000, 2: 5000 }));
  assert.equal(S.lookup(r.m, ["2", "1"], { 1: 5000, 2: 9000 }), null);
  down(r);
});

test("a K2 lost half way ends the run, the other one goes to 5 V", async () => {
  const r = await measure("baseus", 2, { during: async ({ run, rig, devs }) => {
    if (Object.keys(run.done).length === 3 && devs[1].mv > 20000 && !devs[0].unplugged) { devs[0].reboot(); await rig.lose(devs[0]); }
  } });
  assert.equal(r.run.state, "failed");
  assert.match(r.run.error, /^Port 1 is gone/);
  assert.ok(S.lookup(r.m, ["1", "2"], { 1: 28000, 2: 5000 }));
  down(r);
});

test("another program on the same K2: refused before the start, said during the run", async () => {
  const chatter = (d) => { for (let i = 0; i < 3; i++) d.deliver([0xA6, 0x4B, 3, 200 + i, 0, 0]); };
  const mid = await measure("baseus", 2, { during: ({ run, devs }) => { if (Object.keys(run.done).length === 2) chatter(devs[1]); } });
  assert.equal(mid.run.state, "failed");
  assert.equal(mid.run.error, "Port 2: another program is using this K2. Close it first.");
  down(mid);
  assert.match(X.refusal(mid.rig.slots.filter((s) => s.unit)), /^Port 2: another program is using this K2/);
  // one that answers elsewhere (the vendor pipe) shows by what it did
  let once = false;
  const pulled = await measure("baseus", 2, { during: ({ run, devs }) => { if (!once && run.doing && run.doing.what === "attach" && devs[0].detached === false) { once = true; devs[0].answer(0x4F, []); } } });
  assert.equal(pulled.run.state, "failed");
  assert.match(pulled.run.error, /another program or a key press detached this K2/);
  down(pulled);
  // a stray answer or two, left over from a page that was reloaded, is nothing
  let few = 0;
  const calm = await measure("even", 2, { during: ({ devs }) => { if (few++ < 2) devs[0].deliver([0xA6, 0x4B, 3, 250, 0, 0]); } });
  assert.equal(calm.run.state, "done", calm.run.error);
});

test("refused with a reason; without the port cable it measures at 3 A and says so", async () => {
  assert.match((await measure("even", 1)).why, /Connect two or three K2s/);
  assert.match((await measure("even", 2, { features: { detach: false } })).why, /too old/);
  const thin = await measure("even", 2, { features: { cable: false } });
  assert.equal(thin.run.state, "done");
  assert.match(thin.res.notes[0], /3 A is the limit/);
  const own = await measure("even", 2, { during: ({ devs }) => { devs[1].refuse[0x4F] = [4, [4]]; } });
  assert.equal(own.run.state, "failed");
  assert.match(own.run.error, /this K2 is powered from that port/);
});
