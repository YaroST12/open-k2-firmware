// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The Twins, PD Limit and Battery pages in headless Chrome against the fake K2 (tests/support/fakepages.js): what the K2 shows and
// what its screen dropped (Position, SVID numbers, Modes, spoof counters), and which presses reach the "firmware". Skips without Chrome.
import { test, before, after } from "node:test";
import assert from "node:assert/strict";
import { findChrome, launch, startServer } from "./support/chrome.mjs";

const skip = findChrome() ? false : "no chrome";
let srv, page;
before(async () => {
  if (skip) return;
  srv = await startServer();
  page = await launch({ width: 1280, height: 900 });
  await page.goto(srv.url + "#home");
  await page.until('window.__fake && document.getElementById("status").textContent !== "not connected"', 10000, "the fake link");
});
after(async () => {
  if (page) await page.close();
  if (srv) await srv.close();
});
const go = (r) => page.eval("location.hash = " + JSON.stringify("#" + r));
const text = (id) => page.eval("document.getElementById(" + JSON.stringify(id) + ").textContent");
const sent = () => page.eval("JSON.parse(JSON.stringify(__fake.sent))");
const clear = () => page.eval("__fake.sent.length = 0");
const press = (act) => page.eval("document.querySelector('.k-act[data-act=" + act + "]').click()");
const foot = () => text("k-foot");

test("Twins: the list with the K2's notes, Details with Position, SVID numbers and Modes, USB lines", { skip }, async () => {
  await page.eval(String.raw`__fake.twins[1].declared = { pt: [1], svids: [0xFF01, 0x8087, 0x1234], modes: [{ svid: 0xFF01, vdo: 0xC45 }] }`);
  await go("twins");
  await page.until('document.querySelectorAll("#tw-list .k-rl-row").length === 2', 8000, "two twins");
  assert.match(await text("tw-list"), /2 of 12/);
  await page.eval('document.querySelectorAll("#tw-list .k-rl-row")[1].click()');
  await page.until('/gets 27 of 45W, charger/.test(document.getElementById("tw-list").textContent)', 4000, "the focused note");
  await page.until('/USB 3.2 Gen2/.test(document.getElementById("tw-det").textContent)', 8000, "the USB text");
  const d = await text("tw-det");
  for (const w of ["Laptop", "Position3, Fixed", "Asked15V 3A", "SVIDsDISPLAYPORT INTEL/TB +1", "SVID idsFF01 8087 1234", "ModeFF01 00000C45", "PDO 2 9V 3A", "Cable20V 3A"])
    assert.ok(d.includes(w), w + " in " + d);
  assert.match(await page.eval('document.getElementById("tw-det").innerHTML'), /k-rg/, "the sink PDO grid");
  assert.deepEqual([...await page.errors], []);
});

test("Twins: rename is one press, delete two, save as twin turns into a confirm when the K2 asks for one", { skip }, async () => {
  await go("twins");
  await page.until('document.getElementById("tw-name")', 4000, "the name field");
  await clear();
  await page.eval('var i = document.getElementById("tw-name"); i.value = "Work laptop"; i.dispatchEvent(new Event("input", { bubbles: true }))');
  await press("twrename");
  await page.until("__fake.sent.length === 1", 3000, "rename");
  assert.deepEqual((await sent())[0], { call: "twinRename", seq: 2, name: "Work laptop" });
  await page.until('/Work laptop/.test(document.getElementById("tw-list").textContent)', 4000, "renamed in the list");
  await clear();
  await press("twdel");
  await page.until("/Armed/.test(document.getElementById('k-foot').textContent)", 3000, "armed");
  assert.deepEqual(await sent(), []);
  await press("twdel");
  await page.until("__fake.sent.length === 1", 3000, "delete");
  assert.deepEqual((await sent())[0], { call: "twinDelete", seq: 2 });
  await page.until('document.querySelectorAll("#tw-list .k-rl-row").length === 1', 4000, "one twin left");
  await clear();
  await page.eval("__fake.twinSaveNeedsConfirm = true");
  await page.eval('__fake.twinInline = { polls: [{ running: true, pending: true, done: false, phase: "ask", step: "Get_Sink_Cap", why: "none", match: "unknown", learn: { how: "no identify", store_err: "ok", seq: 0, existed: false, unchanged: false } }, { running: false, pending: false, done: true, phase: "done", step: "done", why: "none", match: "same contract", learn: { how: "ok", store_err: "ok", seq: 2, existed: false, unchanged: false } }] }');
  await press("twsave");
  await page.until("/Armed/.test(document.getElementById('k-foot').textContent)", 3000, "the K2 asked for a confirm");
  assert.deepEqual(await sent(), [{ call: "action", name: "twin-save", confirm: false }]);
  await press("twsave");
  await page.until('document.querySelectorAll("#tw-list .k-rl-row").length === 2', 8000, "the list re-read");
  assert.deepEqual((await sent())[1], { call: "action", name: "twin-save", confirm: true });
  assert.ok((await sent()).some((s) => s.call === "twinInlineStatus"), "polled inline status");
  assert.match(await foot(), /Saved as twin 2/);

  // Busy: the page asks nothing of the device by itself; it reads why (an inline start without its confirm never starts)
  await clear();
  await page.eval('__fake.twinSaveNeedsConfirm = false; __fake.twinSaveBusy = true; __fake.twinRefusal = "no device inline"; __fake.twinInline = null');
  await press("twsave");
  await page.until("/Nothing saved/.test(document.getElementById('k-foot').textContent)", 4000, "the refusal");
  assert.deepEqual(await sent(), [{ call: "action", name: "twin-save", confirm: false }, { call: "twinInlineStart", confirm: false }]);
  assert.match(await foot(), /no record of this device .*ASK DEVICE/);
  await clear();
  await page.eval('__fake.twinRefusal = "a test or trigger owns the ports"');
  await press("twsave");
  await page.until("/owns the ports/.test(document.getElementById('k-foot').textContent)", 4000, "the K2's reason");
  assert.ok(!(await sent()).some((s) => s.call === "identifyRun"), "no Identify from SAVE AS TWIN");
  assert.equal(await page.eval('document.querySelectorAll("#tw-list .k-rl-row").length'), 2, "nothing saved");
  await page.eval("__fake.twinSaveBusy = false");

  // a plain save under a confirm: an earlier run's finished status is not this save's result
  await clear();
  await page.eval('__fake.twinInline = { polls: [{ running: false, pending: false, done: true, phase: "done", step: "done", why: "charger resets when asked", match: "unknown", learn: { how: "nothing sniffed", store_err: "ok", seq: 0, existed: false, unchanged: false } }] }');
  await page.eval("__fake.twinSaveNeedsConfirm = true");
  await press("twsave");
  await page.until("/Armed/.test(document.getElementById('k-foot').textContent)", 3000, "armed");
  await press("twsave");
  await page.until("/Saved as a twin/.test(document.getElementById('k-foot').textContent)", 5000, "saved, the stale status ignored");

  // an interrogation that ran and learned nothing says why
  await clear();
  await page.eval('__fake.twinInline = { fail: true, polls: [{ running: true, pending: true, done: false, phase: "ask", step: "Get_Sink_Cap", why: "none", match: "unknown", learn: { how: "no identify", store_err: "ok", seq: 0, existed: false, unchanged: false } }, { running: false, pending: false, done: true, phase: "done", step: "done", why: "charger resets when asked", match: "unknown", learn: { how: "nothing sniffed", store_err: "ok", seq: 0, existed: false, unchanged: false } }] }');
  await press("twsave");
  await page.until("/Armed/.test(document.getElementById('k-foot').textContent)", 3000, "armed for fail test");
  await press("twsave");
  await page.until('/The charger resets when asked/.test(document.getElementById("k-foot").textContent)', 5000, "reported inline learn failure");

  // one that never ends is aborted on the K2 at the time limit, and the hint goes
  await clear();
  await page.eval('__fake.twinInline = { fail: true, polls: [{ running: true, pending: true, done: false, phase: "ask", step: "Get_Sink_Cap", why: "none", match: "unknown", learn: { how: "no identify", store_err: "ok", seq: 0, existed: false, unchanged: false } }] }');
  await press("twsave");
  await page.until("/Armed/.test(document.getElementById('k-foot').textContent)", 3000, "armed for the time limit");
  await press("twsave");
  await page.until('/Asking device inline/.test(document.getElementById("tw-list").textContent)', 4000, "the hint while it runs");
  await page.until("__fake.sent.some(function (s) { return s.call === 'twinInlineAbort'; })", 20000, "aborted at the limit");
  await page.until("/Inline learn stopped/.test(document.getElementById('k-foot').textContent)", 4000, "the time limit said");
  assert.doesNotMatch(await text("tw-list"), /Asking device inline/);
  await page.eval("__fake.twinSaveNeedsConfirm = false; __fake.twinInline = null");
  assert.deepEqual([...await page.errors], []);
});

test("PD Limit: the overview, the cut steppers, ARM needs two presses and sends the draft; OFF two presses", { skip }, async () => {
  await go("pdlimit");
  await page.until('/Sink asked/.test(document.getElementById("lim-over").textContent)', 6000, "overview");
  assert.equal(await page.eval('document.querySelectorAll("#b-pdlimit .k-kb").length'), 0, "PD Limit names the kinds as text (badges stay in the visual areas)");
  assert.match(await text("lim-over"), /Fixed.*PPS.*SPR AVS/s);
  assert.match(await text("lim-cut"), /Set a limit first|no cap/);
  assert.equal(await page.eval("document.querySelector('.k-act[data-act=limarm]').disabled"), true, "nothing to arm without a limit");
  for (let i = 0; i < 6; i++) await page.eval("document.querySelector('.k-btn[data-step=\"limw+\"]').click()");
  await page.eval("document.querySelector('.k-btn[data-step=\"limpps-\"]').click()");
  assert.match(await text("lim-cut"), /30W/);
  await clear();
  await press("limarm");
  await page.until("/Armed. Press again within [0-9]+ s to arm the PD limit/.test(document.getElementById('k-foot').textContent)", 3000, "armed");
  assert.match(await foot(), /link resets/);
  assert.deepEqual(await sent(), []);
  await press("limarm");
  await page.until("__fake.sent.length === 1", 3000, "arm");
  const a = (await sent())[0];
  assert.equal(a.call, "pdLimitArm"); assert.equal(a.cfg.limit_mw, 30000); assert.equal(a.cfg.pps.enabled, false); assert.equal(a.cfg.fixed.enabled, true);
  await page.until('/LIM 30W/.test(document.getElementById("lim-over").textContent)', 4000, "the LIM pill");
  await clear();
  await press("limoff"); await press("limoff");
  await page.until("__fake.sent.length === 1", 3000, "off");
  assert.deepEqual((await sent())[0], { call: "pdLimitOff" });
  assert.deepEqual([...await page.errors], []);
});

test("Battery: the run, totals and both phases", { skip }, async () => {
  await page.eval("__fake.seed()");
  await go("battery");
  await page.until('/Phase 2/.test(document.getElementById("bat-phases").textContent)', 8000, "phases");
  const r = await text("bat-run"), p = await text("bat-phases");
  assert.match(r, /round-trip/); assert.match(r, /OFFLINE/); assert.match(r, /FAILED/); assert.match(r, /4294\.967Wh/);
  assert.match(p, /charge, manual/); assert.match(p, /discharge, running/); assert.match(p, /resumed 63x/);
  assert.doesNotMatch(r + p, /undefined|NaN/);
  assert.deepEqual([...await page.errors], []);
});

test("Spoof: the asked / replied counters sit beside the state", { skip }, async () => {
  await go("cable");
  await page.until('/65535 \\/ 65535/.test(document.getElementById("saved").textContent)', 8000, "seeded counters");
  assert.match(await text("saved"), /ARMED/);
});

test("Sink: Identify shows the sink PDO words as PD levels, a count for older firmware", { skip }, async () => {
  await go("sink");
  await page.until("document.querySelector('#id-body [data-act=identify]')", 6000, "the Identify panel");
  await page.eval("document.querySelector('#id-body [data-act=identify]').click()");
  await page.until('/Interrogation/.test(document.getElementById("id-body").textContent)', 6000, "identify done");
  assert.match(await text("id-body"), /Sink PDOs\s*3/);
  assert.equal(await page.eval('document.querySelectorAll("#id-body .k-rg .k-vc").length'), 0, "a bare count draws no grid");
  // the firmware's reply: sink_pdos is the list of 32-bit PDO words (5 V 3 A, 9 V 3 A)
  await page.eval("__fake.idSinkPdos = [0x0001912C, 0x0002D12C]");
  await page.until("!document.querySelector('#id-body [data-act=identify]').disabled", 4000, "idle again");
  await page.eval("document.querySelector('#id-body [data-act=identify]').click()");
  await page.until('document.querySelectorAll("#id-body .k-rg .k-vc").length === 2', 6000, "the PD levels grid");
  assert.match(await text("id-body"), /Sink PDOs\s*2/);
  assert.deepEqual(await page.eval('Array.from(document.querySelectorAll("#id-body .k-rg .k-vl")).map(function (e) { return e.textContent; })'), ["5V", "9V"]);
  assert.doesNotMatch(await text("id-body"), /102700|184620/, "no raw PDO integers");
  assert.match(await text("sink-info"), /2 sink PDOs/);
});

test("Sink: a charger that shows no sink side is no sink", { skip }, async () => {
  await page.eval("(function () { var R = K2Proto.K2Remote.prototype, st = R.stateBase || (R.stateBase = R.state); R.state = async function () { var s = await st.call(this); s.pd_valid = true; s.link = Object.assign({}, s.link, { inline: false }); return s; }; __fake.matchBase = R.match; R.match = async function () { return Object.assign(await __fake.matchBase.call(this), { request_seen: false }); }; })()");
  await go("sink");
  await new Promise((r) => setTimeout(r, 1500));   // one state poll
  for (const drp of [false, true]) {
    await page.eval("__fake.idSinkPdos = []; __fake.idDualRole = " + drp);
    await page.until("!document.querySelector('#id-body [data-act=identify]').disabled", 4000, "idle");
    await page.eval("document.querySelector('#id-body [data-act=identify]').click()");
    await page.until("/no sink side/.test(document.getElementById('sink-info').textContent) === " + !drp, 6000, "the verdict");
    assert.equal(/It has no sink side/.test(await text("id-body")), !drp);
  }
  await page.eval("K2Proto.K2Remote.prototype.match = __fake.matchBase; __fake.idSinkPdos = [0x0001912C, 0x0002D12C]; delete __fake.idDualRole");
});

test("Sink: RESET & RE-READ resets the link when the sink is inline, and asks a sink alone again", { skip }, async () => {
  const pressSink = () => page.eval("document.querySelector('#sink-acts .k-act[data-act=resetlink]').click()");
  const inline = (on) => page.eval("(function () { var R = K2Proto.K2Remote.prototype, st = R.stateBase || (R.stateBase = R.state); R.state = async function () { var s = await st.call(this); s.link = Object.assign({}, s.link, { inline: " + on + " }); return s; }; })()");
  await go("sink");
  await inline(true);   // GET_STATE link flags bit 2: a sink is attached through the K2
  await new Promise((r) => setTimeout(r, 1500));   // one state poll
  await clear();
  await pressSink();
  await page.until("/Armed. Press again within [0-9]+ s to reset the link/.test(document.getElementById('k-foot').textContent)", 3000, "armed as a link reset");
  await pressSink();
  await page.until("__fake.sent.length >= 1", 4000, "inline");
  assert.deepEqual((await sent())[0], { call: "linkReset", confirm: true });
  await page.until("!document.querySelector('#sink-acts .k-act[data-act=resetlink]').disabled", 8000, "idle again");
  assert.ok(!(await sent()).some((s) => s.call === "identifyRun"), "no Identify inline");
  await inline(false);
  await new Promise((r) => setTimeout(r, 1500));
  await clear();
  await pressSink();
  await page.until("/Armed. Press again within [0-9]+ s to re-interrogate the attached sink/.test(document.getElementById('k-foot').textContent)", 3000, "armed as a re-read");
  await pressSink();
  await page.until("__fake.sent.length >= 1", 4000, "alone");
  assert.deepEqual((await sent())[0], { call: "identifyRun", confirm: false });
  await page.until("!document.querySelector('#sink-acts .k-act[data-act=resetlink]').disabled", 8000, "idle again");
  assert.deepEqual([...await page.errors], []);
});

test("K2: FS CHECK and FS SCRUB say what the K2 answered", { skip }, async () => {
  await go("k2");
  await page.until("document.querySelector('.k-act[data-act=fscheck]')", 8000, "the FS actions");
  await clear();
  await press("fscheck");
  await page.until("/FS ok/.test(document.getElementById('k-foot').textContent)", 4000, "check");
  assert.match(await foot(), /131\/146 blocks\. Cards 3 files, 24 records, 0 bad\. Cables 1 files, 2 records, 0 bad/);
  await press("fsscrub");
  await page.until("/Armed/.test(document.getElementById('k-foot').textContent)", 3000, "scrub arms");
  assert.deepEqual(await sent(), [{ call: "fsCheck" }]);
  await press("fsscrub");
  await page.until("/FS scrubbed/.test(document.getElementById('k-foot').textContent)", 4000, "scrub");
  assert.match(await foot(), /4 blocks erased, 2 merged, 1 duplicates, 3 temp files\. 127\/146 blocks used/);
  await clear();
  await press("logget");
  await page.until("/No saved log/.test(document.getElementById('k-foot').textContent)", 4000, "empty saved log");
  assert.deepEqual(await sent(), [{ call: "savedLog" }]);
  await page.eval("__fake.savedLog = 'line one\\n'");
  await press("logget");
  await page.until("/Saved log downloaded: 9 bytes/.test(document.getElementById('k-foot').textContent)", 4000, "download");
  await page.eval("__fake.fsBad = true");
  await press("fscheck");
  await page.until("/FS check failed/.test(document.getElementById('k-foot').textContent)", 4000, "a damaged volume is an error");
  assert.doesNotMatch(await foot(), /undefined|NaN/);
  assert.deepEqual([...await page.errors], []);
});

test("Charger test: Depth and Sweep step are a draft, nothing is written before START", { skip }, async () => {
  await go("settings");
  await page.until("document.querySelectorAll('#set-list .k-it').length > 3", 8000, "the settings read");
  await go("test");
  await page.until("/K2 now: /.test(document.getElementById('ctr-depth-note').textContent)", 6000, "the K2's own value");
  await clear();
  await page.eval(`document.querySelector('#ctr-depth [data-seg="ctdepth:2"]').click()`);
  await page.eval('var s = document.getElementById("ctr-sweep"); s.value = "3"; s.dispatchEvent(new Event("change", { bubbles: true }))');
  await new Promise((r) => setTimeout(r, 1200));   // a settings poll must not take the draft back
  assert.deepEqual((await sent()).filter((s) => s.call === "settingsSet"), [], "no write before START");
  assert.match(await text("ctr-depth-note"), /Sweeps.*K2 now: .*START writes yours/);
  assert.equal(await page.eval('document.getElementById("ctr-sweep").value'), "3");
  assert.deepEqual([...await page.errors], []);
});

test("badge split: kind badges only on the visual pages; the FC readout and the 50V cable wear theirs", { skip }, async () => {
  const kb = (sel) => page.eval("document.querySelectorAll(" + JSON.stringify(sel) + ").length");
  const settle = () => new Promise((r) => setTimeout(r, 900));
  for (const pg of ["pdreq", "pdlimit", "spec"]) { await go(pg); await settle(); assert.equal(await kb('[data-page="' + pg + '"] .k-kb'), 0, pg + " names kinds as text"); }
  await go("twins"); await settle();
  await page.eval("document.querySelector('#tw-list [data-id]').click()"); await settle();
  assert.match(await text("b-twins"), /Details/);
  assert.equal(await kb('[data-page="twins"] .k-kb'), 0, "twins names kinds as text");
  for (const pg of ["home", "link", "charger"]) { await go(pg); await settle(); assert.ok(await kb('[data-page="' + pg + '"] .k-kb') > 0, pg + " keeps its badges"); }
  await page.eval("__fake.seed(); document.getElementById('connect').click(); document.getElementById('connect').click()");
  await page.until('document.getElementById("status").textContent === "connected"', 8000, "reconnected");
  await go("home");
  await page.until("document.querySelectorAll('#hm-right .k-shd-r .k-kb-fc').length === 2", 8000, "the FC readout badges");
  assert.equal(await page.eval("Array.from(document.querySelectorAll('#hm-right .k-shd-r .k-kb-fc')).map(function (e) { return e.textContent; }).join(' ')"), "AFC FCP");
  await go("cable");
  await page.until("document.querySelectorAll('#cab-info .k-kb-epr').length === 1", 8000, "the 50V cable's EPR badge");
  await go("link"); await settle();
  assert.equal(await kb("#lk-cab .k-kb-epr"), 1, "the Cable slice's EPR rating key");
  assert.match(await text("lk-cab"), /240W/, "the hero is the cable's watts, as the K2's slice");
  assert.match(await text("lk-cab"), /50V 5A/);
  assert.deepEqual([...await page.errors], []);
});

test("A failed action shows in the banner until the next user action", { skip }, async () => {
  await page.eval(String.raw`(function () { var R = K2Proto.K2Remote.prototype; R.ctBase = R.chargerTest;
    R.chargerTest = async function (what) { if (what === "results") throw new Error("the K2 refused: busy"); return R.ctBase.call(this, what); }; })()`);
  try {
    await page.eval('document.getElementById("ct-refresh").disabled = false; document.getElementById("ct-refresh").click()');
    await page.until('/charger test failed: the K2 refused: busy/.test(document.getElementById("banner").textContent)', 4000, "the banner");
    assert.ok(await page.eval('document.getElementById("banner").classList.contains("show")'));
    await page.eval('document.dispatchEvent(new Event("pointerdown"))');
    assert.equal(await text("banner"), "");
  } finally {
    await page.eval("(function () { var R = K2Proto.K2Remote.prototype; R.chargerTest = R.ctBase; })()");
  }
});
