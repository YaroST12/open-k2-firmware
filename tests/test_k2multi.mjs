// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// k2multi's data side (tools/web/k2multi.js) against fake K2s on a fake multi-port charger (tests/support/fakemulti.js):
// three at once, a K2 that drops and returns, the same K2 twice, refused commands, firmware without pd detach, lease or
// trace, and the timing numbers of a change. The page embeds the sources unchanged.
import { test } from "node:test";
import assert from "node:assert/strict";
import { createRequire } from "node:module";
import { readFileSync } from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const require = createRequire(import.meta.url);
const root = path.join(path.dirname(fileURLToPath(import.meta.url)), "..");
const web = path.join(root, "tools/web");
const P = require("../tools/web/k2proto.js");
const M = require("../tools/web/k2multi.js");
const F = require("./support/fakemulti.js");
const R = require("../tools/web/rig.js");

const flush = () => new Promise((r) => setImmediate(r));

// A rig on the world's clock. run(ms) moves the world in small steps and lets the page's polls run.
function setup(o = {}) {
  const world = new F.World(o);
  let n = 0;
  const rig = new M.Rig({ now: () => world.t, sleep: (ms) => { world.advance(ms); return flush(); }, random: () => (n++ % 29) / 29, timeoutMs: 0,
                          names: o.names, serials: o.serials });
  async function run(ms, step = 50) {
    for (let t = 0; t < ms; t += step) { world.advance(step); await flush(); await rig.tick(); await flush(); }
  }
  async function connect(dev, want) {
    const r = await rig.connect(P.hidTransport(dev), dev, want);
    await flush();
    return r;
  }
  const k2 = (port, extra) => new F.FakeK2(world, Object.assign({ port, uptime: 100000 + 5000 * port }, extra));
  return { world, rig, run, connect, k2 };
}
const unitOf = (change, id) => change.units.find((u) => u.id === id);
const near = (got, want, slack, what) => assert.ok(got !== null && Math.abs(got - want) <= slack, what + ": " + got + " is not " + want + " +- " + slack);

test("three K2s: each in its own slot with its offers and contract", async () => {
  const s = setup(), devs = [s.k2(1), s.k2(2), s.k2(3)];
  devs.forEach((d) => d.plug());
  await s.run(2000);
  for (const d of devs) assert.equal((await s.connect(d)).error, undefined);
  await s.run(3000);
  assert.deepEqual(s.rig.slots.map((x) => !!x.unit), [true, true, true]);
  assert.deepEqual(s.rig.slots.map((x) => M.offeredW(x.track.words)), [65, 18, 18]);
  assert.deepEqual(s.rig.slots.map((x) => x.track.contract.mv), [5000, 5000, 5000]);
  assert.deepEqual(M.fixedOffers(s.rig.slot("1").unit.words(), 36000).map((f) => f.mv), [5000, 9000, 12000, 15000, 20000]);
  const full = await s.connect(s.k2(4));
  assert.match(full.error, /All three slots/);
});

test("the same K2 cannot fill two slots", async () => {
  const s = setup(), a = s.k2(1), b = s.k2(2);
  a.plug(); b.plug();
  await s.run(2000);
  await s.connect(a);
  await s.connect(b);
  const again = await s.connect(a, "3");
  assert.match(again.error, /in slot 1 already/);
  const other = a.handle();          // its WebUSB side: another object on the same K2, the same lease
  const dup = await s.connect(other, "3");
  assert.match(dup.error, /in slot 1 already/);
  assert.equal(s.rig.slot("3").unit, null);
  assert.equal(s.rig.slot("2").unit.device, b);
});

test("a K2 that drops and returns keeps its slot, name and lane; a reboot is a new clock", async () => {
  const s = setup(), a = s.k2(1), b = s.k2(2, { minor: 7 });
  a.plug(); b.plug();
  await s.run(2000);
  await s.connect(a); await s.connect(b);
  s.rig.slot("1").name = "C1"; s.rig.slot("2").name = "C2";
  await s.run(3000);
  b.reboot();
  await s.rig.lose(b);
  await s.run(8000);
  assert.equal(s.rig.slot("2").unit, null);
  assert.ok(s.rig.slot("2").track.events.some((e) => e.ev === "link_lost"));
  b.unplugged = false;
  assert.equal((await s.connect(b)).slot.id, "2");
  assert.ok(s.rig.slot("2").track.events.some((e) => e.ev === "reboot"));
  assert.equal(s.rig.slot("2").track.clocks.length, 2);
  b.plug();
  await s.run(3000);
  const view = s.rig.view();
  assert.equal(view.data.units["2"].port_name, "C2");
  const model = R.model(view.data, view.rows);
  assert.deepEqual(model.list, ["1", "2"]);
  assert.ok(model.units["2"].vbus.length >= 2, "the gap breaks the VBUS line");
  assert.ok(model.units["2"].markers.some((m) => m.kind === "link_lost"));
});

// Port 1 at 20 V, port 2 joins: port 1 is offered less 400 ms later and takes the new 20 V offer.
async function joinSetup(o) {
  const s = setup(o), a = s.k2(1), b = s.k2(2);
  a.plug();
  await s.run(2000);
  await s.connect(a); await s.connect(b);
  s.rig.slot("1").name = "C1"; s.rig.slot("2").name = "C2";
  await s.run(1000);
  assert.deepEqual(await s.rig.act("1", "request", { pos: 5, mv: 20000 }), { ok: true });
  await s.run(10000);
  return { ...s, a, b };
}

test("timing: a second port attaches, the first one's contract changes", async () => {
  const s = await joinSetup({ reactMs: 400 });
  assert.equal(s.rig.slot("1").track.contract.mv, 20000);
  assert.deepEqual(await s.rig.act("2", "attach"), { ok: true });
  await s.run(12000);
  const changes = s.rig.changes();
  assert.deepEqual(changes.map((c) => c.title), ["C1 requests 20 V", "C2 attaches"]);
  const own = unitOf(changes[0], "1");
  assert.equal(own.method, "own ask");
  near(own.total_ms, 85, 40, "own request to new contract");
  assert.ok(own.react_res_ms <= 10, "stamped by the message, not by the VBUS record: " + own.react_res_ms);
  const join = changes[1], u = unitOf(join, "1");
  assert.equal(join.open, false);
  assert.equal(u.method, "new list, contract changed");   // 20 V 5 A -> 20 V 3.25 A
  near(u.react_ms, 400, 20, "react");              // the charger moves 400 ms after the K2 writes its Rd
  near(u.renegotiate_ms, 90, 30, "renegotiate");
  assert.equal(u.dark_ms, null);
  near(u.total_ms, u.react_ms + u.renegotiate_ms, 1, "total");
  assert.equal(u.before_w, 100);
  assert.equal(u.after_w, 65);
  assert.equal(u.after.ma, 3250);
  assert.deepEqual(join.attached, ["1", "2"]);
  const table = M.sharing(changes);
  assert.deepEqual(table.map((x) => [x.ids.join("+"), x.w]), [["1", { 1: 100 }], ["1+2", { 1: 65, 2: 30 }]]);
});

test("timing: VBUS cut and Hard Reset are told apart, dark is the time under 4 V", async () => {
  for (const [o, method, dark] of [[{ cut: { 1: 600 } }, "supply cut", 600], [{ reset: { 1: true } }, "Hard Reset", 770]]) {
    const s = await joinSetup(o);
    await s.rig.act("2", "attach");
    await s.run(12000);
    const u = unitOf(s.rig.changes()[1], "1");
    assert.equal(u.method, method);
    near(u.dark_ms, dark, 5, "dark");
    assert.ok(u.renegotiate_ms > dark, "settled after VBUS returned: " + u.renegotiate_ms);
    const model = R.model(s.rig.view().data, s.rig.view().rows);
    assert.ok(model.units["1"].markers.some((m) => m.kind === "vbus_cut"));
  }
});

test("timing: a dip before the new list is not the reaction", async () => {
  const s = setup({ sag: { 1: 4400 }, reactMs: 2000 }), a = s.k2(1), b = s.k2(2);
  a.plug();
  await s.run(2000);
  await s.connect(a); await s.connect(b);
  await s.run(1000);
  assert.deepEqual(await s.rig.act("2", "attach"), { ok: true });
  await s.run(12000);
  const u = unitOf(s.rig.changes()[0], "1");
  near(u.react_ms, 2000, 60, "react");
  assert.equal(u.method, "new list, contract kept");
  assert.deepEqual([u.dip.low_mv, u.dip.res_ms], [4400, 50]);
  near(u.dip.ms, 200, 10, "dip length");
  near(u.dip.at_ms, 50, 40, "dip start");
});

test("timing: a dip with no new list has its own method and no times; a cut takes the dip before it", () => {
  const port = (vbus, events = []) => ({ id: "1", name: "C1", events, vbus: [{ t: 0, mv: 5080 }].concat(vbus) });
  const action = [{ id: "2", what: "request", mv: 20000, t: 1000, unc: 0 }];
  const of = (p) => unitOf(M.analyze([p, { id: "2", name: "C2", events: [], vbus: [{ t: 0, mv: 5080 }] }], action, 20000)[0], "1");
  const alone = of(port([{ t: 1055, mv: 4395 }, { t: 1252, mv: 4920 }]));
  assert.deepEqual([alone.method, alone.react_ms, alone.total_ms], ["a VBUS dip, no new list", null, null]);
  assert.deepEqual(alone.dip, { low_mv: 4395, at_ms: 55, ms: 197, res_ms: 50 });
  assert.equal(of(port([{ t: 1050, mv: 4900 }, { t: 1250, mv: 5080 }])).method, "nothing");
  const stays = of(port([{ t: 1100, mv: 4400 }]));
  assert.deepEqual([stays.method, stays.react_ms, stays.dip], ["VBUS moved, no new list", 100, null]);
  const cut = of(port([{ t: 1050, mv: 4400 }, { t: 1300, mv: 1000 }, { t: 2000, mv: 5080 }]));
  assert.deepEqual([cut.method, cut.react_ms, cut.dip, cut.dark_ms], ["supply cut", 300, null, 700]);
});

test("detach: the K2's own time stamp is the trigger, the other port gets its full list back", async () => {
  const s = await joinSetup();
  await s.rig.act("2", "attach");
  await s.run(12000);
  const before = s.world.t;
  assert.deepEqual(await s.rig.act("2", "detach"), { ok: true });
  await s.run(12000);
  const c = s.rig.changes().at(-1);
  assert.equal(c.title, "C2 detaches");
  assert.equal(s.rig.changes().length, 3, "the CC record of the detach is the same trigger");
  const u = unitOf(c, "1");
  near(u.react_ms, 400, 60, "react");
  assert.equal(u.after_w, 100);
  assert.deepEqual(c.attached, ["1"]);
  assert.equal(unitOf(c, "2").method, "own detach");
  assert.deepEqual(s.rig.slot("2").track.events.filter((e) => e.ev === "detached" || e.ev === "vbus_cut").map((e) => e.ev), ["detached"], "one event, no cut");
  assert.equal(unitOf(c, "2").dark_ms, null);
  for (const m of s.rig.changes().flatMap((x) => x.units.map((v) => v.method)))
    assert.ok(M.METHODS.includes(m) || /^(own (attach|ask|release|detach)|not in use)$/.test(m), m);
  near(c.t, before, 20, "trigger time");
});

test("a plug made by hand (no page action) is a change too", async () => {
  const s = await joinSetup();
  s.b.plug();
  await s.run(12000);
  const c = s.rig.changes().at(-1);
  assert.equal(c.title, "C2 attaches");
  assert.equal(c.source, "K2");
  assert.equal(unitOf(c, "1").after_w, 65);
});

test("no polls while a negotiation runs, and at most 3 requests a second when idle", async () => {
  const s = setup(), a = s.k2(1);
  a.plug();
  await s.run(2000);
  await s.connect(a);
  await s.run(2000);
  a.sent.length = 0;
  await s.run(20000);
  assert.ok(a.sent.length <= 60, a.sent.length + " requests in 20 s");
  assert.ok(!a.sent.some(([cmd]) => cmd === P.CMD.GET_PDOS), "the offers come from the trace");
  a.sent.length = 0;
  a.caps(F.LISTS.full);
  await s.run(1400);
  assert.ok(!a.sent.some(([cmd]) => cmd === P.CMD.GET_STATE || cmd === P.CMD.PD_TRIGGER_STATUS), JSON.stringify(a.sent.map((x) => x[0])));
});

test("refused commands say why and start no change", async () => {
  const s = setup(), a = s.k2(1);
  a.plug();
  await s.run(2000);
  await s.connect(a);
  await s.run(2000);
  a.refuse[P.CMD.PD_REQUEST] = [P.STATUS.BUSY, [6, 1]];
  assert.match((await s.rig.act("1", "request", { pos: 5, mv: 20000 })).error, /a protocol scan or tool owns the port/);
  a.refuse[0x4F] = [P.STATUS.BUSY, [4]];
  assert.match((await s.rig.act("1", "detach")).error, /powered from that port/);
  a.inline = true;
  await s.run(2000);
  a.sent.length = 0;
  for (const what of ["attach", "detach", "release"]) assert.match((await s.rig.act("1", what)).error, /inline/);
  assert.equal(a.sent.length, 0, "nothing is sent to an inline K2");
  assert.deepEqual(await s.rig.releaseAll(), []);
  assert.equal(s.rig.changes().length, 0);
  assert.match((await s.rig.act("2", "attach")).error, /No K2/);
});

test("a request the charger rejects keeps the PC tool's word and says it was not granted", async () => {
  const s = setup(), a = s.k2(1);
  a.plug();
  await s.run(2000);
  await s.connect(a);
  await s.run(2000);
  a.request = function (pos) {
    this.msg(false, 2 | 1 << 12, [(pos << 28) >>> 0]);
    s.world.later(30, () => this.msg(true, 4));      // Reject
  };
  await s.rig.act("1", "request", { pos: 5, mv: 20000 });
  await s.run(12000);
  const u = unitOf(s.rig.changes()[0], "1");
  assert.deepEqual([u.method, u.refused], ["own ask", true]);
});

test("older firmware: no pd detach, no lease, no trace stream", async () => {
  const s = setup(), old = { detach: false, lease: false, trace: false };
  const a = s.k2(1, { features: old }), b = s.k2(2, { features: old, uptime: 5000 });
  a.plug(); b.plug();
  await s.run(2000);
  assert.equal((await s.connect(a)).error, undefined);
  assert.equal((await s.connect(b)).error, undefined);
  const u = s.rig.slot("1").unit;
  assert.equal(u.has.detach, false);
  assert.equal(u.has.trace, false);
  assert.match((await s.rig.act("1", "detach")).error, /no pd detach/);
  assert.ok(!a.sent.some(([cmd]) => cmd === 0x4F), "0x4F is not sent to it");
  assert.match((await s.connect(a)).error, /slot 1 already/);
  b.vbus(0);
  await s.run(3000);
  assert.ok(s.rig.slot("2").track.events.some((e) => e.ev === "vbus_cut"), "the polled VBUS still shows a cut");
});

test("Which one is this: the screen blinks and the backlight mode returns", async () => {
  const s = setup(), a = s.k2(1), b = s.k2(2, { features: { power: false } });
  a.plug(); b.plug();
  await s.run(1000);
  await s.connect(a); await s.connect(b);
  assert.deepEqual(await s.rig.identify("1"), { ok: true });
  assert.deepEqual(a.forces, [2, 1, 2, 1, 2, 1, 0]);
  assert.match((await s.rig.identify("2")).error, /cannot blink/);
});

test("Disconnect stops the stream and empties the slot", async () => {
  const s = await joinSetup();
  s.a.sent.length = 0;
  await s.rig.remove("1");
  assert.ok(s.a.sent.some(([cmd, p]) => cmd === 0x73 && p[0] === 0), "trace stop sent");
  assert.equal(s.a.opened, false);
  assert.equal(s.rig.slot("1").track, null);
  assert.equal(s.rig.view().data.units["1"], undefined);
});

test("release all, and the export names no computer", async () => {
  const s = await joinSetup();
  s.a.sent.length = 0;
  const r = await s.rig.releaseAll();
  assert.deepEqual(r.map((x) => x.id), ["1", "2"]);
  assert.ok(s.a.sent.some(([cmd]) => cmd === P.CMD.PD_RELEASE));
  await s.run(12000);
  assert.equal(s.rig.slot("1").track.contract.mv, 5000);
  const report = s.rig.report();
  assert.equal(report.ports[0].name, "C1");
  assert.ok(report.changes.length >= 2 && report.events.length > 4);
  assert.doesNotMatch(JSON.stringify(report), /home|http|\/dev\//);
});

test("a supply cut with the same list brings the offered line back", async () => {
  const s = setup(), a = s.k2(1);
  a.plug();
  await s.run(2000);
  await s.connect(a);
  await s.run(1000);
  a.cut(600, a.list);
  await s.run(2000);
  const model = R.model(s.rig.view().data, s.rig.view().rows);
  assert.equal(model.units["1"].offer.at(-1).w, 100);
  assert.ok(model.units["1"].offer.length >= 2, "the line breaks at the cut");
});

test("twins: a name is doubted after both K2s went away, and after a reload with names", async () => {
  const s = setup(), a = s.k2(1), b = s.k2(2);
  a.plug(); b.plug();
  await s.run(2000);
  s.rig.slot("1").name = "C1"; s.rig.slot("2").name = "C2";
  await s.connect(a); await s.connect(b);
  assert.deepEqual(s.rig.slots.map((x) => x.doubt), [true, true, false], "a fresh page with names");
  await s.rig.identify("1"); await s.rig.identify("2");
  await s.run(1000);
  a.reboot(); await s.rig.lose(a); await s.run(3000); a.unplugged = false; await s.connect(a);
  assert.equal(s.rig.slot("1").doubt, false, "one of two came back: it can only be this one");
  a.reboot(); b.reboot(); await s.rig.lose(a); await s.rig.lose(b);
  await s.run(3000);
  a.unplugged = b.unplugged = false;
  await s.connect(b); await s.connect(a);
  assert.deepEqual(s.rig.slots.map((x) => x.doubt), [true, true, false]);
});

const SER_A = "0A1B2C3D", SER_B = "4ED13138";
const leaseSets = (d) => d.sent.filter((x) => x[0] === P.CMD.LEASE && x[1].length).length;

test("serials: K2s of one build are told apart without a lease probe, and named by serial", async () => {
  const s = setup(), a = s.k2(1, { serial: SER_A }), b = s.k2(2, { serial: SER_B });
  a.plug(); b.plug();
  await s.run(2000);
  await s.connect(a); await s.connect(b);
  assert.deepEqual(s.rig.slots.map((x) => x.serial), [SER_A, SER_B, null]);
  assert.deepEqual(s.rig.ports().map((p) => p.name), ["K2 " + SER_A, "K2 " + SER_B]);
  assert.equal(leaseSets(a) + leaseSets(b), 0);
  const dup = await s.connect(a.handle(), "3");
  assert.match(dup.error, /in slot 1 already/);
  s.rig.slot("1").name = "C1";
  assert.equal(s.rig.nameOf(s.rig.slot("1")), "C1");
});

test("serials: a fresh page puts each K2 back where its name is, with no doubt", async () => {
  const s = setup({ names: ["C1", "C2"], serials: [SER_A, SER_B] });
  const a = s.k2(1, { serial: SER_A }), b = s.k2(2, { serial: SER_B }), c = s.k2(3, { serial: "FFFF0001" });
  a.plug(); b.plug(); c.plug();
  await s.run(2000);
  await s.connect(b);
  await s.connect(c);
  await s.connect(a);
  assert.deepEqual(s.rig.slots.map((x) => x.unit && x.unit.device), [a, b, c]);
  assert.deepEqual(s.rig.slots.map((x) => x.doubt), [false, false, false]);
  await s.rig.remove("1");
  assert.equal(s.rig.slot("1").serial, null);
});

test("serials: names the page has no serial for are doubted until checked", async () => {
  const s = setup({ names: ["C1", "C2"] }), a = s.k2(1, { serial: SER_A }), b = s.k2(2, { serial: SER_B });
  a.plug(); b.plug();
  await s.run(2000);
  await s.connect(a); await s.connect(b);
  assert.deepEqual(s.rig.slots.map((x) => x.doubt), [true, true, false]);
});

test("serials: older firmware beside a new one keeps the slot number as its name", async () => {
  const s = setup(), a = s.k2(1, { serial: SER_A }), b = s.k2(2);
  a.plug(); b.plug();
  await s.run(2000);
  await s.connect(a); await s.connect(b);
  assert.deepEqual(s.rig.ports().map((p) => p.name), ["K2 " + SER_A, "K2 2"]);
  const dup = await s.connect(b.handle(), "3");
  assert.match(dup.error, /in slot 2 already/);
});

test("k2multi.html is one file with the shared sources unchanged, and k2.html links it once", () => {
  const html = readFileSync(path.join(web, "k2multi.html"), "utf8");
  for (const [tag, id, file] of [["script", "k2proto", "k2proto.js"], ["style", "k2kit", "k2kit.css"], ["script", "rigview", "rig.js"], ["script", "k2multi", "k2multi.js"]]) {
    const m = html.match(new RegExp("<" + tag + ' id="' + id + '">\\n([\\s\\S]*?)</' + tag + ">"));
    assert.ok(m, id + " block");
    assert.equal(m[1], readFileSync(path.join(web, file), "utf8"), file + " drifted: run make web-sync");
  }
  assert.match(html, /default-src 'none'/);
  assert.doesNotMatch(html, /<(script|link|img)[^>]+(src|href)="(https?:)?\/\//);
  assert.equal(readFileSync(path.join(web, "k2.html"), "utf8").split('href="k2multi.html"').length, 2);
});

// ---- the port's cable -------------------------------------------------------------------------------------------------
const attaches = (dev) => dev.sent.filter(([cmd]) => cmd === P.CMD.PD_ATTACH).map(([, p]) => p);
async function cableSetup(o, dev) {
  const s = setup(Object.assign({ needCable: true }, o)), a = s.k2(1, dev);
  a.plug();
  await s.run(2000);
  await s.connect(a);
  s.rig.slot("1").name = "C1";
  await s.run(2000);
  a.sent.length = 0;
  return { ...s, a, slot: s.rig.slot("1") };
}

test("the cable list is the firmware's built-in table", () => {
  const src = readFileSync(path.join(root, "src/pd/emrec.cpp"), "utf8");
  const table = src.slice(src.indexOf("kBuiltins{{"), src.indexOf("}};", src.indexOf("kBuiltins{{")));
  const labels = [...table.matchAll(/\{"\[[^\]]*\]", "([^"]+)"/g)].map((m) => m[1]);
  const hdr = readFileSync(path.join(root, "include/k2/pd/emrec.hpp"), "utf8");
  const num = (name) => Number(hdr.match(new RegExp(name + " = (\\d+)"))[1]);
  const ids = hdr.match(/kBuiltinIds\{([^}]*)\}/)[1].split(",").map((w) => (/^\s*\d+\s*$/.test(w) ? Number(w) : num(w.trim())));
  const rows = labels.map((label, row) => ({ id: ids[row], label }));
  const mine = M.CABLES.filter((c) => c.id !== null).sort((a, b) => a.id - b.id);
  assert.deepEqual(mine, rows);
  assert.deepEqual(M.CABLES.slice(0, 2).map((c) => c.id), [null, 1], "None, then the EPR cable");
});

test("a port stays at 3 A until it presents a cable; then 5 A and the EPR offers", async () => {
  const s = await cableSetup();
  const u = s.slot.unit;
  assert.equal(u.has.cable, true);
  assert.equal(u.cable, null);
  assert.equal(s.slot.cable, null);
  assert.equal(M.threeAmpOnly(u.words()), true);
  assert.deepEqual(await s.rig.act("1", "cable", { cable: 1 }), { ok: true });
  assert.deepEqual(attaches(s.a), [[0x88, 0x13, 0, 0, 0, 2]], "one attach: 5 V, built-in 1 as byte 2");
  await s.run(12000);
  assert.equal(s.slot.cable, 1);
  assert.equal(u.cable, 1);
  assert.equal(u.asked, true);
  assert.equal(M.threeAmpOnly(u.words()), false);
  const offers = M.fixedOffers(u.words(), u.ceilingMv());
  assert.deepEqual(offers.slice(-3).map((f) => [f.pos, f.mv, f.ma]), [[5, 20000, 5000], [8, 28000, 5000], [9, 36000, 3900]]);
  const c = s.rig.changes().at(-1);
  assert.equal(c.title, "C1 presents EPR 50V 5A");
  assert.equal(unitOf(c, "1").method, "own attach");
  assert.equal(unitOf(c, "1").dark_ms, null, "its own re-attach is not a supply cut");
  assert.equal(s.rig.changes().length, 1);
  assert.ok(R.model(s.rig.view().data, s.rig.view().rows, { marks: { cable: ["M", "cable changed"] } }).units["1"].markers.some((m) => m.kind === "cable"));
});

test("a 28 V EPR offer is requested by its position, and the SPR list keeps it listed", async () => {
  const s = await cableSetup();
  await s.rig.act("1", "cable", { cable: 1 });
  await s.run(5000);
  assert.deepEqual(await s.rig.act("1", "request", { pos: 8, mv: 28000 }), { ok: true });
  await s.run(5000);
  assert.deepEqual(s.a.sent.filter(([cmd]) => cmd === P.CMD.PD_REQUEST).map(([, p]) => p[0]), [8]);
  assert.equal(M.contractText(s.slot.track.contract), "28 V 5 A");
  s.a.caps(s.a.list);   // the charger repeats its SPR list
  await s.run(2000);
  assert.equal(s.slot.unit.words().length, 9, "the EPR offers of the same list stay");
  s.a.caps(F.LISTS.low);
  await s.run(100);
  assert.equal(s.slot.unit.words().length, 4, "another list drops them");
});

test("detach and Attach keep the cable; after a reboot Attach presents it again; None takes it away", async () => {
  const s = await cableSetup();
  await s.rig.act("1", "cable", { cable: 2 });
  await s.run(3000);
  await s.rig.act("1", "detach");
  await s.run(2000);
  s.a.sent.length = 0;
  await s.rig.act("1", "attach");
  assert.deepEqual(attaches(s.a), [[0x88, 0x13, 0, 0, 0]], "no cable byte: the K2 keeps it");
  await s.run(3000);
  assert.equal(s.slot.unit.cable, 2);

  s.a.reboot(); await s.rig.lose(s.a);
  await s.run(4000);
  s.a.unplugged = false;
  await s.connect(s.a);
  s.a.plug();
  await s.run(3000);
  assert.equal(s.slot.unit.cable, null, "a reboot clears it on the K2");
  assert.equal(s.slot.cable, 2, "the slot remembers the choice");
  s.a.sent.length = 0;
  await s.rig.act("1", "attach");
  assert.deepEqual(attaches(s.a), [[0x88, 0x13, 0, 0, 0, 3]]);
  await s.run(3000);
  assert.equal(s.slot.unit.cable, 2);

  s.a.sent.length = 0;
  assert.deepEqual(await s.rig.act("1", "cable", { cable: null }), { ok: true });
  assert.deepEqual(attaches(s.a), [[0x88, 0x13, 0, 0, 0, 0]]);
  assert.equal(s.slot.cable, null);
  await s.run(5000);
  assert.equal(s.rig.changes().at(-1).title, "C1 takes its cable away");
});

// "saved:N": a clone `pd attach` set, by its library id. "other": one armed with `emarker spoof`, or older firmware.
for (const cable of ["saved:258", "other"]) {
  test(`a saved clone armed on the K2 is shown and kept: ${cable}`, async () => {
    const s = setup({ needCable: true }), a = s.k2(1);
    a.plug();
    await s.run(2000);
    a.cable = cable;
    await s.connect(a);
    assert.equal(s.rig.slot("1").cable, cable);
    a.sent.length = 0;
    await s.rig.act("1", "attach");
    assert.deepEqual(attaches(a), [[0x88, 0x13, 0, 0, 0]]);
    assert.equal(M.cableLabel(cable), cable);
  });
}

test("firmware without the port cable never gets the cable byte", async () => {
  for (const features of [{ cable: false }, { cable: false, detach: false }]) {
    const s = await cableSetup({}, { features });
    s.slot.cable = 1;
    assert.equal(s.slot.unit.has.cable, false);
    assert.match((await s.rig.act("1", "cable", { cable: 1 })).error, /cannot present a cable/);
    assert.equal(attaches(s.a).length, 0);
    assert.deepEqual(await s.rig.act("1", "attach"), { ok: true });
    assert.ok(attaches(s.a).every((p) => p.length <= 5), JSON.stringify(attaches(s.a)));
  }
});

test("a cable the K2 does not take, and a refusal this page does not know, are said", async () => {
  const s = await cableSetup();
  s.a.takes = false;
  assert.match((await s.rig.act("1", "cable", { cable: 1 })).error, /did not take the cable/);
  assert.equal(s.slot.cable, null);
  s.a.takes = true;
  s.a.drops = true;
  assert.match((await s.rig.act("1", "cable", { cable: 1 })).error, /dropped the cable/);
  assert.equal(s.slot.cable, null);
  s.a.drops = false;
  s.a.refuse[P.CMD.PD_ATTACH] = [P.STATUS.BUSY, [8]];
  assert.match((await s.rig.act("1", "cable", { cable: 1 })).error, /e-marker spoof is on/);
  s.a.refuse[P.CMD.PD_ATTACH] = [P.STATUS.BUSY, [42]];
  assert.match((await s.rig.act("1", "cable", { cable: 1 })).error, /reason 42/);
  assert.equal(s.rig.actions.length, 0, "a failed change is not an action of the page");
});

test("clock: the least late report maps K2 time, a ping bounds the error", () => {
  const c = new M.Clock();
  c.add(1000, 505, 498);
  c.add(2000, 502);
  c.add(3000, 530);
  assert.equal(c.offset(1500), 502);
  assert.equal(c.unc(1500), 4);
  c.add(40000, 540);                    // the K2 clock lost ticks: a later window has its own offset
  assert.equal(c.offset(39000), 540);
});

test("the trace decoder: an unchanged list, a wrapped microsecond clock, a lost report", async () => {
  const s = setup(), a = s.k2(1, { uptime: 4294960 });   // 7 ms before the u32 microseconds wrap
  a.plug();
  await s.run(2000);
  await s.connect(a);
  await s.run(1000);
  a.caps(F.LISTS.full);
  await s.run(1000);
  const tr = s.rig.slot("1").track, caps = tr.events.filter((e) => e.ev === "caps");
  assert.equal(caps.length, 1);
  near(caps[0].k, a.millis() - 1000, 100, "K2 time after the wrap");
  a.record(16, [1, 0, 50, 0]);           // RxRepeat
  a.seq += 3;
  a.record(16, [1, 0, 50, 0]);
  await s.run(100);
  assert.equal(tr.events.filter((e) => e.ev === "caps").length, 3);
  assert.ok(tr.events.some((e) => e.ev === "lost"));
});
