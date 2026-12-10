#!/usr/bin/env node
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The dashboard (tools/web/k2.html) in headless Chrome against a K2 through tools/k2_web_relay.py: a scripted check list,
// a screenshot per check and verdict.json in the runs dir. Starts the relay itself (and stops it) unless --relay names one.
//
//   node tools/web_qa_real.mjs --runs <dir> [--fake] [--idle 60] [--relay http://127.0.0.1:8766] [--rename-any]
//
// Checks: connect; Home live values; Charger library (lists cards, a card renders its grid and PD Spec part, no library DOM change
// and no card read while idle, a rename through the relay's command endpoint gives exactly one list re-read, then the old name is
// put back); the charger-test results page; Settings. The card read counts come from the relay's per-command frame counts
// (/relay/stats), the DOM changes from a MutationObserver on the library section. Exit 0 when every check passes.
// A rename touches the user's saved card: only a card with a name someone gave it is renamed (and named back), unless --rename-any.
import { spawn } from "node:child_process";
import { mkdirSync, writeFileSync } from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { launch, sleep } from "../tests/support/chrome.mjs";

const here = path.dirname(fileURLToPath(import.meta.url));

function args(argv) {
  const a = { idle: 60, fake: false, relay: null, runs: null, renameAny: false, width: 1280, height: 1400 };
  for (let i = 0; i < argv.length; i++) {
    const k = argv[i];
    if (k === "--runs") a.runs = argv[++i];
    else if (k === "--idle") a.idle = Number(argv[++i]);
    else if (k === "--relay") a.relay = argv[++i].replace(/\/+$/, "");
    else if (k === "--fake") a.fake = true;
    else if (k === "--rename-any") a.renameAny = true;
    else throw new Error("unknown argument " + k);
  }
  if (!a.runs) throw new Error("--runs <dir> is required");
  return a;
}

// The relay as a child: resolves {url, stop} once it prints its address.
function startRelay(fake) {
  const py = spawn("python3", [path.join(here, "k2_web_relay.py"), "--port", "0"].concat(fake ? ["--fake"] : []), { stdio: ["ignore", "pipe", "pipe"] });
  let err = "";
  py.stderr.on("data", (d) => { err += d; });
  const exited = new Promise((r) => py.on("exit", (code) => r(code)));
  const stop = async () => {
    if (py.exitCode === null) { py.kill("SIGTERM"); const t = setTimeout(() => py.kill("SIGKILL"), 5000); await exited; clearTimeout(t); }
  };
  return new Promise((resolve, reject) => {
    let out = "";
    py.stdout.on("data", (d) => {
      out += d;
      const m = /http:\/\/127\.0\.0\.1:(\d+)\//.exec(out);
      if (m) resolve({ url: "http://127.0.0.1:" + m[1], stop, log: () => err });
    });
    exited.then((code) => reject(new Error("relay exited (" + code + "): " + err.trim())));
  });
}

export async function run(o) {
  mkdirSync(o.runs, { recursive: true });
  const relay = o.relay ? { url: o.relay, stop: async () => {}, log: () => "" } : await startRelay(o.fake);
  const checks = [];
  let page = null;
  const stats = async () => (await fetch(relay.url + "/relay/stats")).json();
  const cmd = async (argv) => (await fetch(relay.url + "/relay/cmd", { method: "POST", headers: { "X-K2": "1", "content-type": "application/json" }, body: JSON.stringify({ argv }) })).json();
  const count = (s, pre) => Object.entries(s.requests).filter(([k]) => k.startsWith(pre)).reduce((n, [, v]) => n + v, 0);
  const text = (sel) => page.eval(`(document.querySelector(${JSON.stringify(sel)}) || {}).textContent || ""`);
  async function check(name, fn) {
    const c = { name, pass: false, detail: {} };
    checks.push(c);
    const errs = page ? page.errors.length : 0;
    try { await fn(c.detail); c.pass = true; } catch (e) { c.error = e.message; }
    if (page) {
      if (page.errors.length > errs) { c.page_errors = page.errors.slice(errs); c.pass = false; }
      c.shot = path.join(o.runs, checks.length + "-" + name.replace(/[^a-z0-9]+/gi, "-").toLowerCase() + ".png");
      try { await page.shot(c.shot, { full: false }); } catch (e) { c.shot_error = e.message; }
    }
    console.log((c.pass ? "PASS " : "FAIL ") + name + (c.error ? ": " + c.error : ""));
    return c.pass;
  }
  const must = (ok, what) => { if (!ok) throw new Error(what); };
  try {
    page = await launch({ width: o.width || 1280, height: o.height || 1400 });
    await check("connect", async (d) => {
      await page.goto(relay.url + "/?relay#home");
      await page.until('document.getElementById("status").textContent === "connected"', 30000, "connected");
      d.status = await text("#status");
      d.fw = await text("#fw");
      d.via = await page.eval("document.body.textContent.indexOf('relay') >= 0");
    });
    await check("home live values", async (d) => {
      await page.eval("location.hash = '#home'");
      await page.until("/\\d+\\.\\d+\\s*V/.test(document.querySelector('#main').innerText)", 15000, "a volts reading on Home");
      d.volts = await page.eval("(document.querySelector('#main').innerText.match(/\\d+\\.\\d+\\s*V/) || [''])[0]");
    });
    let card = null, listOneRead = 0;
    await check("library lists cards", async (d) => {
      const s0 = await stats();
      await page.eval("location.hash = '#cards'");
      await page.until("document.querySelectorAll('#cards [data-id]').length > 0", 30000, "a card in the list");
      await page.until("/Up to date/.test(document.getElementById('lb-status').textContent)", 60000, "the list read settles");
      const s1 = await stats();
      listOneRead = count(s1, "62:00") - count(s0, "62:00");
      d.cards = await page.eval("Array.prototype.map.call(document.querySelectorAll('#cards [data-id]'), function (e) { return e.getAttribute('data-id'); })");
      d.list_frames_per_read = listOneRead;
      d.count = await text("#rc-count");
      card = d.cards[0];
    });
    await check("library card renders grid and PD Spec", async (d) => {
      must(card !== null, "no card to open");
      await page.eval(`document.querySelector('#cards [data-id="${card}"]').click()`);
      await page.until("document.getElementById('rd-card').textContent.length > 200", 30000, "the card");
      await page.until("/penalty \\(0 is ideal\\)|No PD Spec run/.test(document.getElementById('c-cards').textContent)", 30000, "the PD Spec part (a summary or No PD Spec run)");
      d.card = card;
      d.head = (await text("#lb-head")).slice(0, 160);
      d.grid = await page.eval("!!document.querySelector('#rd-card .k-rg, #rd-card [class*=k-rg]')");
      d.pdspec = await page.eval("/penalty \\(0 is ideal\\)/.test(document.getElementById('c-cards').textContent) ? 'summary' : 'no PD Spec run'");
      must(d.grid, "no result grid in the card");
    });
    await check("library idle " + o.idle + " s: no DOM change, no card read", async (d) => {
      await sleep(2500);   // the card's own reads settle
      await page.eval(`(function () { window.__mut = []; new MutationObserver(function (ms) { ms.forEach(function (m) { window.__mut.push(m.type + " " + (m.target.id || m.target.className || m.target.nodeName) + (m.attributeName ? " @" + m.attributeName : "")); }); })
        .observe(document.getElementById("c-cards"), { subtree: true, childList: true, characterData: true, attributes: true }); })()`);
      const s0 = await stats();
      await sleep(o.idle * 1000);
      const s1 = await stats();
      d.mutations = await page.eval("__mut.length");
      d.first_mutations = await page.eval("__mut.slice(0, 8)");
      d.card_frames = count(s1, "62:") - count(s0, "62:");
      d.pdspec_frames = count(s1, "5a:") - count(s0, "5a:");
      d.requests = Object.fromEntries(Object.keys(s1.requests).map((k) => [k, s1.requests[k] - (s0.requests[k] || 0)]).filter(([, v]) => v));
      must(d.mutations === 0, d.mutations + " library DOM changes");
      must(d.card_frames === 0 && d.pdspec_frames === 0, "card reads while idle: " + d.card_frames + " CARDS, " + d.pdspec_frames + " PD_SPEC frames");
    });
    await check("library rename: exactly one re-read", async (d) => {
      const shown = await cmd(["cards", "show", String(card)]);
      must(shown.rc === 0, "cards show: " + (shown.error || shown.rc));
      const c = shown.result.card, old = c.name || "";
      d.card = card; d.old = old; d.name_auto = !!c.name_auto;
      if (!o.renameAny && (!old || c.name_auto)) { d.skipped = "the card has no name someone gave it (pass --rename-any to rename it anyway)"; return; }
      const tmp = old.endsWith(" Q") ? old.slice(0, -2) || "QA" : (old.slice(0, 18) + " Q").trimStart();
      d.tmp = tmp;
      await sleep(1000);
      const s0 = await stats();
      const r = await cmd(["cards", "rename", String(card), tmp]);
      must(r.rc === 0, "cards rename: " + (r.error || r.rc));
      await page.until(`document.getElementById('cards').textContent.indexOf(${JSON.stringify(tmp)}) >= 0`, 30000, "the new name in the list");
      await page.until("/Up to date/.test(document.getElementById('lb-status').textContent)", 60000, "the re-read settles");
      await sleep(3000);
      const s1 = await stats();
      d.events = s1.events - s0.events;
      d.list_frames = count(s1, "62:00") - count(s0, "62:00");
      d.card_frames = count(s1, "62:01") - count(s0, "62:01");
      d.list_frames_per_read = listOneRead;
      const back = old ? await cmd(["cards", "rename", String(card), old]) : { rc: 0 };
      d.restored = back.rc === 0 ? old || "(left as " + tmp + ": the card had no name)" : "FAILED: " + back.error;
      if (old) await page.until(`document.getElementById('cards').textContent.indexOf(${JSON.stringify(old)}) >= 0`, 30000, "the old name back");
      must(d.events >= 1, "no change event reached the page");
      must(d.list_frames === listOneRead, "list frames " + d.list_frames + ", one read is " + listOneRead);
      must(back.rc === 0, "restoring the name failed");
    });
    await check("results page", async (d) => {
      await page.eval("location.hash = '#test'");
      await page.until("document.getElementById('main').getAttribute('data-route') === 'test' && document.getElementById('c-chargertest').innerText.trim().length > 20", 30000, "the charger-test page");
      await sleep(1500);
      d.text = (await page.eval("document.getElementById('c-chargertest').innerText")).replace(/\s+/g, " ").slice(0, 240);
    });
    await check("settings", async (d) => {
      await page.eval("location.hash = '#settings'");
      await page.until("document.getElementById('main').getAttribute('data-route') === 'settings' && Array.prototype.some.call(document.querySelectorAll('#main [data-page].on'), function (p) { return p.innerText.trim().length > 20; })", 30000, "the Settings page");
      await sleep(1500);
      d.text = (await page.eval("Array.prototype.map.call(document.querySelectorAll('#main [data-page].on'), function (p) { return p.innerText; }).join(' ')")).replace(/\s+/g, " ").slice(0, 240);
    });
  } finally {
    const end = { at: new Date().toISOString(), relay: relay.url, pass: checks.length > 0 && checks.every((c) => c.pass), checks };
    try { end.stats = await stats(); } catch (e) { end.stats_error = e.message; }
    if (page) { end.console_tail = page.console.slice(-20); await page.close(); }
    await relay.stop();
    end.relay_log = relay.log().slice(-2000);
    writeFileSync(path.join(o.runs, "verdict.json"), JSON.stringify(end, null, 1) + "\n");
    console.log((end.pass ? "PASS" : "FAIL") + ": " + checks.filter((c) => c.pass).length + "/" + checks.length + " checks; " + path.join(o.runs, "verdict.json"));
    return end;
  }
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  const v = await run(args(process.argv.slice(2)));
  process.exit(v.pass ? 0 : 1);
}
