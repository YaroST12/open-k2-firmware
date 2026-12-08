// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Charger-test Results grid and step table on the dashboard against the fake K2, at every layout width, with the layout
// check of each grid row (every line, cell and bracket label inside its row box, clear of the next rule) and each step
// table cell (one line). Usage: node tests/support/shoot_ctlayout.mjs [outdir]  (default runs/web-ct-layout/web)
import path from "node:path";
import { writeFileSync, mkdirSync, readFileSync } from "node:fs";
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
      const tag = pname + "-" + c.name;
      await page.eval("__fake.advance(" + Math.floor(plan.length * 0.6) + ")"); await sleep(2600);   // Running: the grid mid-run
      found[tag + "-running"] = await page.eval("(" + layoutCheck.toString() + ")()");
      await page.shot(path.join(out, tag + "-running.png"), { selector: "#ctr-gridbox" });
      await page.eval("__fake.end('done')");
      await page.until("!" + g("ctr-summary") + ".hidden", 12000, "done");
      await page.until("document.querySelectorAll('#ct-results tr').length > " + plan.length, 4000, "the full step table").catch(() => {});
      await sleep(400);
      await page.shot(path.join(out, tag + "-grid.png"), { selector: "#ctr-gridbox" });
      // the evidence table under the grid (Charger Test card): the done read fills it; open it
      await page.until("!!document.querySelector('#ct-results details')", 8000, "step table").catch(() => {});
      await page.eval("(function(){var d=document.querySelector('#ct-results details'); if (d) { d.open = true; d.scrollIntoView(); }})()");
      await sleep(300);
      found[tag] = await page.eval("(" + layoutCheck.toString() + ")()");
      if (await page.eval("!!document.querySelector('#ct-results details')")) await page.shot(path.join(out, tag + "-steps.png"), { selector: "#ct-results", minHeight: 2400 + await page.eval("document.getElementById('ct-results').scrollHeight") });
      else found[tag].push({ k: "no-step-table", t: await page.eval("location.hash") });
      if (c.mobile) {   // the phone sees the step table's first columns: the rest after a sideways scroll
        await page.eval("document.querySelector('#ct-results .test-scroll').scrollLeft = 10000"); await sleep(150);
        await page.shot(path.join(out, tag + "-steps-scrolled.png"), { selector: "#ct-results", minHeight: 2400 + await page.eval("document.getElementById('ct-results').scrollHeight") });
      }
      // a cancelled run: the grid with its stopped and pending cells
      await page.eval("location.hash = '#test'"); await sleep(200);
      await click(page, "ctr-again"); await sleep(200);
      await click(page, "ctr-start"); await click(page, "ctr-go");
      await page.until("__fake.run && __fake.rowReads.length >= " + plan.length * 2, 12000, "rows read again").catch(() => {});
      await page.eval("__fake.advance(" + Math.floor(plan.length / 3) + ")"); await sleep(2600);
      await click(page, "ctr-cancel");
      await page.until(g("ctr-summary") + ".textContent.indexOf('stopped') >= 0", 12000, "stopped").catch(() => {});
      await sleep(300);
      found[tag + "-cancelled"] = await page.eval("(" + layoutCheck.toString() + ")()");
      await page.shot(path.join(out, tag + "-cancelled.png"), { selector: "#ctr-gridbox" });
      if (page.errors.length) found[tag].push({ k: "page-errors", t: page.errors });
    } finally { await page.close(); }
  }
  // the dashboard's card report (History: a pasted card link that carries its steps draws the grid)
  const grids = JSON.parse(readFileSync(path.join(root, "tests/fixtures/web_card_golden.json"), "utf8")).grids;
  const link = "https://x/r/#" + grids.find((q) => q.name === "realistic_112").link;
  for (const c of widths) {
    const page = await launch({ width: c.width, height: c.height, mobile: c.mobile });
    try {
      await page.goto(srv.url + "#history"); await sleep(800);
      await page.eval("document.getElementById('rd-paste').value = " + JSON.stringify(link) + "; document.querySelector('[data-act=rd-show]').click()");
      await page.until("!!document.querySelector('.k-rg')", 6000, "the card grid");
      await sleep(300);
      found["card-" + c.name] = await page.eval("(" + layoutCheck.toString() + ")()");
      await page.shot(path.join(out, "card-" + c.name + "-grid.png"), { selector: ".k-rg" });
    } finally { await page.close(); }
  }
} finally { await srv.close(); }
writeFileSync(path.join(out, "findings.json"), JSON.stringify(found, null, 1));
console.log(JSON.stringify(found, null, 1));
