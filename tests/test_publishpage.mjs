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
import { findChrome, launch, startServer, fakePage } from "./support/chrome.mjs";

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
    return Promise.resolve({ cmd: cmd, status: 0, payload: Uint8Array.from(answer(cmd, Array.prototype.slice.call(payload || []))) });
  };
  var F = window.__pub = { downloads: [], opened: [], block: false };
  HTMLAnchorElement.prototype.click = function () {
    var a = this;
    if (!a.download) return;
    fetch(a.href).then(function (r) { return r.text(); }).then(function (t) { F.downloads.push({ name: a.download, text: t }); });
  };
  window.open = function (u) { F.opened.push(u); return F.block ? null : {}; };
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
  await ev("location.hash = '#home'");
  await ev("location.hash = '#cards'");
  await page.until("!!document.querySelector('#cards [data-id=\"" + no + "\"]')", 5000, "the card row");
  await ev("document.querySelector('#cards [data-id=\"" + no + "\"]').click()");
  if (enabled) await page.until("!!document.querySelector('.k-act[data-act=cdpublish]') && !document.querySelector('.k-act[data-act=cdpublish]').disabled", 5000, "Publish enabled");
  else await page.until("!!document.querySelector('.k-act[data-act=cdpublish]')", 5000, "Publish");
}

test("Publish downloads the card's charger file and opens the prefilled issue", { skip, timeout: 60000 }, async () => {
  await pick(3);
  await ev("document.querySelector('.k-act[data-act=cdpublish]').click()");
  await page.until("__pub.downloads.length === 1 && __pub.opened.length === 1", 8000, "the download and the issue");
  const pub = await ev("JSON.parse(JSON.stringify(__pub))");
  const d = pub.downloads[0], f = JSON.parse(d.text), e = f.lists[0];
  assert.match(d.name, /^[a-z0-9-]+-card3\.json$/);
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
  await page.until("/with its PD Spec run/.test(document.getElementById('k-foot').textContent)", 4000, "the footer");
  assert.equal(await ev("document.getElementById('cd-issue').getAttribute('href')"), pub.opened[0]);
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
  await ev("document.querySelector('.k-act[data-act=cdpublish]').click()");
  await page.until("__pub.downloads.length === 1", 8000, "the download");
  const f = JSON.parse(await ev("__pub.downloads[0].text"));
  assert.deepEqual(f.lists[0].meta, { port: "C2", other_ports: true, other_ports_what: "A1 phone", cable_used: "Anker 240W" });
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
    assert.ok((await ev("document.getElementById('cards').textContent")).includes(why), "the reason in view");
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
  await page.until("__pub.downloads.length === 1", 8000, "the download");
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
  await page.until("!!window.__pub && !document.getElementById('ct-publish').disabled && !document.getElementById('c-chargertest').hidden", 10000, "Publish on the test page");
  if (process.env.K2_PUB_SHOT) await page.shot(process.env.K2_PUB_SHOT.replace(/\.png$/, "-ctpage.png"));
  await ev("__fake.cardNo = 0; document.getElementById('ct-publish').click()");
  await page.until("/saved no card/.test(document.getElementById('m-ct').textContent)", 5000, "no card: said");
  await ev("__fake.cards = [{ no: 15, name: '', pass: 3, fail: 0, skip: 1, vid: 0x2B1D, pid: 0x1234, pdos: 1, runs: 1, state: 'done', level: 'light' }]; __fake.cardNo = 15");
  await ev("document.getElementById('ct-publish').click()");
  await page.until("/Deep runs only/.test(document.getElementById('m-ct').textContent)", 5000, "a Light run: refused with the reason");
  assert.equal(await ev("location.hash"), "#test", "stays on the page");
  await ev("__fake.cards = [{ no: 3, name: '', pass: 3, fail: 0, skip: 1, vid: 0x2B1D, pid: 0x1234, pdos: 1, runs: 2, state: 'done', level: 'deep' }]; __fake.cardNo = 3");
  await ev("document.getElementById('ct-publish').click()");
  await page.until("__pub.downloads.length === 1 && __pub.opened.length === 1", 8000, "the download and the issue");
  assert.match(await ev("__pub.downloads[0].name"), /-card3\.json$/);
  assert.equal(await ev("location.hash"), "#cards");
  await page.until("!!document.getElementById('cd-issue')", 4000, "the library's OPEN ISSUE / COPY FILE panel");
  assert.equal(await ev("document.querySelector('#cards .k-sel, #cards [aria-selected=true]') ? document.querySelector('#cards .k-sel, #cards [aria-selected=true]').getAttribute('data-id') : null"), "3");
});
