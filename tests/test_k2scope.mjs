// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// tools/web/k2scope.js, the web port of the Ripple scope's rules, against the firmware's answers (tests/fixtures/ripple_vectors.txt).
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { createRequire } from "node:module";
import { fileURLToPath } from "node:url";
import path from "node:path";

const root = path.join(path.dirname(fileURLToPath(import.meta.url)), "..");
const S = createRequire(import.meta.url)(path.join(root, "tools/web/k2scope.js"));

const cases = [];
for (const line of readFileSync(path.join(root, "tests/fixtures/ripple_vectors.txt"), "utf8").split("\n")) {
  const [key, ...v] = line.split(" ");
  if (key === "case") cases.push({ name: v[0], tb: +v[1], period: +v[2], vref: +v[3], w: +v[4], h: +v[5] });
  else if (key === "s") cases.at(-1).s = v.map(Number);
  else if (key && key !== "#") cases.at(-1)[key] = v.join(" ");
}

for (const c of cases) test("the firmware's answers: " + c.name, () => {
  const st = S.analyze(c.s, c.period, c.tb), m = S.meter();
  assert.equal([st.lo, st.hi, st.mean, st.win, st.start, st.trig, st.ms, st.freq].join(" "), c.shot);
  assert.ok(m.add(st, st.freq, c.vref, 0));
  assert.equal([S.fmtVpp(m.out), S.fmtVrms(m.out), S.fmtFreq(m.out)].join("|"), c.text);
  const peak = S.toMv(Math.max(st.hi * 16 - st.mean, st.mean - st.lo * 16), c.vref), div = S.autoDiv(0, peak);
  assert.equal([peak, div, S.autoTimebase(c.tb, st.freq)].join(" "), c.auto);
  assert.equal(S.project(c.s, st, S.scale(st.mean, div, c.vref, c.h), c.w).map((p) => p.join("-")).join(" "), c.cols);
});

test("the vectors hold every signal", () => assert.equal(cases.length, 8));

test("the meter joins captures: a burst seen by one look in four still sets the p-p, and digits change when the window closes", () => {
  const flat = new Array(512).fill(2056), wave = flat.map((v, i) => v + (i & 8 ? 60 : -60)), m = S.meter();
  const look = (s, ms) => { const st = S.analyze(s, 933, 0); return m.add(st, st.freq, 1489, ms); };
  assert.ok(look(flat, 0)); assert.ok(m.out.floor);
  for (let i = 1; i <= 11; i++) { assert.equal(look(i % 4 ? flat : wave, i * 43), false); assert.ok(m.out.floor); }
  assert.ok(look(flat, 43 * 13));
  assert.equal(S.fmtVpp(m.out), "PA1 97mVpp");
  assert.equal(m.hi - m.lo, 120);
});

test("a frequency from a slow capture counts only below 4.2 kHz, unless the fastest look saw one", () => {
  assert.equal(S.trustedFreq(7, 9000, 0), 0); assert.equal(S.trustedFreq(7, 1200, 0), 1200);
  assert.equal(S.trustedFreq(7, 9000, 100000), 100000); assert.equal(S.trustedFreq(0, 9000, 0), 9000);
});

test("k2.html embeds it (make web-sync)", () => {
  const html = readFileSync(path.join(root, "tools/web/k2.html"), "utf8");
  assert.equal(/<script id="k2scope">\n([\s\S]*?)<\/script>/.exec(html)[1], readFileSync(path.join(root, "tools/web/k2scope.js"), "utf8"));
});
