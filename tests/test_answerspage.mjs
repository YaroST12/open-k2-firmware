// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The Charger page's answers in headless Chrome: against the scripted fake (when it reads, when it refuses to ask), then through
// tools/k2_web_relay.py --fake, where the relay counts every request that reached the K2. Skips without Chrome. K2_SHOTS=<dir> keeps PNGs.
import { test, before, after } from "node:test";
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import path from "node:path";
import { findChrome, launch, startServer, root, sleep } from "./support/chrome.mjs";
import { vectors } from "./support/answers.mjs";

const skip = findChrome() ? false : "no chrome", shots = process.env.K2_SHOTS || "";
const TEXT = 'document.getElementById("c-ans").innerText', has = (re) => re + ".test(" + TEXT + ")";
const FOOT = 'document.getElementById("k-foot").textContent';
const press = (id) => 'document.querySelector("#c-ans [data-act=\\"' + id + '\\"]").click()';
let srv;
before(async () => { if (!skip) srv = await startServer(); });
after(async () => { if (srv) await srv.close(); });

// GET_STATE: 57 bytes with PD valid; flags: the link byte (4 = inline), survey: 1 = the K2 is asking
const STATE = 'function (pd, link, survey) { return async function () { var b = new Uint8Array(57); b[1] = pd ? 1 : 0; b[2] = 2; b[3] = pd ? 3 : 0; b[4] = pd; b[6] = 1; b[40] = link; b[54] = survey; b[55] = 1; b[56] = 3; return K2Proto.decodeState(b); }; }';

test("reads when the attach or an answer changes, not on a timer; a sink inline or a running job is a refusal with its reason", { skip, timeout: 120000 }, async () => {
  const page = await launch({ width: 1280, height: 900 });
  const reads = () => page.eval("[__fake.ansReads.pd, __fake.ansReads.ufcs]");
  const setState = (pd, link, survey) => page.eval("K2Proto.K2Remote.prototype.state = (" + STATE + ")(" + [pd, link, survey] + ")");
  try {
    await page.goto(srv.url + "#home");
    await page.until('document.getElementById("status").textContent === "connected"', 10000, "the fake link");
    await setState(1, 0, 0);
    await page.eval("__fake.answers = " + JSON.stringify({ pd: vectors.pd.a120m.hex, ufcs: vectors.ufcs.a120m.hex }));
    await sleep(1500);
    assert.deepEqual(await reads(), [0, 0], "another page is open: nothing is read");
    await page.eval('location.hash = "#charger"');
    await page.until(has("/Get_Source_Info\\s+not supported/"), 8000, "the answers");
    await sleep(3500);
    assert.deepEqual(await reads(), [1, 1], "no polling");
    // a log line of a new answer: one read of that kind
    await page.eval("__fake.answers.pd = " + JSON.stringify(vectors.pd.dps_cut_hot.hex) + "; __fake.link.onLog('msg#1185 0 0 1 0 0 0 0 0\\nmsg#1182 82 6 0 2 32 1\\n')");
    await page.until(has("/45 W now, up to 65 W/"), 8000, "the power cut");
    assert.deepEqual(await reads(), [2, 1]);
    // READ ANSWERS reads the K2, ASK AGAIN has it ask
    await page.eval(press("readanswers"));
    await page.until("/The charger was not asked/.test(" + FOOT + ")", 8000, "read answers");
    assert.equal(await page.eval("__fake.sent.length"), 0, "reading sends nothing");
    await page.eval(press("askagain"));
    await page.until("/asked every question again/.test(" + FOOT + ")", 8000, "ask again");
    assert.deepEqual(await page.eval("__fake.sent.map(function (s) { return s.call; })"), ["askAgain"]);
    // the K2's Busy, a named job, no contract
    await page.eval('__fake.fail = { call: "askAgain", status: 4 }; ' + press("askagain"));
    await page.until("/The K2 refused to ask/.test(" + FOOT + ")", 8000, "Busy");
    await page.eval('K2Proto.K2Remote.prototype.stateSession = async function () { return { busy: "pd-spec" }; }; ' + press("askagain"));
    await page.until("/PD Spec is running/.test(" + FOOT + ")", 8000, "a running job");
    assert.equal(await page.eval("__fake.sent.length"), 2, "a running job is not disturbed");
    await page.eval('K2Proto.K2Remote.prototype.stateSession = async function () { return { busy: "none" }; }; __fake.asked = { state: "aborted", attach_failed: true }; ' + press("askagain"));
    await page.until("/No PD contract came/.test(" + FOOT + ")", 8000, "no contract");
    // the K2 asks by itself: read once at its end
    const n = (await reads())[0];
    await setState(1, 0, 1);
    await page.until('document.querySelector("#c-ans [data-act=askagain]").disabled', 8000, "asking now");
    await setState(1, 0, 0);
    await page.until("__fake.ansReads.pd === " + (n + 1), 8000, "one read at the end");
    // inline: the button is off and the page says why
    await setState(1, 4, 0);
    await page.until('document.querySelector("#c-ans [data-act=askagain]").disabled && ' + has("/A sink is attached through the K2, which only listens then/"), 8000, "inline");
    // a live UFCS session that asks nothing is read once; its end is one more read, and nothing says it still runs
    const ufcs = async (v) => page.eval("__fake.answers.ufcs = " + JSON.stringify(vectors.ufcs[v].hex)), at = async () => (await reads())[1];
    assert.ok(await page.eval(has("/UFCS answers come from a Medium or Deep charger test/")), "where they come from");
    let u = await at();
    await ufcs("live_nothing_asked");
    await page.eval("__fake.link.onLog('msg#41 9 2 5010 5000 0\\n')");
    await page.until(has("/session running/"), 8000, "a session");
    await sleep(2500);
    assert.equal(await at(), u + 1, "nothing is on its way");
    await ufcs("a120m");
    await page.eval("__fake.link.onLog('msg#41 9 0 5010 0 0\\n')");
    await page.until(has("/from the last session/") + " && !" + has("/session running/"), 8000, "the session's end");
    assert.equal(await at(), u + 2);
    // a question in the air: looked at again until it is answered
    await ufcs("running");
    await page.eval("__fake.link.onLog('msg#41 9 2 5010 5000 0\\n')");
    await page.until("__fake.ansReads.ufcs >= " + (u + 5), 8000, "looks again");
    await ufcs("a120m");
    await page.until(has("/5.15 V/"), 8000, "answered");
    // another charger: the K2 gives no answers of the one before, and the page asks it again
    await ufcs("other_charger");
    await setState(0, 0, 0);
    await page.until(has("/No PD charger attached/"), 8000, "the first one is gone");
    await setState(1, 0, 0);
    await page.until(has("/the last session was with another charger/") + " && !" + has("/5.15 V/"), 8000, "another charger");
    // unplugged: the last charger's PD answers go
    await setState(0, 0, 0);
    await page.until(has("/No PD charger attached/") + " && !" + has("/45 W/"), 8000, "detached");
    assert.deepEqual([...page.errors], []);
  } finally { await page.close(); }
});

test("a firmware without the answers: no section", { skip, timeout: 60000 }, async () => {
  const page = await launch({ width: 1280, height: 900 });
  try {
    await page.goto(srv.url + "#charger");
    await page.until("window.__fake && __fake.ansReads.pd > 0 && __fake.ansReads.ufcs > 0", 10000, "asked once");
    await sleep(1500);
    assert.equal(await page.eval('document.getElementById("c-ans").hidden'), true);
    assert.deepEqual(await page.eval("[__fake.ansReads.pd, __fake.ansReads.ufcs]"), [1, 1]);
  } finally { await page.close(); }
});

async function relay(answers) {
  const p = spawn("python3", [path.join(root, "tools/k2_web_relay.py"), "--port", "0", "--fake", "--answers", answers], { stdio: ["ignore", "pipe", "ignore"] });
  const url = await new Promise((res, rej) => {
    let s = "";
    p.stdout.on("data", (d) => { s += d; const m = /(http:\/\/127\.0\.0\.1:\d+)/.exec(s); if (m) res(m[1]); });
    p.on("exit", (c) => rej(new Error("relay exited " + c)));
  });
  return { url, stats: async () => (await (await fetch(url + "/relay/stats")).json()).requests, stop: () => new Promise((r) => { p.on("exit", r); p.kill(); }) };
}

const SETS = shots ? ["a120m", "dps_cut_hot,a120m", "power_bank,all_answered", "nothing_asked"] : ["dps_cut_hot,a120m"];
test("through the relay: the wire's bytes on the page, two frames for the PD answers and one for UFCS", { skip, timeout: 180000 }, async () => {
  for (const set of SETS) for (const width of shots ? [1280, 960, 420] : [420]) {
    const r = await relay(set);
    const page = await launch({ width, height: 900, mobile: width < 700 });
    try {
      await page.goto(r.url + "/?relay#charger");
      await page.until(has("/Verify_Request/") + " && " + has("/Get_Country_Info/"), 15000, "the answers");
      await sleep(2500);
      const n = await r.stats();
      assert.deepEqual([n["47:09"], n["52:07"], n["47:0a"]], [2, 1, undefined], "read once, never asked");
      if (set.startsWith("dps_cut_hot")) {
        assert.match(await page.eval(TEXT), /45 W now, up to 65 W/);
        assert.match(await page.eval(TEXT), /2d 2d 41 00 5a 04 01 40/);
      }
      assert.ok(await page.eval("document.documentElement.scrollWidth <= innerWidth + 1"), "no sideways scroll");
      if (shots) {
        await page.eval('document.getElementById("c-ans").scrollIntoView()');
        await sleep(200);
        await page.shot(path.join(shots, set.replace(",", "+") + "_" + width + ".png"));
        await page.eval('document.querySelector("#c-ans [data-act=askagain]").scrollIntoView({ block: "center" })');
        await sleep(200);
        await page.shot(path.join(shots, set.replace(",", "+") + "_" + width + "_end.png"));
      }
      await page.eval(press("askagain"));
      await page.until("/asked every question again/.test(" + FOOT + ")", 15000, "ask again");
      assert.equal((await r.stats())["47:0a"], 1);
      assert.deepEqual([...page.errors], []);
    } finally { await page.close(); await r.stop(); }
  }
});
