// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Shots and the layout check of the results page (/r/) on a staged site: node tools/web/shoot_report.mjs <site dir> <out dir>.
// Serves the site, opens /r/#<golden link> at 1280 and 420 px, writes <out>/<name>-<w>.png and prints the layout findings as JSON.
import http from "node:http";
import { readFileSync, existsSync, statSync } from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { launch, sleep } from "../../tests/support/chrome.mjs";
import { MEASURE } from "../../tests/support/measure.mjs";

const here = path.dirname(fileURLToPath(import.meta.url));
const TYPES = { ".html": "text/html", ".js": "text/javascript", ".css": "text/css", ".json": "application/json", ".png": "image/png" };
export function serve(dir) {
  dir = path.resolve(dir);
  const server = http.createServer((req, res) => {
    let p = decodeURIComponent(new URL(req.url, "http://x").pathname);
    let f = path.join(dir, p);
    if (!f.startsWith(path.resolve(dir))) { res.writeHead(403); return res.end(); }
    if (existsSync(f) && statSync(f).isDirectory()) f = path.join(f, "index.html");
    if (!existsSync(f)) { res.writeHead(404); return res.end(); }
    res.writeHead(200, { "content-type": TYPES[path.extname(f)] || "application/octet-stream" });
    res.end(readFileSync(f));
  });
  return new Promise((ok) => server.listen(0, "127.0.0.1", () => ok({ url: "http://127.0.0.1:" + server.address().port, close: () => new Promise((r) => server.close(r)) })));
}
export function goldenLinks() {
  const rows = readFileSync(path.join(here, "../../tests/fixtures/qrlink.tsv"), "utf8").split("\n").filter((l) => l && l[0] !== "#").map((l) => l.split("\t"));
  const out = {};
  for (const r of rows) out[r[0]] = r[3];
  return out;
}
async function main() {
  const [site, outDir] = process.argv.slice(2);
  const srv = await serve(site), L = goldenLinks(), found = {};
  const pick = { "r-card": "fh22_full", "r-spec": "pdspec_v3", "r-spec7": "pdspec_v7", "r-cable": "emk_rows4", "r-offers": "pdcaps_epr", "r-boot": "boot", "r-card2": "ufcs_modes", "r-card-grid": "card_grid" };
  const grids = JSON.parse(readFileSync(path.join(here, "../../tests/fixtures/web_card_golden.json"), "utf8")).grids;
  L.card_grid = "#" + grids.find((g) => g.name === "realistic_112").link;   // a v2 card link that carries its steps: /r/ draws the grid
  for (const w of [1280, 420]) {
    const page = await launch({ width: w, height: 900 });
    await page.size(w, 900);
    for (const [name, key] of Object.entries(pick)) {
      const frag = L[key].slice(L[key].indexOf("#"));
      await page.goto(srv.url + "/r/" + frag);
      try { await page.until('(function(){var e=document.getElementById("r-report");return !!e&&!e.hidden&&e.innerHTML.length>0&&document.getElementById("r-text").value===' + JSON.stringify(frag.slice(1)) + '})()', 5000, name); }
      catch (e) { console.error(name, w, await page.eval('(document.getElementById("r-problem")||{}).textContent + " | " + document.body.innerText.slice(0, 300)')); throw e; }
      await sleep(300);
      found[name + "-" + w] = await page.eval(MEASURE);
      await page.shot(path.join(outDir, name + "-" + w + ".png"));
    }
    await page.until('document.querySelectorAll("[data-item]").length >= 3', 3000, "history list");
    found["r-history-" + w] = await page.eval(MEASURE);
    await page.shot(path.join(outDir, "r-history-" + w + ".png"), { selector: "#r-history" });
    await page.close();
  }
  await srv.close();
  console.log(JSON.stringify(found, null, 1));
}
if (process.argv[1] === fileURLToPath(import.meta.url)) main().catch((e) => { console.error(e); process.exit(1); });
