// SPDX-License-Identifier: GPL-3.0-or-later
// tools/web/rig_sim.js: the charger diagram's moves, on the lookup of real chargers (tests/rig_fixture.py).
import { test } from "node:test";
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { createRequire } from "node:module";
import path from "node:path";
import { fileURLToPath } from "node:url";

const here = path.dirname(fileURLToPath(import.meta.url));
const S = createRequire(import.meta.url)(path.join(here, "../tools/web/rig_sim.js"));
const load = (name) => JSON.parse(execFileSync("python3", [path.join(here, "rig_fixture.py"), name], { encoding: "utf8", maxBuffer: 1 << 26 }));
const history = load("history"), timed = load("history-time"), even = load("splitter");
const go = (b, ...log) => S.replay(b.model, log.map(([unit, action, k, o]) => ({ unit, action, k, o })));
const last = (r) => r.moves[r.moves.length - 1];

test("a slider's way between two stops is made of recorded actions", () => {
  assert.deepEqual(S.path("off", "max"), ["attach", "ask"]);
  assert.deepEqual(S.path("off", "idle"), ["attach"]);
  assert.deepEqual(S.path("max", "off"), ["detach"]);
  assert.deepEqual(S.path("max", "idle"), ["release"]);
  assert.deepEqual(S.path("max", "mid"), ["mid"]);
  assert.deepEqual(S.path("mid", "mid"), []);
  assert.deepEqual(S.path("off", "epr"), ["attach", "epr"]);
  assert.deepEqual(S.path("max", "epr"), ["release", "epr"], "EPR mode is entered from 5 V");
  assert.deepEqual(S.path("epr", "max"), ["release", "ask"]);
  assert.deepEqual(S.path("epr", "off"), ["detach"]);
});

test("the sequence of moves picks the answer: the second port gets less when the first holds its best", () => {
  const never = go(history, ["A", "attach"], ["B", "attach"]);
  assert.equal(S.watts(never.state.view.B.w), "60 W");
  const held = go(history, ["A", "attach"], ["A", "ask"], ["B", "attach"]);
  assert.equal(S.watts(held.state.view.B.w), "40 W");
  assert.equal(held.state.view.A.epr, false);
  assert.deepEqual(held.state.order, ["A", "B"]);
  const swapped = go(history, ["B", "attach"], ["B", "ask"], ["A", "attach"]);
  assert.equal(S.watts(swapped.state.view.A.w), "40 W");
  const freed = go(history, ["A", "attach"], ["A", "ask"], ["B", "attach"], ["A", "detach"]);
  assert.equal(S.watts(freed.state.view.B.w), "60 W", "its full offer is back");
});

test("time since the release is asked for, in the recorded ranges only", () => {
  const log = [["A", "attach"], ["A", "ask"], ["A", "release"]];
  const soon = last(go(history, ...log, ["B", "attach", 0])), late = last(go(history, ...log, ["B", "attach", 1]));
  assert.equal(S.history(soon.before), "A:R");
  assert.equal(S.watts(soon.state.view.B.w), "40 W");
  assert.equal(S.watts(late.state.view.B.w), "60 W");
  assert.match(S.answerHtml(history.model, soon), /P1 left its best offer.*name="pk" value="0" checked> 2\.3 to 2\.4 s before.*15\.8 s before/);
  const again = go(history, ...log, ["A", "ask"]);
  assert.equal(S.history(again.state), "A:h", "asking again ends the wait");
});

test("recordings that disagree: the likeliest first, the other one to pick, each with its count and steps", () => {
  const log = [["A", "attach"], ["A", "ask"], ["A", "release"]];
  const a = last(go(timed, ...log, ["B", "attach", 1, 0])), b = last(go(timed, ...log, ["B", "attach", 1, 1]));
  const html = S.answerHtml(timed.model, a);
  assert.match(html, /P2 60 W in 5 of 7/);
  assert.match(html, /P2 40 W in 2 of 7/);
  assert.match(html, /Recorded 5 of 7 times, steps/);
  assert.equal((html.match(/class="zn"/g) || []).length, 5);
  assert.equal(S.watts(b.state.view.B.w), "40 W");
});

test("a situation without a recording has no answer and moves nothing", () => {
  const s = S.start(timed.model), x = S.move(timed.model, s, "B", "attach");
  assert.deepEqual([x.ok, x.why, x.state], [false, "none", s]);
  assert.equal(S.reach(timed.model, s, "B", "idle"), false);
  assert.equal(S.reach(timed.model, s, "A", "idle"), true);
  assert.match(S.missingHtml(timed.model, x), /Not measured: P2 attaches/);
  assert.equal(go(timed, ["B", "attach"], ["A", "attach"]).moves.length, 0, "nothing follows it");
  const m = JSON.parse(JSON.stringify(history.model)), key = Object.keys(m.moves).find((k) => k.startsWith("idle,off|B attach"));
  delete m.moves[key].by["A:n"];
  m.moves[key].hists = Object.keys(m.moves[key].by);
  const y = S.replay(m, [{ unit: "A", action: "attach" }]), z = S.move(m, y.state, "B", "attach");
  assert.deepEqual([z.ok, z.why], [false, "history"], "another history's answer is never lent");
});

test("every move of a walk ends in the recorded offers, and an even splitter always has an answer", () => {
  let seed = 5;
  const rnd = (n) => Math.floor((seed = (seed * 16807) % 2147483647) / 2147483647 * n);
  let s = S.start(even.model), found = 0;
  for (let i = 0; i < 400; i++) {
    const u = ["A", "B"][rnd(2)], stops = even.model.stops[u], to = stops[rnd(stops.length)].level;
    for (const a of S.path(s.levels[u], to)) {
      const x = S.move(even.model, s, u, a);
      assert.ok(x.ok, u + " " + a);
      found++;
      s = x.state;
      const on = Object.values(s.view).filter((v) => v.w);
      assert.ok(on.every((v) => v.w === (on.length === 1 ? 35 : 17)));
      assert.equal(on.length, s.order.length);
    }
  }
  assert.ok(found > 200);
});

test("playback: the old list until the charger reacts, the new contract after the medians, dark in between", () => {
  const x = last(go(even, ["A", "attach"], ["A", "ask"], ["B", "attach"]));
  const q = x.answer.ports.A, at = q.react_ms.median, end = at + q.renegotiate_ms.median;
  assert.equal(S.frame(x, at - 1).A.w, 35);
  assert.equal(S.frame(x, at + 1).A.w, 17);
  assert.equal(S.frame(x, at + 1).A.contract.ma, 1750, "it still holds the old contract");
  assert.equal(S.frame(x, end + 1).A.contract.ma, 850);
  assert.equal(S.frame(x, 1).B.note, "attaching");
  assert.ok(S.duration(x) >= end);
  const cut = JSON.parse(JSON.stringify(x));
  Object.assign(cut.answer.ports.A, { hit: "cut", dark_ms: { median: 100 } });
  assert.equal(S.frame(cut, at + 50).A.dark, true);
  assert.equal(S.frame(cut, at + 101).A.dark, undefined);
});

test("budget: the offers of the ports in use and the rest up to the highest total seen", () => {
  const m = history.model, b = S.budgetHtml(m, go(history, ["A", "attach"], ["A", "ask"], ["B", "attach"]).state.view);
  assert.match(b.bar, /60 W.*40 W.*20 W <i>not offered/);
  assert.match(b.text, /100 W<\/b> offered in total\. The highest total seen is 120 W/);
  assert.match(S.budgetHtml(m, S.start(m).view).bar, /120 W <i>not offered/);
});

test("the first port's levels: the rules and the total are drawn, and 9 V before the join changes nothing", () => {
  const b = load("levels");
  assert.equal(S.watts(go(b, ["B", "attach"], ["B", "mid"], ["A", "attach"]).state.view.A.w), "70 W");
  assert.equal(S.watts(go(b, ["B", "attach"], ["B", "ask"], ["A", "attach"]).state.view.A.w), "40 W");
  assert.match(S.summaryHtml(b, 800), /<li>If the first port has only been at 5 V or 9 V, both ports get 70 W\.<\/li>/);
});

test("a first port that was at 28 V is looked up apart from one that was not; the stop is the best offer up to 20 V", () => {
  const b = load("highest");
  const was = go(b, ["A", "attach"], ["A", "epr"], ["A", "release"], ["B", "attach"]);
  assert.equal(S.history(was.moves[3].before), "A:R+");
  assert.deepEqual(["A", "B"].map((u) => S.watts(was.state.view[u].w)), ["100 W", "20 W"]);
  assert.equal(S.watts(go(b, ["A", "attach"], ["A", "ask"], ["A", "release"], ["B", "attach"]).state.view.B.w), "40 W");
  const stop = b.model.stops.A.filter((s) => s.level === "max")[0];
  assert.deepEqual(stop.mv, [12000, 20000]);
  assert.deepEqual(S.stopText(stop), ["up to 20 V", "100 W"]);
  assert.equal(S.stopSay(stop), "best offer up to 20 V, 100 W");
  const twelve = go(b, ["A", "attach"], ["A", "epr"], ["B", "attach"], ["B", "ask"]);
  assert.match(S.nowHtml(b.model, twelve.state.view.B, true, 1), /holds 12 V 1\.67 A/);
});

test("names from the run are escaped, and the summary draws only what it has", () => {
  const b = JSON.parse(JSON.stringify(history));
  b.model.ports[0].name = "<i>C1</i>";
  assert.ok(!S.skeleton(b.model).includes("<i>C1"));
  assert.match(S.summaryHtml(history, 800), /svg class="forget"/);
  assert.doesNotMatch(S.summaryHtml(even, 800), /forget/);
  const none = { ...even, summary: { ...even.summary, rows: [], alone: [], lanes: [] } };
  assert.doesNotMatch(S.summaryHtml(none, 380), /card/);
});
