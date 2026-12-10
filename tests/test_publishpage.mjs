// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The dashboard's Publish button (Charger library) in headless Chrome against a fake K2 whose CARDS / PD_SPEC answers are the
// bytes of tests/fixtures/charger_export_golden.json: the page reads the card through tools/web/chargerfile.js, downloads
// <slug>-card<no>.json (the entry tools/charger_export.py made from the same bytes) and opens the prefilled "Add charger" issue;
// a blocked pop-up leaves the issue link in the panel. Skips without Chrome.
import { test, before, after } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { createRequire } from "node:module";
import { findChrome, launch, startServer, fakePage } from "./support/chrome.mjs";

const require = createRequire(import.meta.url);
const here = path.dirname(fileURLToPath(import.meta.url));
const G = JSON.parse(readFileSync(path.join(here, "fixtures/charger_export_golden.json"), "utf8"));
const deepHex = readFileSync(path.join(here, "fixtures/deep_form31.hex"), "utf8").trim();
const skip = findChrome() ? false : "no chrome";
const CASE = G.export.find((c) => c.name === "auto own");   // card 3 with its own PD Spec run

// Wire answers for CARDS and PD_SPEC (the Python test's fake K2); every other command goes to the page's fakes. Records the download
// and the pop-up.
function wireFake(cards, specHex) {
  return `(function () {
  var P = K2Proto, CMD = P.CMD, cards = ${JSON.stringify(cards)}, spec = hx(${JSON.stringify(specHex)}), deep = hx(${JSON.stringify(deepHex)});
  function hx(h) { var o = []; for (var i = 0; i + 1 < h.length; i += 2) o.push(parseInt(h.substr(i, 2), 16)); return o; }
  function chunk(b, k) { return [0, k].concat(b.slice(48 * k, 48 * (k + 1))); }
  function answer(cmd, p) {
    if (cmd === CMD.PD_SPEC && p[0] === 4) return [p[3], p[4], 0, 0, 0];   // no run saved with any card
    if (cmd === CMD.PD_SPEC) { var at = p[1] | (p[2] << 8), part = spec.slice(at, at + 40); return [0, 0, spec.length & 255, spec.length >> 8, part.length].concat(part); }
    var op = p[0], no = p.length > 2 ? p[1] | (p[2] << 8) : 0;
    if (op === 0) { var nos = Object.keys(cards).map(Number).sort(function (a, b) { return a - b; }); return [0, nos.length, nos.length].concat([].concat.apply([], nos.map(function (n) { return [n & 255, n >> 8]; }))); }
    var c = cards[no];
    if (!c) return [2];
    if (op === 1) return chunk(hx(c.payload), p[3]);
    if (op === 6) return c.tag ? hx(c.tag) : [2];
    if (op === 9) return c.ident ? [0].concat(hx(c.ident)) : [2];
    if (op === 8) { var r = (c.prov || {})[p[3]]; return r ? [0].concat(hx(r)) : [2]; }
    var blob = op === 5 ? (c.steps ? hx(c.steps) : null) : op === 7 && c.deep ? deep : null;
    return blob ? chunk(blob, p[3]) : [2];
  }
  var call = P.Link.prototype.call;
  P.Link.prototype.call = function (cmd, payload, opts) {
    if (cmd !== CMD.CARDS && cmd !== CMD.PD_SPEC) return call.apply(this, arguments);
    if (F.cardsDelay) return new Promise(function (res) { setTimeout(function () { res({ cmd: cmd, status: 0, payload: Uint8Array.from(answer(cmd, Array.prototype.slice.call(payload || []))) }); }, F.cardsDelay); });
    return Promise.resolve({ cmd: cmd, status: 0, payload: Uint8Array.from(answer(cmd, Array.prototype.slice.call(payload || []))) });
  };
  // needActivation: the write is refused unless it starts inside the press (inClick), as Chrome's ~5 s user activation runs out
  var F = window.__pub = { downloads: [], opened: [], copied: [], block: false, clipFail: false, needActivation: false, inClick: false, cardsDelay: 0 };
  Object.defineProperty(navigator, "clipboard", { configurable: true, value: { writeText: function (t) {
    if (F.clipFail || (F.needActivation && !F.inClick)) return Promise.reject(new Error("denied"));
    F.copied.push(t); return Promise.resolve();
  } } });
  HTMLAnchorElement.prototype.click = function () {
    var a = this;
    if (!a.download) return;
    fetch(a.href).then(function (r) { return r.text(); }).then(function (t) { F.downloads.push({ name: a.download, text: t }); });
  };
  window.open = function (u) { F.opened.push(u); return F.block ? null : {}; };
  // the K2's change events (K2Remote.onChange): the HTTP fake has no push path, so they are stubbed; F.fire(bits) delivers one
  var seq = 0;
  P.K2Remote.prototype.onChange = function (fn) { F.onChange = fn; return Promise.resolve(true); };
  F.fire = function (bits) { if (F.onChange) F.onChange({ bits: bits, mask: 0, seq: ++seq, lost: false }); };
})();`;
}

let srv, page;
before(async () => {
  if (skip) return;
  const base = fakePage(), at = base.indexOf("</script>", base.indexOf("fakepages.js") >= 0 ? base.indexOf("__fake") : 0);
  const cards = Object.fromEntries(CASE.cards.map((n) => [n, G.wire.cards[n]]));
  const html = base.slice(0, at + 9) + "\n<script>" + wireFake(cards, CASE.spec) + "</script>\n" + base.slice(at + 9);
  srv = await startServer(html);
  page = await launch({ width: 1100, height: 900 });
  await page.goto(srv.url + "#cards");
});
after(async () => { if (page) await page.close(); if (srv) await srv.close(); });

const ev = (s) => page.eval(s);
async function pick(no, level = "deep", enabled = true, pdos = 1) {
  await ev("__fake.cards = [{ no: " + no + ", name: '', pass: 3, fail: 0, skip: 1, vid: 0x2B1D, pid: 0x1234, pdos: " + pdos + ", runs: 2, state: 'done'" +
           (level ? ", level: '" + level + "'" : "") + " }]");
  await ev("__pub.fire({ cards: true })");   // the page reads its card list on connect and then only on a cards change event
  await ev("location.hash = '#home'");
  await ev("location.hash = '#cards'");
  await page.until("!!document.querySelector('#cards [data-id=\"" + no + "\"]')", 5000, "the card row");
  await ev("document.querySelector('#cards [data-id=\"" + no + "\"]').click()");
  if (enabled) await page.until("!!document.querySelector('.k-act[data-act=cdpublish]') && !document.querySelector('.k-act[data-act=cdpublish]').disabled", 5000, "Publish enabled");
  else await page.until("!!document.querySelector('.k-act[data-act=cdpublish]')", 5000, "Publish");
}

// User 2026-12-09: no download by default; the file's text is copied (or rides in the link when it fits) and the form opens.
test("Publish copies the card's charger file and opens the prefilled issue, no download", { skip, timeout: 60000 }, async () => {
  await pick(3);
  await ev("document.querySelector('.k-act[data-act=cdpublish]').click()");
  await page.until("__pub.copied.length === 1 && __pub.opened.length === 1", 8000, "the copy and the issue");
  const pub = await ev("JSON.parse(JSON.stringify(__pub))");
  assert.equal(pub.downloads.length, 0, "no download");
  const m = /^```json\n([\s\S]*)\n```$/.exec(pub.copied[0]);
  assert.ok(m, "a fenced json block");
  const f = JSON.parse(m[1]), e = f.lists[0];
  assert.equal(f.format, 2);
  assert.equal(f.lists.length, 1);
  const want = structuredClone(CASE.entry);
  want.exported = e.exported;   // today's date in the browser
  assert.match(e.exported, /^\d{4}-\d{2}-\d{2}$/);
  assert.deepEqual(e, want, "the entry tools/charger_export.py made from the same bytes");
  const u = new URL(pub.opened[0]);
  assert.equal(u.origin + u.pathname, "https://github.com/YaroST12/open-k2-firmware/issues/new");
  assert.equal(u.searchParams.get("template"), "add-charger.yml");
  assert.match(u.searchParams.get("title"), /^Add charger: \S/);
  assert.equal(u.searchParams.get("cable_used"), null, "no cable typed: Cable used stays blank (issue #5)");
  const CF = require("../tools/web/chargerfile.js"), S = await import("../tools/charger_submission.mjs");
  // the link carries the K2's raw records; the bot's rebuild of them is the very file Publish copied
  const packed = !!u.searchParams.get("file");
  assert.equal(packed, true, "card 3's records fit the link");
  assert.ok(pub.opened[0].length <= CF.URL_MAX);
  assert.equal((await S.pastedFile(u.searchParams.get("file"))).toString(), m[1], "rebuilt == Publish's file");
  await page.until((packed ? "/opens with the charger file in it/" : "/too long for the link and is copied/") + ".test(document.getElementById('k-foot').textContent)", 4000, "the footer");
  assert.match(await ev("document.getElementById('cd-issue').getAttribute('href')"), /issues\/new\?template=add-charger\.yml&title=/);
});

test("Save file downloads the same charger file, no issue and no clipboard", { skip, timeout: 60000 }, async () => {
  await page.goto(srv.url + "?save=1#cards");
  await page.until("!!window.__pub", 5000, "the page");
  await pick(3);
  await ev("document.querySelector('.k-act[data-act=cdsave]').click()");
  await page.until("__pub.downloads.length === 1", 8000, "the download");
  const pub = await ev("JSON.parse(JSON.stringify(__pub))");
  assert.deepEqual([pub.opened.length, pub.copied.length], [0, 0], "no issue, no clipboard");
  const f = JSON.parse(pub.downloads[0].text), e = f.lists[0];
  assert.equal(f.format, 2);
  const want = structuredClone(CASE.entry);
  want.exported = e.exported;
  assert.deepEqual(e, want, "the entry Publish makes");
  assert.match(pub.downloads[0].name, /-card3\.json$/);
});

test("Publish asks this list's setup and stores it as the list's meta; a repaint keeps it", { skip, timeout: 60000 }, async () => {
  await page.goto(srv.url + "?setup=1#cards");
  await page.until("!!window.__pub", 5000, "the page");
  await pick(3);
  const put = (id, v) => ev("(function (e) { e.value = " + JSON.stringify(v) + "; e.dispatchEvent(new Event('input', { bubbles: true })); })(document.getElementById('" + id + "'))");
  await put("cd-port", "C2");
  await put("cd-other", "yes");
  await page.until("!!document.getElementById('cd-what')", 3000, "loaded asks which");
  await put("cd-what", "A1 phone");
  await put("cd-cable", "Anker 240W");
  await ev("location.hash = '#home'"); await ev("location.hash = '#cards'");   // a repaint
  await page.until("!!document.getElementById('cd-what') && document.getElementById('cd-what').value === 'A1 phone'", 4000, "kept");
  assert.equal(await ev("document.getElementById('cd-port').value"), "C2");
  await put("cd-notes", "fan on");
  await ev("document.querySelector('.k-act[data-act=cdpublish]').click()");
  await page.until("__pub.copied.length === 1 && __pub.opened.length === 1", 8000, "the copy and the issue");
  const f = JSON.parse(/^```json\n([\s\S]*)\n```$/.exec(await ev("__pub.copied[0]"))[1]);
  assert.deepEqual(f.lists[0].meta, { port: "C2", other_ports: true, other_ports_what: "A1 phone", cable_used: "Anker 240W", notes: "fan on" });
  // the same values prefill the form by field id, the dropdown as its option text (user 2026-12-09)
  const u = new URL(await ev("__pub.opened[0]"));
  assert.deepEqual(["port", "other_ports", "other_ports_what", "cable_used", "notes"].map((k) => u.searchParams.get(k)), ["C2", null, "A1 phone", "Anker 240W", "fan on"], "the dropdown is not prefilled (GitHub: text fields only)");
  for (const k of ["brand", "model", "model_no", "ports", "version", "link"]) assert.equal(u.searchParams.get(k), null, k);
});

// User 2026-12-08: the charger database takes Deep runs only. A Light or Medium card: Publish off with the reason in view; forced, it
// refuses and saves nothing.
test("a Light or Medium run, a charger with no USB PD: Publish disabled with the reason, refused if forced", { skip, timeout: 60000 }, async () => {
  for (const [no, level, word, pdos] of [[15, "light", "a light", 1], [3, null, "a medium", 1], [17, "deep", null, 0]]) {
    await page.goto(srv.url + "?lvl=" + no + "#cards");
    await page.until("!!window.__pub", 5000, "the page");
    await pick(no, level, false, pdos);
    const why = "Card " + no + (word ? " is " + word + " run: the charger database takes Deep runs only (run a Deep test" : " has no USB PD: the charger database takes PD chargers only for now");
    const btn = "document.querySelector('.k-act[data-act=cdpublish]')";
    assert.equal(await ev(btn + ".disabled"), true, "Publish disabled");
    assert.ok((await ev(btn + ".title")).includes(why), "the reason on the button");
    const said = word ? "This is " + word.replace(/ (\w)/, (m, c) => " " + c.toUpperCase()) + " run. The charger database takes Deep runs only" : "This charger has no USB PD. The charger database takes PD chargers only for now.";
    assert.ok((await ev("document.getElementById('lb-head').textContent")).includes(said), "the reason in view");
    if (no === 3) continue;   // card 3 is a Deep run on the wire: forcing it would publish; card 15 is Light on the wire too
    if (process.env.K2_PUB_SHOT) await page.shot(process.env.K2_PUB_SHOT.replace(/\.png$/, "-card" + no + ".png"));
    await ev("(function (b) { b.disabled = false; b.click(); })(" + btn + ")");   // forced: the card on the wire is refused too
    await page.until((word ? "/Deep runs only/" : "/PD chargers only/") + ".test(document.getElementById('k-foot').textContent)", 8000, "the refusal in the footer");
    const pub = await ev("JSON.parse(JSON.stringify(__pub))");
    assert.deepEqual([pub.downloads.length, pub.opened.length], [0, 0], "nothing saved, no issue");
  }
});

test("a blocked pop-up leaves the issue link in the panel", { skip, timeout: 60000 }, async () => {
  await page.goto(srv.url + "?fresh=1#cards");   // a fresh page (a hash change alone keeps it): the link must come from this press
  await page.until("!!window.__pub", 5000, "the page");
  assert.equal(await ev("!!document.getElementById('cd-issue')"), false);
  await ev("__pub.block = true");
  await pick(3);
  await ev("document.querySelector('.k-act[data-act=cdpublish]').click()");
  await page.until("__pub.copied.length === 1", 8000, "the copy");
  await page.until("!!document.getElementById('cd-issue')", 4000, "the link");
  const a = await ev("(function (a) { return { href: a.href, target: a.target, rel: a.rel, text: a.textContent }; })(document.getElementById('cd-issue'))");
  assert.equal(a.target, "_blank");
  assert.match(a.rel, /noopener/);
  assert.match(a.href, /issues\/new\?template=add-charger\.yml/);
  if (process.env.K2_PUB_SHOT) await page.shot(process.env.K2_PUB_SHOT);
});

// Issue #4 (2026-12-09): the Charger test page offered only Download JSON (the run file) and that went into the form. Publish there
// publishes the run's card (the view's card_no) through the library's own Publish; no card in hand says so instead.
test("the Charger test page publishes the run's card, or says why not", { skip, timeout: 60000 }, async () => {
  await page.goto(srv.url + "?ct=1#test");
  await page.until("!!window.__pub && !document.getElementById('c-chargertest').hidden", 10000, "Publish on the test page");
  assert.equal(await ev("document.getElementById('ct-json').closest('details') !== null && document.getElementById('ct-json').textContent"), "Save run log (debug)", "the run log sits in Debug");
  if (process.env.K2_PUB_SHOT) await page.shot(process.env.K2_PUB_SHOT.replace(/\.png$/, "-ctpage.png"));
  await ev("__fake.cardNo = 0; document.getElementById('ct-publish').click()");
  await page.until("/saved no card/.test(document.getElementById('m-ct').textContent)", 5000, "no card: said");
  await ev("__fake.cards = [{ no: 15, name: '', pass: 3, fail: 0, skip: 1, vid: 0x2B1D, pid: 0x1234, pdos: 1, runs: 1, state: 'done', level: 'light' }]; __fake.cardNo = 15");
  await ev("__pub.fire({ cards: true, run: true })");   // the K2 saved the run's card: it says so with a change event
  await ev("document.getElementById('ct-publish').click()");
  await page.until("/Deep runs only/.test(document.getElementById('m-ct').textContent)", 5000, "a Light run: refused with the reason");
  assert.equal(await ev("location.hash"), "#test", "stays on the page");
  await ev("__fake.cards = [{ no: 3, name: '', pass: 3, fail: 0, skip: 1, vid: 0x2B1D, pid: 0x1234, pdos: 1, runs: 2, state: 'done', level: 'deep' }]; __fake.cardNo = 3");
  await ev("__pub.fire({ cards: true, run: true })");   // the K2 saved the run's card: it says so with a change event
  await ev("document.getElementById('ct-publish').click()");
  await page.until("__pub.copied.length === 1 && __pub.opened.length === 1", 8000, "the copy and the issue");
  assert.equal(await ev("__pub.downloads.length"), 0);
  assert.equal(await ev("location.hash"), "#cards");
  await page.until("!!document.getElementById('cd-issue')", 4000, "the library's OPEN ISSUE / COPY FILE panel");
  assert.equal(await ev("document.querySelector('#cards .k-sel, #cards [aria-selected=true]') ? document.querySelector('#cards .k-sel, #cards [aria-selected=true]').getAttribute('data-id') : null"), "3");
});

test("the clipboard refuses: with the records in the link nothing is saved; without them the .json is saved and said", { skip, timeout: 60000 }, async () => {
  await page.goto(srv.url + "?clip=1#cards");
  await page.until("!!window.__pub", 5000, "the page");
  await ev("__pub.clipFail = true");
  await pick(3);
  await ev("document.querySelector('.k-act[data-act=cdpublish]').click()");
  await page.until("__pub.opened.length === 1", 8000, "the issue");
  await page.until("/opens with the charger file in it/.test(document.getElementById('k-foot').textContent)", 4000, "said");
  assert.equal(await ev("__pub.downloads.length"), 0, "the link holds the records: no download");
  // no CompressionStream (no records in the link): the clipboard refuses, so the .json is saved and said
  await page.goto(srv.url + "?clip=2#cards");
  await page.until("!!window.__pub", 5000, "the page");
  await ev("__pub.clipFail = true; window.CompressionStream = undefined");
  await pick(3);
  await ev("document.querySelector('.k-act[data-act=cdpublish]').click()");
  await page.until("__pub.downloads.length === 1 && __pub.opened.length === 1", 8000, "the download and the issue");
  assert.match(await ev("__pub.downloads[0].name"), /^[a-z0-9-]+-card3\.json$/);
  assert.equal(new URL(await ev("__pub.opened[0]")).searchParams.get("file"), null);
  await page.until("/Copy blocked by the browser. The page saved [a-z0-9-]+-card3\\.json. Drop it on the form\\./.test(document.getElementById('cards').textContent + document.getElementById('k-foot').textContent)", 4000, "said");
});

test("the Charger test page's Publish with the K2 disconnected says so", { skip, timeout: 60000 }, async () => {
  await page.goto(srv.url + "?disc=1#test");
  await page.until("!!window.__pub && !document.getElementById('c-chargertest').hidden", 10000, "the test page");
  await ev("document.getElementById('connect').click()");
  await page.until("/connect/i.test(document.getElementById('connect').textContent) && !/disconnect/i.test(document.getElementById('connect').textContent)", 5000, "disconnected");
  await page.until("!document.getElementById('ct-publish').disabled && !document.getElementById('ct-publish').hidden", 4000, "Publish still there");
  await ev("document.getElementById('ct-publish').click()");
  await page.until("/Not connected. Connect the K2/.test(document.getElementById('m-ct').textContent)", 4000, "said");
  await ev("localStorage.removeItem('k2.disconnected')");   // Disconnect sticks across reloads: the next tests start connected
});

// What Publish hands over is what the bot accepts: the copied file (or the packed link) and the prefilled fields, typed or not.
test("end to end: the copied file and the prefilled form pass the bot's checks, with and without a typed setup", { skip, timeout: 60000 }, async () => {
  const S = await import("../tools/charger_submission.mjs");
  const { mkdtempSync } = await import("node:fs"), os = await import("node:os");
  const root = mkdtempSync(path.join(os.tmpdir(), "k2pub-"));
  for (const typed of [true, false]) {
    await page.goto(srv.url + "?e2e=" + typed + "#cards");
    await page.until("!!window.__pub", 5000, "the page");
    await pick(3);
    const put = (id, v) => ev("(function (e) { e.value = " + JSON.stringify(v) + "; e.dispatchEvent(new Event('input', { bubbles: true })); })(document.getElementById('" + id + "'))");
    if (typed) { await put("cd-port", "C1"); await put("cd-other", "no"); await put("cd-cable", "Baseus 240W"); }
    await ev("document.querySelector('.k-act[data-act=cdpublish]').click()");
    await page.until("__pub.copied.length === 1 && __pub.opened.length === 1", 8000, "the copy and the issue");
    const u = new URL(await ev("__pub.opened[0]")), q = (k) => u.searchParams.get(k) || "";
    // the user fills what the form requires and the dashboard could not know; required setup fields when nothing was typed
    const v = { file: q("file") || await ev("__pub.copied[0]"), brand: "Baseus", model: "FH22", ports: "1C", port: q("port") || "C1",
                other_ports: q("other_ports") || "No", other_ports_what: q("other_ports_what"), cable_used: q("cable_used"), notes: q("notes") };
    const body = S.FORM.map(([id, label]) => "### " + label + "\n\n" + (v[id] || "_No response_")).join("\n\n");
    const form = S.parseForm(body), buf = await S.pastedFile(form.fields.file);
    const c = S.check(buf, root, S.formFacts(form));
    assert.equal(c.ok, true, (typed ? "typed: " : "nothing typed: ") + JSON.stringify(c.errors));
    assert.equal(c.sub.lists[0].meta.port, "C1");
    if (typed) assert.equal(c.sub.lists[0].meta.cable_used, "Baseus 240W");
  }
});

// User 2026-12-09: Chrome's user activation lasts ~5 s; the card is read ahead when shown, so the press copies inside its own activation.
const press = (sel) => ev("(function () { __pub.inClick = true; try { " + sel + ".click(); } finally { __pub.inClick = false; } })()");
test("Library: the selected card is read ahead, the press copies inside its activation; a slow unread card falls back visibly", { skip, timeout: 60000 }, async () => {
  await page.goto(srv.url + "?prep=1#cards");
  await page.until("!!window.__pub", 5000, "the page");
  await ev("__pub.needActivation = true");
  await pick(3);
  await new Promise((r) => setTimeout(r, 1500));   // the read ahead (the fake answers at once)
  await press("document.querySelector('.k-act[data-act=cdpublish]')");
  await page.until("__pub.opened.length === 1", 8000, "the issue");
  assert.equal(await ev("__pub.copied.length"), 1, "copied inside the press");
  // not read ahead and slow (every answer late): the copy misses the activation; the link still carries the records and says so
  await page.goto(srv.url + "?prep=2#cards");
  await page.until("!!window.__pub", 5000, "the page");
  await ev("__pub.needActivation = true; __pub.cardsDelay = 60");   // the read ahead still running at the press
  await pick(3);
  await press("document.querySelector('.k-act[data-act=cdpublish]')");
  await page.until("__pub.opened.length === 1", 20000, "the issue");
  assert.equal(await ev("__pub.copied.length"), 0);
  assert.match(await ev("document.getElementById('k-foot').textContent + document.getElementById('lb-head').textContent"), /opens with the charger file in it|COPY FILE|saved/);
});

test("Results: a finished run's card is read ahead; Publish copies inside the press", { skip, timeout: 60000 }, async () => {
  await page.goto(srv.url + "?ctprep=1#test");
  await page.until("!!window.__pub && !document.getElementById('c-chargertest').hidden", 10000, "the test page");
  await ev("__pub.needActivation = true; __fake.cards = [{ no: 3, name: '', pass: 3, fail: 0, skip: 1, vid: 0x2B1D, pid: 0x1234, pdos: 1, runs: 2, state: 'done', level: 'deep' }]; __fake.cardNo = 3;" +
           "__fake.run = { id: 50, rev: 3, state: 'done', reason: 'none', final: [], progress: 0 }");
  await ev("__pub.fire({ cards: true, run: true })");   // the K2 saved the run's card: it says so with a change event
  await ev("document.getElementById('ct-refresh').click()");
  await page.until("/done/.test(document.getElementById('ct-state').textContent)", 5000, "the finished run shown");
  await new Promise((r) => setTimeout(r, 1500));   // the view read and the card read ahead
  await press("document.getElementById('ct-publish')");
  await page.until("__pub.opened.length === 1", 8000, "the issue");
  assert.equal(await ev("__pub.copied.length"), 1, "copied inside the press");
  assert.equal(await ev("location.hash"), "#cards");
});
