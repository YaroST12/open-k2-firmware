// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Charger-test Results grid and step table on the dashboard against the fake K2, at every layout width, with the layout
// check of each grid row (every line, cell and bracket label inside its row box, clear of the next rule) and each step
// table cell (one line). Usage: node tests/support/shoot_ctlayout.mjs [outdir]  (default runs/web-ct-layout/web)
import path from "node:path";
import { writeFileSync, mkdirSync } from "node:fs";
import { launch, startServer, sleep, root } from "./chrome.mjs";
import { deep, failing, layoutCheck } from "./ctlayout.mjs";

const out = path.resolve(globalThis.process.argv[2] || path.join(root, "runs/web-ct-layout/web"));
mkdirSync(out, { recursive: true });
const g = (id) => "document.getElementById(" + JSON.stringify(id) + ")";
const click = (page, id) => page.eval(g(id) + ".click()");
const widths = [{ name: "phone", width: 390, height: 844, mobile: true }, { name: "tablet", width: 700, height: 900, mobile: false },
                { name: "desktop", width: 1100, height: 900, mobile: false }, { name: "wide", width: 1600, height: 1000, mobile: false }];
const srv = await startServer();
const found = {};
try {
  for (const [pname, plan] of [["deep", deep()], ["fails", failing()]]) for (const c of widths) {
    const page = await launch({ width: c.width, height: c.height, mobile: c.mobile });
    try {
      await page.goto(srv.url + "#test");
      await page.until("!" + g("c-ctrun") + ".hidden", 10000, "the run card");
      await page.eval("__fake.plan = " + JSON.stringify(plan));
      await click(page, "ctr-start"); await click(page, "ctr-go");
      await page.until("__fake.run && __fake.rowReads.length >= " + plan.length, 12000, "rows read");
      await page.eval("__fake.end('done')");
      await page.until("!" + g("ctr-summary") + ".hidden", 12000, "done");
      await sleep(400);
      const tag = pname + "-" + c.name;
      await page.shot(path.join(out, tag + "-grid.png"), { selector: "#ctr-gridbox" });
      // the evidence table under the grid (Charger Test card): the done read fills it; open it
      await page.until("!!document.querySelector('#ct-results details')", 8000, "step table").catch(() => {});
      await page.eval("(function(){var d=document.querySelector('#ct-results details'); if (d) { d.open = true; d.scrollIntoView(); }})()");
      await sleep(300);
      found[tag] = await page.eval("(" + layoutCheck.toString() + ")()");
      if (await page.eval("!!document.querySelector('#ct-results details')")) await page.shot(path.join(out, tag + "-steps.png"), { selector: "#ct-results", minHeight: 2400 + await page.eval("document.getElementById('ct-results').scrollHeight") });
      else found[tag].push({ k: "no-step-table", t: await page.eval("location.hash") });
      if (page.errors.length) found[tag].push({ k: "page-errors", t: page.errors });
    } finally { await page.close(); }
  }
} finally { await srv.close(); }
writeFileSync(path.join(out, "findings.json"), JSON.stringify(found, null, 1));
console.log(JSON.stringify(found, null, 1));
