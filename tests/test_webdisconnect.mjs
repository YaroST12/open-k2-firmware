// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Disconnect sticks (tools/web/k2.html): after the user presses Disconnect the page forgets the K2 (HIDDevice.forget) and opens no
// link on a connect event or a reload until Connect is pressed; an unplug alone changes nothing. navigator.hid is a stub installed
// before the page's scripts (a K2 that answers PING and GET_STATE), the page is served without /api/ping. Skips without Chrome.
import { test, before, after } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import http from "node:http";
import path from "node:path";
import { findChrome, launch, root, sleep } from "./support/chrome.mjs";

const skip = findChrome() ? false : "no chrome";

// The stub: one K2, granted unless sessionStorage.__grant is "0" (forget() sets it); __hid counts opens, forgets, chooser calls.
const HID_STUB = `(function () {
  var W = window.__hid = { opens: 0, forgets: 0, requests: 0, listeners: {} };
  function answer(d, f) {
    var r = new Uint8Array(64); r[0] = 0xA6; r[1] = 0x4B; r[2] = f[2]; r[3] = f[3];
    if (f[2] === 1 && !f[4]) { var p = [1, 0x40, 0xE2, 1, 0]; for (var i = 0; i < 24; i++) p.push(0); "1.0.0-stub".split("").forEach(function (c) { p.push(c.charCodeAt(0)); }); r[5] = p.length; r.set(p, 6); }
    else if (f[2] === 3 && !f[4]) { r[5] = 24; r[14] = 0x94; r[15] = 0x13; }   // 5.012 V
    else r[4] = 1;                                                               // UNKNOWN_CMD
    if (d.opened && d.oninputreport) d.oninputreport({ data: new DataView(r.buffer) });
  }
  var d = W.device = { vendorId: 0x0716, productId: 0x5060, productName: "Open-K2 Logger", opened: false, oninputreport: null,
    open: function () { d.opened = true; W.opens++; return Promise.resolve(); },
    close: function () { d.opened = false; return Promise.resolve(); },
    forget: function () { d.opened = false; W.forgets++; sessionStorage.__grant = "0"; return Promise.resolve(); },
    sendReport: function (id, f) { var c = new Uint8Array(f); setTimeout(function () { answer(d, c); }, 2); return Promise.resolve(); } };
  W.fire = function (type) { (W.listeners[type] || []).forEach(function (fn) { fn({ device: d }); }); };
  var hid = {
    getDevices: function () { return Promise.resolve(sessionStorage.__grant === "0" ? [] : [d]); },
    requestDevice: function () { W.requests++; sessionStorage.__grant = "1"; return Promise.resolve([d]); },
    addEventListener: function (t, fn) { (W.listeners[t] = W.listeners[t] || []).push(fn); }
  };
  Object.defineProperty(Navigator.prototype, "hid", { get: function () { return hid; }, configurable: true });
})();`;

let srv, url;
before(async () => {
  if (skip) return;
  const html = readFileSync(path.join(root, "tools/web/k2.html"));
  srv = http.createServer((req, res) => {
    if (new URL(req.url, "http://x").pathname === "/") { res.writeHead(200, { "content-type": "text/html" }); res.end(html); }
    else { res.writeHead(404); res.end(); }   // no /api/ping: the page is not on a K2's own server
  });
  await new Promise((r) => srv.listen(0, "127.0.0.1", r));
  url = "http://127.0.0.1:" + srv.address().port + "/";
});
after(async () => { if (srv) await new Promise((r) => srv.close(r)); });

const st = (page) => page.eval(`({ status: document.getElementById("status").textContent, button: document.getElementById("connect").textContent,
  banner: document.getElementById("banner").textContent, held: localStorage.getItem("k2.disconnected"), opens: __hid.opens, forgets: __hid.forgets, requests: __hid.requests })`);

test("Disconnect sticks: forget, no reopen on a connect event or a reload, Connect clears it; an unplug does not set it", { skip, timeout: 120000 }, async () => {
  const page = await launch({ width: 1200, height: 900 });
  try {
    await page.send("Page.addScriptToEvaluateOnNewDocument", { source: HID_STUB });
    await page.goto(url + "#home");
    await page.until('document.getElementById("status").textContent === "connected"', 20000, "the granted K2 opens by itself");
    assert.equal((await st(page)).opens, 1);

    await page.eval('document.getElementById("connect").click()');
    await page.until('__hid.forgets === 1', 5000, "forget()");
    let s = await st(page);
    assert.equal(s.held, "1", "the choice is saved");
    assert.equal(s.status, "disconnected");
    assert.equal(s.button, "Connect");
    assert.equal(s.banner, "Disconnected. Press Connect to use the K2.");

    await page.eval('sessionStorage.__grant = "1"; __hid.fire("connect")');   // a browser that kept the grant: plug-in event
    await sleep(800);
    s = await st(page);
    assert.equal(s.opens, 1, "a connect event opens nothing");
    assert.equal(s.button, "Connect");

    await page.goto(url + "?reload=1#home");   // a new document (a bare hash change is not a reload) with the K2 still granted
    await sleep(1500);
    s = await st(page);
    assert.equal(s.opens, 0, "a reload opens nothing");
    assert.equal(s.status, "disconnected");
    assert.equal(s.banner, "Disconnected. Press Connect to use the K2.");

    await page.eval('document.getElementById("connect").click()');
    await page.until('document.getElementById("status").textContent === "connected"', 20000, "Connect opens the K2");
    s = await st(page);
    assert.equal(s.requests, 1, "through the chooser");
    assert.equal(s.held, null, "Connect clears the choice");
    assert.notEqual(s.banner, "Disconnected. Press Connect to use the K2.", "the note goes");

    await page.eval('__hid.device.opened = false; __hid.fire("disconnect")');   // an unplug
    await page.until('document.getElementById("status").textContent === "unplugged"', 5000, "unplugged");
    assert.equal((await st(page)).held, null, "an unplug is not a Disconnect");
    await page.eval('__hid.fire("connect")');
    await page.until('document.getElementById("status").textContent === "connected"', 20000, "a replug reopens");
    assert.equal((await st(page)).forgets, 0, "nothing forgotten since the reload");
  } finally { await page.close(); }
});
