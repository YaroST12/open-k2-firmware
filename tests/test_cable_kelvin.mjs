// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The web's cable resistance (k2proto.js cableKelvin): the vectors of the firmware and the CLI, the ramp and the hold.
import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { createRequire } from "node:module";

const P = createRequire(import.meta.url)("../tools/web/k2proto.js");
const cases = {};
for (const line of readFileSync(new URL("./fixtures/cable_kelvin.txt", import.meta.url), "utf8").split("\n")) {
  if (!line || line[0] === "#") continue;
  const [name, ...rest] = line.split(/\s+/), v = rest.map(Number);
  cases[name] = { st: { vbus_mv: v[0], current_ma: v[1], dp_mv: v[2], dm_mv: v[3], cc1_mv: v[4], cc2_mv: v[5], pm_online: true, adc_valid: !!v[6], pd_valid: false },
                  want: v.slice(7) };
}

test("the shared vectors", () => {
  assert.ok(Object.keys(cases).length > 20);
  for (const [name, c] of Object.entries(cases)) {
    const m = {};
    for (let t = 0; t <= 1000; t += 250) P.cableKelvin(m, c.st, t);
    const v = m.value;
    assert.deepEqual(v ? [v.total, v.vbus || 0, v.gnd || 0] : [0, 0, 0], c.want, name);
  }
});

test("no value from the ramp, then held 8 s as the last one", () => {
  const full = cases.anker_240w_1m5.st, m = {};
  let lives = 0, t = 0;
  for (; t < 6000; t += 200) {
    P.cableKelvin(m, { ...full, current_ma: full.current_ma * Math.min(1, t / 2500) }, t);
    if (m.live) { lives++; assert.ok(Math.abs(m.value.total - 91) <= 1); }
  }
  assert.ok(lives > 10);
  P.cableKelvin(m, cases.idle_cable_in.st, t);
  assert.deepEqual([m.live, m.value.total], [false, 91]);
  P.cableKelvin(m, cases.idle_cable_in.st, t + 8000);
  assert.equal(m.value, null);
  assert.equal(P.cableKelvin({}, { ...full, pd_valid: true }, 0).win, null);
});
