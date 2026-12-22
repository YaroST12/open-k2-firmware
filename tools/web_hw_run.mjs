#!/usr/bin/env node
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// "Find the power split" of tools/web/k2multi.html on real K2s without a person at the browser: the page runs in headless
// Chrome, its navigator.hid is a bridge to the K2s named here (tools/web_hid_bridge.py, which holds each K2's lock).
//
//   node tools/web_hw_run.mjs --k2 <port path> --k2 <port path> [--k2 <port path>] --out <dir>
//        [--names C1,C2] [--more] [--cable keep] [--limit 1200]
//
// The ports go up to their best level (28 V with EPR). Writes result.json (the page's export), session.json (every change
// and event) and screenshots of the run and the result at 1280 and 380 px, light and dark. Ctrl-C presses Stop and waits
// until the ports are back at 5 V. Exit 0 = the measurement is complete. --fake <charger> uses simulated K2s
// (tests/support/fakemulti.js), --speed N runs their clock N times as fast.
import { spawn } from "node:child_process";
import { mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import http from "node:http";
import { createRequire } from "node:module";
import net from "node:net";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { launch, sleep } from "../tests/support/chrome.mjs";

const here = path.dirname(fileURLToPath(import.meta.url));

export function args(argv) {
  const a = { k2: [], out: null, names: [], more: false, cable: "epr", limit: 1200, fake: null, speed: 1 };
  const value = (i) => { if (argv[i] === undefined) throw new Error(argv[i - 1] + " needs a value"); return argv[i]; };
  for (let i = 0; i < argv.length; i++) {
    const k = argv[i];
    if (k === "--k2") a.k2.push(value(++i));
    else if (k === "--out") a.out = path.resolve(value(++i));
    else if (k === "--names") a.names = value(++i).split(",");
    else if (k === "--more") a.more = true;
    else if (k === "--cable") a.cable = value(++i);
    else if (k === "--limit") a.limit = Number(value(++i));
    else if (k === "--fake") a.fake = value(++i);
    else if (k === "--speed") a.speed = Number(value(++i));
    else throw new Error("unknown argument " + k);
  }
  if (!a.out) throw new Error("--out <dir> is required");
  if (a.k2.length < 2 || a.k2.length > 3 || new Set(a.k2).size !== a.k2.length) throw new Error("name two or three different K2s with --k2 (python3 tools/k2_select.py list)");
  if (a.speed !== 1 && !a.fake) throw new Error("--speed is for --fake only");
  if (!["epr", "keep"].includes(a.cable)) throw new Error("--cable is epr or keep");
  return a;
}

// one K2: {product, send(hex), onData(lines), onGone(), stop()}
function bridge(id, extra, env) {
  // detached: Ctrl-C must not cut the way back to 5 V
  const py = spawn("python3", [path.join(here, "web_hid_bridge.py"), "--k2", id, ...extra], { stdio: ["pipe", "pipe", "pipe"], env, detached: true });
  const b = { id, onData: () => {}, onGone: () => {}, send: (hex) => { if (py.stdin.writable) py.stdin.write(hex + "\n"); } };
  let err = "", rest = "", ready = false;
  py.stdin.on("error", () => {});
  py.stderr.on("data", (d) => { err += d; });
  const gone = new Promise((r) => py.on("close", r));
  b.stop = async () => { py.stdin.end(); const t = setTimeout(() => py.kill("SIGTERM"), 3000); await gone; clearTimeout(t); };
  return new Promise((resolve, reject) => {
    py.on("error", reject);
    gone.then((code) => { if (ready) b.onGone(); else reject(new Error("K2 " + id + ": " + (err.trim() || "the bridge exited with " + code))); });
    py.stdout.on("data", (d) => {
      const lines = (rest + d).split("\n");
      rest = lines.pop();
      if (!ready && lines.length) { ready = true; b.product = lines.shift().replace(/^ready /, ""); resolve(b); }
      if (lines.length) b.onData(lines);
    });
  });
}

// simulated K2s behind unix sockets, one world clock
async function simulate(a, dir) {
  const F = createRequire(import.meta.url)("../tests/support/fakemulti.js");
  const world = new F.World({ charger: a.fake });
  const servers = [], extra = [], k2s = [];
  for (let i = 0; i < a.k2.length; i++) {
    const k2 = new F.FakeK2(world, { port: i + 1, uptime: 1e5 + 5000 * i }), file = path.join(dir, "k2-" + i);
    k2.plug();
    const srv = net.createServer((s) => {
      let buf = Buffer.alloc(0);
      k2.oninputreport = (e) => s.write(Buffer.from(e.data.buffer, e.data.byteOffset, e.data.byteLength));
      s.on("data", (d) => {
        buf = Buffer.concat([buf, d]);
        for (; buf.length >= 65; buf = buf.subarray(65)) k2.sendReport(0, new Uint8Array(buf.subarray(1, 65)));
      });
      s.on("error", () => {});
    });
    await new Promise((r) => srv.listen(file, r));
    servers.push(srv); extra.push(["--socket", file]); k2s.push(k2);
  }
  world.advance(2000);
  let last = performance.now();
  const timer = setInterval(() => { const now = performance.now(); world.advance((now - last) * a.speed); last = now; }, 5);
  return { extra, k2s, env: { ...process.env, K2_LOCK_FILE: path.join(dir, "k2-device.lock"), K2_LOCK_OWNER_PID: "" }, stop: () => { clearInterval(timer); servers.forEach((s) => s.close()); } };
}

// runs in the page before its scripts: navigator.hid with the bridged K2s, already allowed
function stub(k2s, names, speed) {
  if (speed !== 1) { const real = performance.now.bind(performance); performance.now = () => real() * speed; }
  const listeners = { connect: [], disconnect: [] };
  const devs = k2s.map((product, i) => ({
    vendorId: 0x0716, productId: 0x5060, productName: product, opened: false, oninputreport: null, gone: false,
    open() { this.opened = true; return Promise.resolve(); },
    close() { this.opened = false; return Promise.resolve(); },
    sendReport(id, frame) {
      if (this.gone) return Promise.reject(new Error("the K2 is gone"));
      const f = new Uint8Array(frame.buffer || frame, frame.byteOffset || 0, frame.byteLength), full = new Uint8Array(64);
      full.set(f);
      window.__hwsend(i + " " + Array.from(full, (b) => b.toString(16).padStart(2, "0")).join(""));
      return Promise.resolve();
    },
  }));
  const hid = { getDevices: () => Promise.resolve(devs.filter((d) => !d.gone)), requestDevice: () => Promise.resolve([]), addEventListener: (type, fn) => listeners[type].push(fn) };
  Object.defineProperty(Navigator.prototype, "hid", { get: () => hid, configurable: true });
  window.__hwin = (i, lines) => lines.forEach((hex) => {
    const data = new Uint8Array(64);
    for (let k = 0; k < 64; k++) data[k] = parseInt(hex.substr(2 * k, 2), 16);
    if (devs[i].oninputreport) devs[i].oninputreport({ data: new DataView(data.buffer) });
  });
  window.__hwgone = (i) => { devs[i].gone = true; listeners.disconnect.forEach((fn) => fn({ device: devs[i] })); };
  if (names.length) localStorage.setItem("k2multi.names", JSON.stringify(names));
}

export async function run(a, say = console.log) {
  mkdirSync(a.out, { recursive: true });
  const dir = mkdtempSync(path.join(os.tmpdir(), "k2-web-")), bridges = [];
  let sim = null, srv = null, page = null, code = 1, asked = 0;
  const onInt = () => { asked++; if (asked > 1) say("still putting the ports back to 5 V"); };
  process.on("SIGINT", onInt); process.on("SIGTERM", onInt);
  try {
    if (a.fake) sim = await simulate(a, dir);
    for (let i = 0; i < a.k2.length; i++) bridges.push(await bridge(a.k2[i], sim ? sim.extra[i] : [], sim ? sim.env : process.env));
    say("K2s open: " + bridges.map((b) => b.id + " (" + b.product + ")").join(", "));
    const html = readFileSync(path.join(here, "web/k2multi.html"));
    srv = http.createServer((req, res) => { const ok = req.url === "/"; res.writeHead(ok ? 200 : 404, { "content-type": "text/html; charset=utf-8" }); res.end(ok ? html : ""); });
    await new Promise((r) => srv.listen(0, "127.0.0.1", r));
    page = await launch({ width: 1280, height: 900 });
    page.on("Runtime.bindingCalled", (p) => { if (p.name === "__hwsend") { const at = p.payload.indexOf(" "); bridges[Number(p.payload.slice(0, at))].send(p.payload.slice(at + 1)); } });
    await page.send("Runtime.addBinding", { name: "__hwsend" });
    await page.send("Page.addScriptToEvaluateOnNewDocument", { source: "(" + stub + ")(" + JSON.stringify(bridges.map((b) => b.product)) + "," + JSON.stringify(a.names) + "," + a.speed + ");" });
    bridges.forEach((b, i) => {
      b.onData = (lines) => { page.send("Runtime.evaluate", { expression: "window.__hwin && __hwin(" + i + "," + JSON.stringify(lines) + ")" }).catch(() => {}); };
      b.onGone = () => { say("K2 " + b.id + " is gone"); page.send("Runtime.evaluate", { expression: "window.__hwgone && __hwgone(" + i + ")" }).catch(() => {}); };
    });
    await page.goto("http://127.0.0.1:" + srv.address().port + "/");
    const shots = async (name) => {
      for (const width of [1280, 380]) for (const dark of [false, true]) {
        await page.send("Emulation.setEmulatedMedia", { features: [{ name: "prefers-color-scheme", value: dark ? "dark" : "light" }] });
        await page.shot(path.join(a.out, name + "-" + width + (dark ? "-dark" : "") + ".png"), { width });
      }
      await page.size(1280, 900);
    };
    await page.until("window.__k2multi && __k2multi.rig.slots.filter(function (s) { return s.unit && s.unit.state; }).length === " + bridges.length, 30000, "the page to connect the K2s");
    await sleep(1500);
    await shots("before");
    const why = await page.eval('document.getElementById("find").disabled ? document.getElementById("consent").textContent : ""');
    if (why) throw new Error("the page refuses: " + why);
    await page.eval('document.getElementById("more").checked = ' + a.more + '; document.getElementById("cable").value = ' + JSON.stringify(a.cable) + '; document.getElementById("find").click()');
    const t0 = Date.now();
    let told = "", shot = false, stopped = false, first = false;
    for (;;) {
      const s = await page.eval('({ busy: __k2multi.split.busy(), first: __k2multi.split.run.first_s, fine: document.getElementById("fine").textContent, head: document.getElementById("head").textContent, lead: document.getElementById("lead").textContent })');
      if (!s.busy) break;
      if (s.head !== told) { told = s.head; say(Math.round((Date.now() - t0) / 1000) + " s: " + s.head + " " + s.lead); }
      if (!first && s.first !== undefined) { first = shot = true; say("result on show after " + s.first + " s. " + s.fine); await shots("first"); }
      if (!shot && Date.now() - t0 > 40000 / a.speed) { shot = true; await shots("running"); }
      if (!stopped && (asked || Date.now() - t0 > a.limit * 1000)) { stopped = true; say(asked ? "stopping" : "over the time limit: stopping"); await page.eval('document.getElementById("stop").click()'); }
      await sleep(300);
    }
    const end = await page.eval('({ state: __k2multi.split.run.state, error: __k2multi.split.run.error, rest: __k2multi.split.run.atRest, result: __k2multi.split.run.result(), session: __k2multi.rig.report(),' +
      ' words: Array.from(document.querySelectorAll("#head, #lead, #facts li, #timing")).filter(function (e) { return !e.closest("[hidden]"); }).map(function (e) { return e.textContent; }) })');
    writeFileSync(path.join(a.out, "result.json"), JSON.stringify(end.result, null, 1) + "\n");
    writeFileSync(path.join(a.out, "session.json"), JSON.stringify(end.session, null, 1) + "\n");
    await shots("result");
    say(end.state + (end.error ? ": " + end.error : "") + ", " + end.result.steps.length + " steps in " + end.result.took_s + " s");
    end.words.forEach((w) => say("  " + w));
    say(end.rest ? "every port is at 5 V" : "NOT every port was seen back at 5 V: check the K2s");
    page.errors.forEach((e) => say("page error: " + e));
    code = end.state === "done" && end.rest && !page.errors.length ? 0 : 1;
    return { code, end };
  } finally {
    // a failure of this script with a raised output: the page releases what it can before the bridges close
    if (page) {
      await page.eval("(async function () { if (window.__k2multi && __k2multi.split.busy()) { __k2multi.split.run.stop(); for (var i = 0; i < 200 && __k2multi.split.busy(); i++) await new Promise(function (r) { setTimeout(r, 100); }); } })()").catch(() => {});
      bridges.forEach((b) => { b.onData = () => {}; b.onGone = () => {}; });
      await page.close();
    }
    for (const b of bridges) await b.stop();
    if (sim) sim.stop();
    if (srv) { srv.closeAllConnections(); srv.close(); }
    process.off("SIGINT", onInt); process.off("SIGTERM", onInt);
    rmSync(dir, { recursive: true, force: true });
  }
}

if (process.argv[1] === fileURLToPath(import.meta.url)) {
  let a;
  try { a = args(process.argv.slice(2)); } catch (e) { console.error("web_hw_run: " + e.message); process.exit(2); }
  run(a).then((r) => { process.exitCode = r.code; }, (e) => { console.error("web_hw_run: " + e.message); process.exitCode = 1; });
}
