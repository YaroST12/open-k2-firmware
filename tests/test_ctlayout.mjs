// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The charger-test Results grid and step table lay out cleanly at a phone and a desktop width (tests/support/ctlayout.mjs):
// every ResultGrid line, cell and bracket label inside its row and clear of the next rule (no row wears the page's .k-sec
// box), step values on one line, the detail on its own line and never the word "none". Needs Chrome; skips without.
import { test } from "node:test";
import assert from "node:assert/strict";
import { findChrome, launch, startServer } from "./support/chrome.mjs";
import { deep, failing, layoutCheck, DEEP_NOTES } from "./support/ctlayout.mjs";

const skip = findChrome() ? false : "no chrome";
const g = (id) => "document.getElementById(" + JSON.stringify(id) + ")";

for (const [name, plan] of [["a Deep run with wrapping units", deep()], ["a run with fails and long skip reasons", failing()]]) {
  for (const c of [{ w: 390, h: 844, mobile: true }, { w: 1100, h: 900, mobile: false }]) {
    test(name + " at " + c.w + " px: grid rows hold their lines and labels, step cells one line, details clear", { skip }, async () => {
      const srv = await startServer(), page = await launch({ width: c.w, height: c.h, mobile: c.mobile });
      try {
        await page.goto(srv.url + "#test");
        await page.until("!" + g("c-ctrun") + ".hidden", 10000, "the run card");
        await page.eval("__fake.plan = " + JSON.stringify(plan));
        await page.eval(g("ctr-start") + ".click()"); await page.eval(g("ctr-go") + ".click()");
        await page.until("__fake.run && __fake.rowReads.length >= " + plan.length, 12000, "rows read");
        await page.eval("__fake.end('done')");
        await page.until("!" + g("ctr-summary") + ".hidden && !!document.querySelector('#ct-results details')", 12000, "done");
        await page.until("document.querySelectorAll('#ct-results tr').length > " + plan.length, 4000, "the full step table");
        await page.eval("document.querySelector('#ct-results details').open = true");
        assert.ok(await page.eval("document.querySelectorAll('.k-rg-row').length") > 0, "the grid is drawn");
        assert.equal(await page.eval("document.querySelectorAll('.k-rg-row.k-sec').length"), 0);
        assert.deepEqual(await page.eval("(" + layoutCheck.toString() + ")()"), []);
        // one family, one line (user 2026-12-08): at desktop width no unit wraps; on a phone a unit wraps only where it no longer fits
        const cont = await page.eval("document.querySelectorAll('#ctr-grid .k-rg-cont').length");
        if (!c.mobile) assert.equal(cont, 0, "a family wrapped at " + c.w + " px");
        const notes = await page.eval("Array.prototype.map.call(document.querySelectorAll('#ct-results tr.ct-why td'), function (t) { return t.textContent; })");
        if (plan.length > 40) for (const n of DEEP_NOTES) assert.ok(notes.includes(n), "detail line " + n + " in " + JSON.stringify(notes));
        assert.ok(!notes.some((n) => /(^|\W)none(\W|$)/.test(n)), JSON.stringify(notes));
        assert.deepEqual(page.errors, []);
      } finally { await page.close(); await srv.close(); }
    });
  }
}
