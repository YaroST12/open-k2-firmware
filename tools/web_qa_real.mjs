#!/usr/bin/env node
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The dashboard (tools/web/k2.html) in headless Chrome against a K2 through tools/k2_web_relay.py: a scripted check list,
// a screenshot per check and verdict.json in the runs dir. Starts the relay itself (and stops it) unless --relay names one.
//
//   node tools/web_qa_real.mjs --runs <dir> [--sections a,b] [--k2 <port>] [--fake] [--idle 60] [--relay <url>] [--rename-any]
//
// --sections picks from home, library, rename, results, settings (the default: all of those) and dashboard, datalink, guard,
// ripple (tools/web_qa_sections.mjs: real hardware at 5 V; guard switches the output on). "connect" always runs; rename and
// results bring library with them. --k2 names the K2 for the relay (K2_DEVICE does too).
//
// Checks: connect; Home live values; Charger library (lists cards, a card renders its grid and PD Spec part, no library DOM change
// and no card read while idle, a rename through the relay's command endpoint gives exactly one list re-read, then the old name is
// put back); results: the charger-test page (a grid or the "No run yet" state) and the card's results with its PD Spec report;
// Settings. The card read counts come from the relay's per-command frame counts
// (/relay/stats), the DOM changes from a MutationObserver on the library section. Exit 0 when every check passes.
// A rename touches the user's saved card: only a card with a name someone gave it is renamed (and named back), unless --rename-any.
import { spawn } from "node:child_process";
import { mkdirSync, writeFileSync } from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { launch, sleep } from "../tests/support/chrome.mjs";
import * as hw from "./web_qa_sections.mjs";

const PAGE_SECTIONS = ["home", "library", "rename", "results", "settings"];

export function pickSections(list) {
  const want = list && list.length ? list : PAGE_SECTIONS;
  const bad = want.filter((s) => !PAGE_SECTIONS.includes(s) && !hw.SECTIONS.includes(s));
  if (bad.length) throw new Error("unknown section " + bad.join(", ") + "; sections: " + PAGE_SECTIONS.concat(hw.SECTIONS).join(", "));
  return new Set(want.includes("rename") || want.includes("results") ? want.concat("library") : want);
}

const here = path.dirname(fileURLToPath(import.meta.url));

function args(argv) {
  const a = { idle: 60, fake: false, relay: null, runs: null, renameAny: false, width: 1280, height: 1400, sections: null, k2: null };
  for (let i = 0; i < argv.length; i++) {
    const k = argv[i];
    if (k === "--runs") a.runs = argv[++i];
    else if (k === "--idle") a.idle = Number(argv[++i]);
    else if (k === "--relay") a.relay = argv[++i].replace(/\/+$/, "");
    else if (k === "--fake") a.fake = true;
    else if (k === "--sections") a.sections = argv[++i].split(",").filter(Boolean);
    else if (k === "--k2") a.k2 = argv[++i];
    else if (k === "--rename-any") a.renameAny = true;
    else throw new Error("unknown argument " + k);
  }
  if (!a.runs) throw new Error("--runs <dir> is required");
  return a;
}

// The relay as a child: resolves {url, stop} once it prints its address.
function startRelay(fake, k2) {
  const py = spawn("python3", [path.join(here, "k2_web_relay.py"), "--port", "0"].concat(fake ? ["--fake"] : [], k2 ? ["--k2", k2] : []), { stdio: ["ignore", "pipe", "pipe"] });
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

// k2_remote on its own (the relay is stopped by then and holds nothing).
function k2Remote(k2, argv) {
  const py = spawn("python3", [path.join(here, "k2_remote.py")].concat(k2 ? ["--k2", k2] : [], argv), { stdio: ["ignore", "pipe", "pipe"] });
  let out = "", err = "";
  py.stdout.on("data", (d) => { out += d; });
  py.stderr.on("data", (d) => { err += d; });
  return new Promise((r) => py.on("close", (rc) => r({ rc, out, err })));
}

// The guard section's empty rule sets come back only with a reboot (rules live in RAM): reboot, wait for the K2, read them.
export async function clearByReboot(kinds, remote, wait = sleep) {
  const c = { name: "guard: empty rules back after a reboot", pass: false, detail: { kinds } };
  const read = async (argv) => {
    let r;
    for (let i = 0; i < 30; i++) {
      await wait(1000);
      r = await remote(["--json"].concat(argv));
      if (r.rc === 0) return JSON.parse(r.out);
    }
    throw new Error(argv.join(" ") + " did not answer after the reboot: " + r.err.trim());
  };
  try {
    const r = await remote(["reboot"]);
    if (r.rc !== 0) throw new Error("reboot: " + r.err.trim());
    for (const kind of kinds) {
      const cmd = kind === "limit" ? "charge-limit" : "fuse", cfg = (await read([cmd, "status"]))[kind].cfg;
      c.detail[kind] = cfg;
      const rules = kind === "limit" ? ["mwh", "mah", "secs", "tail_ma"] : ["ov_mv", "uv_mv", "oc_ma", "op_mw"];
      if (rules.some((k) => cfg[k])) throw new Error("the " + kind + " rules are not empty: " + JSON.stringify(cfg));
    }
    c.pass = true;
  } catch (e) { c.error = e.message; }
  return c;
}

export async function run(o) {
  const want = pickSections(o.sections);
  mkdirSync(o.runs, { recursive: true });
  const relay = o.relay ? { url: o.relay, stop: async () => {}, log: () => "" } : await startRelay(o.fake, o.k2);
  // Ctrl-C or a supervisor's SIGTERM: stop the relay (it holds the K2 and its lock) and Chrome before exiting
  const bail = (sig) => { console.log("stopped by " + sig); Promise.allSettled([page ? page.close() : null, relay.stop()]).then(() => process.exit(130)); };
  const onSig = ["SIGINT", "SIGTERM"].map((sig) => { const f = () => bail(sig); process.once(sig, f); return [sig, f]; });
  const checks = [];
  let page = null, rebootFor = null;
  const stats = async () => (await fetch(relay.url + "/relay/stats")).json();
  const cmd = async (argv) => (await fetch(relay.url + "/relay/cmd", { method: "POST", headers: { "X-K2": "1", "content-type": "application/json" }, body: JSON.stringify({ argv }) })).json();
  const delta = (a, b) => Object.fromEntries(Object.keys(b.requests).map((k) => [k, b.requests[k] - (a.requests[k] || 0)]).filter(([, v]) => v));
  // what the library reads a card with: CARDS (every op) and PD_SPEC op 4 (the run saved with a card)
  const cardReads = (s) => count(s, "62:") + count(s, "5a:04");
  // until the card reads stop for quiet ms (a re-read in several requests, a second one right after it)
  async function settled(quiet = 2000, ms = 60000) {
    let last = cardReads(await stats()), at = Date.now();
    for (const t0 = Date.now(); Date.now() - t0 < ms; await sleep(250)) {
      const n = cardReads(await stats());
      if (n !== last) { last = n; at = Date.now(); } else if (Date.now() - at >= quiet) return;
    }
    throw new Error("card reads did not stop in " + ms / 1000 + " s");
  }
  const count = (s, pre) => Object.entries(s.requests).filter(([k]) => k.startsWith(pre)).reduce((n, [, v]) => n + v, 0);
  const text = (sel) => page.eval(`(document.querySelector(${JSON.stringify(sel)}) || {}).textContent || ""`);
  async function check(name, fn, view) {
    const c = { name, pass: false, detail: {} };
    checks.push(c);
    const before = page, errs = page ? page.errors.length : 0;
    let s0 = null;
    try { s0 = await stats(); } catch (e) { /* the relay is gone: the check says why */ }
    try { await fn(c.detail); c.pass = true; } catch (e) { c.error = e.message; }
    try { if (s0) c.requests = delta(s0, await stats()); } catch (e) { /* as above */ }
    if (page) {
      const thrown = page === before ? page.errors.slice(errs) : (before ? before.errors.slice(errs) : []).concat(page.errors);
      if (thrown.length) { c.page_errors = thrown; c.pass = false; }
      c.shot = path.join(o.runs, checks.length + "-" + name.replace(/[^a-z0-9]+/gi, "-").toLowerCase() + ".png");
      try {
        if (view) await page.size(o.width || 1280, view.height);   // a section's own card, whole
        await page.shot(c.shot, view ? { full: true, selector: view.selector } : { full: false });
        if (view) await page.size(o.width || 1280, o.height || 1400);
      } catch (e) { c.shot_error = e.message; }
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
    if (want.has("home")) {
      await check("home live values", async (d) => {
        await page.eval("location.hash = '#home'");
        await page.until("/\\d+\\.\\d+\\s*V/.test(document.querySelector('#main').innerText)", 15000, "a volts reading on Home");
        d.volts = await page.eval("(document.querySelector('#main').innerText.match(/\\d+\\.\\d+\\s*V/) || [''])[0]");
      });
    }
    let card = null;
    if (want.has("library")) {
      await check("library lists cards", async (d) => {
        const s0 = await stats();
        await page.eval("location.hash = '#cards'");
        await page.until("document.querySelectorAll('#cards [data-id]').length > 0", 30000, "a card in the list");
        await page.until("/Up to date/.test(document.getElementById('lb-status').textContent)", 60000, "the list read settles");
        const s1 = await stats();
        d.list_reads = s1.list_reads - s0.list_reads;   // 0 when the page read the list before (Home counts the cards)
        d.cards = await page.eval("Array.prototype.map.call(document.querySelectorAll('#cards [data-id]'), function (e) { return e.getAttribute('data-id'); })");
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
        await settled();   // the card's own reads
        await page.eval(`(function () { window.__mut = []; new MutationObserver(function (ms) { ms.forEach(function (m) { window.__mut.push(m.type + " " + (m.target.id || m.target.className || m.target.nodeName) + (m.attributeName ? " @" + m.attributeName : "")); }); })
          .observe(document.getElementById("c-cards"), { subtree: true, childList: true, characterData: true, attributes: true }); })()`);
        const s0 = await stats();
        await sleep(o.idle * 1000);
        const s1 = await stats();
        d.mutations = await page.eval("__mut.length");
        d.first_mutations = await page.eval("__mut.slice(0, 8)");
        d.card_frames = count(s1, "62:") - count(s0, "62:");
        d.pdspec_frames = count(s1, "5a:04") - count(s0, "5a:04");
        must(d.mutations === 0, d.mutations + " library DOM changes");
        must(d.card_frames === 0 && d.pdspec_frames === 0, "card reads while idle: " + d.card_frames + " CARDS, " + d.pdspec_frames + " PD_SPEC op 4 frames");
      });
    }
    if (want.has("rename")) {
      await check("library rename: exactly one re-read", async (d) => {
        const shown = await cmd(["cards", "show", String(card)]);
        must(shown.rc === 0, "cards show: " + (shown.error || shown.rc));
        const c = shown.result.card, old = c.name || "";
        d.card = card; d.old = old; d.name_auto = !!c.name_auto;
        if (!o.renameAny && (!old || c.name_auto)) { d.skipped = "the card has no name someone gave it (pass --rename-any to rename it anyway)"; return; }
        const tmp = old.endsWith(" Q") ? old.slice(0, -2) || "QA" : (old.slice(0, 18) + " Q").trimStart();
        d.tmp = tmp;
        await settled();
        const s0 = await stats();
        let renamed = false;
        try {
          const r = await cmd(["cards", "rename", String(card), tmp]);
          must(r.rc === 0, "cards rename: " + (r.error || r.rc));
          renamed = true;
          await page.until(`document.getElementById('cards').textContent.indexOf(${JSON.stringify(tmp)}) >= 0`, 30000, "the new name in the list");
          await page.until("/Up to date/.test(document.getElementById('lb-status').textContent)", 60000, "the re-read settles");
          await settled(4000);   // a second re-read right after the first is what this check is for
          const s1 = await stats();
          d.events = s1.events - s0.events;
          d.list_reads = s1.list_reads - s0.list_reads;
          d.list_frames = count(s1, "62:00") - count(s0, "62:00");
          d.card_frames = count(s1, "62:01") - count(s0, "62:01");
          must(d.events >= 1, "no change event reached the page");
          must(d.list_reads === 1, d.list_reads + " card list reads, not one");
        } finally {
          // the user's card: its name goes back whatever happened above, and the K2 is asked what it holds now
          if (renamed && old) {
            const back = await cmd(["cards", "rename", String(card), old]);
            const now = await cmd(["cards", "show", String(card)]);
            d.restored = back.rc === 0 && now.rc === 0 && now.result.card.name === old ? old : "FAILED: " + (back.error || now.error || JSON.stringify(now.result && now.result.card.name));
          } else if (renamed) d.restored = "(left as " + tmp + ": the card had no name)";
        }
        must(!d.restored || !d.restored.startsWith("FAILED"), "restoring the name: " + d.restored);
        await page.until(`document.getElementById('cards').textContent.indexOf(${JSON.stringify(old || d.tmp)}) >= 0`, 30000, "the old name back in the list");
      });
    }
    if (want.has("results")) {
      await check("results page: charger test", async (d) => {
        await page.eval("location.hash = '#test'");
        await page.until("document.getElementById('main').getAttribute('data-route') === 'test' && document.getElementById('c-chargertest').innerText.trim().length > 20", 30000, "the charger-test page");
        // a run held on the K2 is read row by row, up to 10 s; "No run yet" is the answer only once the card is shown
        await page.until("!!document.querySelector('#c-ctrun .k-rg, #c-chargertest .k-rg') || (!document.getElementById('c-chargertest').hidden && /No run yet/.test(document.getElementById('c-chargertest').innerText))",
          20000, "the result grid or No run yet").catch(() => {});   // the check below says what the card holds
        const t = (await page.eval("document.getElementById('c-chargertest').innerText")).replace(/\s+/g, " ");
        // one grid per run: the run view (#c-ctrun) draws it; the results card only for a run that view does not show
        d.state = await page.eval("document.querySelector('#c-ctrun .k-rg, #c-chargertest .k-rg') ? 'grid' : /No run yet/.test(document.getElementById('c-chargertest').innerText) ? 'no run' : 'neither'");
        d.text = t.slice(0, 240);
        must(d.state !== "neither", "no result grid and no \"No run yet\" state");
      });
      await check("results page: card report", async (d) => {
        must(card !== null, "no card to open");
        await page.eval("location.hash = '#cards'");
        await page.until(`!!document.querySelector('#cards [data-id="${card}"]')`, 30000, "the card in the list");
        await page.eval(`document.querySelector('#cards [data-id="${card}"]').click()`);
        await page.until("/Scan protocols/.test(document.getElementById('rd-card').textContent) && !!document.querySelector('#rd-card .k-rg, #rd-card [class*=k-rg]')", 30000, "the card's results section with its grid");
        await page.until("!!document.querySelector('#rd-card [data-lb-open=spec]') || /No PD Spec run/.test(document.getElementById('c-cards').textContent)", 30000, "the PD Spec part");
        d.card = card;
        if (await page.eval("!!document.querySelector('#rd-card [data-lb-open=spec]')")) {
          await page.eval("document.querySelector('#rd-card [data-lb-open=spec]').click()");
          await page.until("document.getElementById('lb-specfull') && document.getElementById('lb-specfull').open && document.getElementById('lb-specfull').innerText.trim().length > 100", 30000, "the PD Spec report open");
          d.pdspec = "report";
          d.text = (await page.eval("document.getElementById('lb-specfull').innerText")).replace(/\s+/g, " ").slice(0, 240);
          await page.eval("document.getElementById('lb-specfull').scrollIntoView()");
        } else {
          d.pdspec = "no PD Spec run";
        }
      });
    }
    if (want.has("settings")) {
      await check("settings", async (d) => {
        await page.eval("location.hash = '#settings'");
        await page.until("document.getElementById('main').getAttribute('data-route') === 'settings' && Array.prototype.some.call(document.querySelectorAll('#main [data-page].on'), function (p) { return p.innerText.trim().length > 20; })", 30000, "the Settings page");
        await sleep(1500);
        const all = (await page.eval("Array.prototype.map.call(document.querySelectorAll('#main [data-page].on'), function (p) { return p.innerText; }).join(' ')")).replace(/\s+/g, " ");
        d.text = all.slice(0, 240);
        d.not_on_fw = (all.match(/not on fw/g) || []).length;
        if (!o.fake) must(d.not_on_fw === 0, d.not_on_fw + " settings read \"not on fw\" (the K2 did not answer SETTINGS)");
      });
    }
    // the hardware sections, over the same page and link
    const q = {
      check, must, sleep, page: () => page,
      rebootAtEnd(kinds) { rebootFor = kinds; },
      async k(argv) {
        const r = await cmd(argv);
        must(r.rc === 0, argv.join(" ") + ": " + (r.error || "rc " + r.rc));
        return r.result;
      },
      async closePage() { const p = page; page = null; await p.close(); },
      async openPage(hash) {
        page = await launch({ width: o.width || 1280, height: o.height || 1400 });
        await page.goto(relay.url + "/?relay" + hash);
        await page.until('document.getElementById("status").textContent === "connected"', 30000, "connected");
      },
    };
    for (const name of hw.SECTIONS) if (want.has(name)) await hw[name](q);
  } finally {
    const end = { at: new Date().toISOString(), relay: relay.url, pass: false, checks };
    try { end.stats = await stats(); } catch (e) { end.stats_error = e.message; }
    if (page) { end.console_tail = page.console.slice(-20); await page.close(); }
    await relay.stop();
    onSig.forEach(([sig, f]) => process.removeListener(sig, f));
    end.relay_log = relay.log().slice(-2000);
    if (rebootFor) {   // not ours to reboot through someone else's relay: it still holds the K2
      const c = o.relay ? { name: "guard: empty rules back after a reboot", pass: false, error: "--relay holds the K2: reboot it to clear the " + rebootFor.join(" and ") + " rules" }
        : await clearByReboot(rebootFor, (argv) => k2Remote(o.k2, argv));
      checks.push(c);
      console.log((c.pass ? "PASS " : "FAIL ") + c.name + (c.error ? ": " + c.error : ""));
    }
    end.pass = checks.length > 0 && checks.every((c) => c.pass);
    writeFileSync(path.join(o.runs, "verdict.json"), JSON.stringify(end, null, 1) + "\n");
    console.log((end.pass ? "PASS" : "FAIL") + ": " + checks.filter((c) => c.pass).length + "/" + checks.length + " checks; " + path.join(o.runs, "verdict.json"));
    return end;
  }
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  const v = await run(args(process.argv.slice(2)));
  process.exit(v.pass ? 0 : 1);
}
