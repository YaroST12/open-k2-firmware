// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The page's power guard codec (tools/web/k2proto.js) against its reference, tools/k2_guard.py: the same status bytes decode
// to the same fields and words, and the same settings go on the wire as the same bytes. Needs python3.
import { test } from "node:test";
import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import { createRequire } from "node:module";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const P = createRequire(import.meta.url)("../tools/web/k2proto.js");

function python(code, input) {
  const r = spawnSync("python3", ["-c", "import json, struct, sys\nsys.path[:0] = ['tools', 'tests']\nimport k2_guard as g\n" + code],
    { cwd: path.join(here, ".."), input: JSON.stringify(input), encoding: "utf8" });
  assert.equal(r.status, 0, r.stderr);
  return JSON.parse(r.stdout);
}
// A fixed sequence, so a failure reproduces.
let seed = 12345;
const rnd = (n) => (seed = (Math.imul(seed, 1103515245) + 12345) >>> 0, (seed >>> 8) % n);
function block(which) {
  const b = new Uint8Array({ fuse: 40, limit: 52, supply: 56 }[which]);
  for (let i = 0; i < b.length; i++) b[i] = rnd(256);
  for (const i of [1, 3, 4, 12, 13, 14, 16, 17]) b[i] = rnd(3);   // names inside their tables now and then
  return b;
}

for (const which of ["fuse", "limit", "supply"]) {
  test(which + " status blocks decode like tools/k2_guard.py", () => {
    const blocks = [new Uint8Array(block(which).length), ...Array.from({ length: 40 }, () => block(which))];
    const want = python("print(json.dumps([g.DECODE['" + which + "'](bytes(b)) for b in json.load(sys.stdin)]))", blocks.map((b) => [...b]));
    const dec = { fuse: P.decodeGuardFuse, limit: P.decodeGuardLimit, supply: P.decodeGuardSupply }[which];
    blocks.forEach((b, i) => {
      const w = want[i];
      delete w.over_temperature;   // a sentence of the shell tool
      assert.deepEqual(dec(b), w, "block " + i);
    });
  });
}

// The K2 end of a K2Remote: records each request and answers with a status block of the right size.
function remote(result = 0, trace = []) {
  const sent = [];
  const k2 = new P.K2Remote({ call: async (cmd, payload) => {
    const p = [...(payload || [])];
    sent.push([cmd, p]);
    if (p[0] === 8) {
      const pts = trace.slice(p[1], p[1] + 8);
      return { payload: Uint8Array.from([trace.length, 4, pts.length, ...pts.flatMap((t) => [t & 255, t >> 8, 1, 0, 20, 0])]) };
    }
    const which = p[0] === 0 ? p[1] : p[0] < 4 ? 0 : p[0] < 6 ? 1 : 2;
    const b = new Uint8Array([40, 52, 56][which]);
    b[0] = which; b[1] = p[0] ? result : 0;
    return { payload: b };
  } });
  return { k2, sent };
}

test("settings go on the wire like tools/k2_guard.py sends them", async () => {
  const want = python([
    "import test_k2_guard as t",
    "out = []",
    "for argv in json.load(sys.stdin):",
    "    link, _ = t.run(*argv)",
    "    out.append([list(c[1]) for c in link.calls if c[0] == g.CMD_GUARD])",
    "print(json.dumps(out))"].join("\n"), [
    ["supply", "on", "9.5", "2.25", "--confirm"], ["supply", "off"],
    ["fuse", "arm", "--ov", "9.5", "--uv", "4", "--oc", "3", "--op", "30", "--delay", "250"], ["fuse", "off"], ["fuse", "reset"],
    ["charge-limit", "arm", "--wh", "10", "--mah", "2000", "--time", "3600", "--tail", "0.12"], ["charge-limit", "off"]]);
  const { k2, sent } = remote();
  await k2.guardSupplySet(9500, 2250, true);
  await k2.guardSupplyOff();
  await k2.guardFuseArm({ ov_mv: 9500, uv_mv: 4000, oc_ma: 3000, op_mw: 30000, delay_ms: 250 });
  await k2.guardFuseOff();
  await k2.guardFuseReset();
  await k2.guardLimitArm({ mwh: 10000, mah: 2000, secs: 3600, tail_ma: 120 });
  await k2.guardLimitOff();
  assert.deepEqual(sent.map((s) => s[0]), Array(7).fill(P.CMD.GUARD));
  assert.deepEqual(sent.map((s) => [s[1]]), want);
  await assert.rejects(() => k2.guardSupplySet(70000, 1000, false), RangeError);
});

test("a refusal is an error: needs-confirm as NEED_CONFIRM, the rest in the K2's words", async () => {
  await assert.rejects(() => remote(3).k2.guardSupplySet(9000, 1000, false), (e) => e instanceof P.RemoteError && e.status === P.STATUS.NEED_CONFIRM);
  await assert.rejects(() => remote(4).k2.guardSupplySet(9000, 1000, true), /Supply on refused: a fuse is tripped/);
  await assert.rejects(() => remote(6).k2.guardLimitArm({ secs: 60 }), /Charge limit refused: a device is inline/);
});

test("the trace is read in chunks until the last point", async () => {
  const { k2, sent } = remote(0, Array.from({ length: 10 }, (_, i) => 9000 + i));
  const t = await k2.guardTrace();
  assert.equal(t.trip_point, 4);
  assert.deepEqual(t.points.map((p) => p.mv), Array.from({ length: 10 }, (_, i) => 9000 + i));
  assert.deepEqual(sent.map((s) => s[1]), [[8, 0], [8, 8]]);
});
