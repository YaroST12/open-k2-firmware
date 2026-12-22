// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// k2multi.html in headless Chrome: a server for the page and a navigator.hid stub with fake K2s (fakemulti.js) on a fake
// charger whose clock follows the page's. Used by tests/test_k2multi_page.mjs.
import { readFileSync } from "node:fs";
import http from "node:http";
import path from "node:path";
import { launch, root } from "./chrome.mjs";

// opts: k2s = [{port, plugged, ...FakeK2 options}], names, world = World options, speed = the page's and the world's clock run
// this many times as fast. window.__fake = {world, k2s, hid}.
export function stub(opts) {
  const fake = readFileSync(path.join(root, "tests/support/fakemulti.js"), "utf8");
  return fake + `
(function (o) {
  if (o.speed) { var real = performance.now.bind(performance); performance.now = function () { return real() * o.speed; }; }
  var F = window.FakeMulti, world = new F.World(o.world), k2s = o.k2s.map(function (x) { return new F.FakeK2(world, x); });
  var hid = F.fakeHid(k2s);
  window.__fake = { world: world, k2s: k2s, hid: hid };
  Object.defineProperty(Navigator.prototype, "hid", { get: function () { return hid; }, configurable: true });
  localStorage.setItem("k2multi.names", JSON.stringify(o.names || []));
  k2s.forEach(function (k2, i) { if (o.k2s[i].plugged) k2.plug(); });
  world.advance(2000);
  var last = performance.now();
  setInterval(function () { var now = performance.now(); world.advance(now - last); last = now; }, 10);
})(` + JSON.stringify(opts) + ");";
}

export async function openPage(opts, view) {
  const html = readFileSync(path.join(root, "tools/web/k2multi.html"));
  const srv = http.createServer((req, res) => {
    if (new URL(req.url, "http://x").pathname === "/") { res.writeHead(200, { "content-type": "text/html; charset=utf-8" }); res.end(html); }
    else { res.writeHead(404); res.end(); }
  });
  await new Promise((r) => srv.listen(0, "127.0.0.1", r));
  const close = () => new Promise((r) => { srv.closeAllConnections(); srv.close(r); });
  let page;
  try {
    page = await launch(view);
    await page.send("Page.addScriptToEvaluateOnNewDocument", { source: stub(opts) });
    await page.goto("http://127.0.0.1:" + srv.address().port + "/");
  } catch (e) { if (page) await page.close(); await close(); throw e; }
  return { page, close: async () => { await page.close(); await close(); } };
}

export const click = (page, slot, sel) => page.eval(`document.querySelector('[data-slot="${slot}"] ${sel}').click()`);
