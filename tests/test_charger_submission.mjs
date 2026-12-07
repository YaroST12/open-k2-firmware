// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// tools/charger_submission.mjs (the charger-submission workflow) against fake issue events: opened -> a preview comment only;
// labelled approved by a maintainer -> the file merged on main in a scratch git repo (a bare "origin"), pushed, the issue closed and
// pages.yml dispatched; another charger, a bad file, a swapped file or a label from someone without triage -> nothing written.
// GitHub's API and the attachment download are stubbed; git is real, in runs/.
import { test, before, after } from "node:test";
import assert from "node:assert/strict";
import { createRequire } from "node:module";
import { readFileSync, writeFileSync, mkdirSync, mkdtempSync, rmSync, existsSync } from "node:fs";
import { execFileSync } from "node:child_process";
import { createHash } from "node:crypto";
import path from "node:path";
import { fileURLToPath } from "node:url";
import * as S from "../tools/charger_submission.mjs";

const require = createRequire(import.meta.url);
const F = require("../tools/web/chargerfile.js");
const root = path.join(path.dirname(fileURLToPath(import.meta.url)), "..");
const fx = (s) => readFileSync(path.join(root, "tests/fixtures/chargers", s, "charger.json"));
const REPO = "owner/k2";
const URL1 = "https://github.com/user-attachments/files/123/bench-100w-card3.json";
const sha = (b) => createHash("sha256").update(b).digest("hex");

let tmp;
before(() => { mkdirSync(path.join(root, "runs"), { recursive: true }); tmp = mkdtempSync(path.join(root, "runs", "submission-test-")); });
after(() => rmSync(tmp, { recursive: true, force: true }));

function gitIn(dir, args) { return execFileSync("git", args, { cwd: dir, encoding: "utf8" }).trim(); }
// a bare origin with main holding one published charger (desk-65w), and a clone the workflow works in
function repo(name) {
  const o = path.join(tmp, name + "-origin.git"), w = path.join(tmp, name), seed = path.join(tmp, name + "-seed");
  gitIn(tmp, ["init", "-q", "--bare", "-b", "main", o]);
  gitIn(tmp, ["init", "-q", "-b", "main", seed]);
  mkdirSync(path.join(seed, "docs/charger-tests/desk-65w"), { recursive: true });
  writeFileSync(path.join(seed, "docs/charger-tests/desk-65w/charger.json"), fx("desk-65w"));
  gitIn(seed, ["add", "."]);
  gitIn(seed, ["-c", "user.name=t", "-c", "user.email=t@t", "commit", "-q", "-m", "seed"]);
  gitIn(seed, ["push", "-q", o, "main"]);
  gitIn(tmp, ["clone", "-q", o, w]);
  return { origin: o, dir: w };
}
function world(dir, files, comments = [], perm = "write") {
  const calls = [];
  const api = async (method, p, body) => {
    calls.push([method, p, body]);
    if (p.startsWith("/collaborators/")) return { permission: perm === "triage" ? "read" : perm, role_name: perm };
    if (method === "GET" && p.includes("/comments")) return comments;
    if (method === "POST" && p.endsWith("/comments")) comments.push({ user: { login: S.BOT, type: "Bot" }, body: body.body });
    return {};
  };
  const download = async (u) => { if (!files[u]) throw new Error("the attachment did not download (404)"); return files[u]; };
  const gitf = S.git(dir);
  return { calls, comments, api, download, git: gitf, root: dir, repo: REPO };
}
const issue = (body, extra = {}) => Object.assign({ number: 7, state: "open", body, labels: [{ name: S.LABEL }] }, extra);
const said = (w) => w.calls.filter((c) => c[0] === "POST" && c[1].endsWith("/comments")).map((c) => c[2].body);

test("attachment links: the current and the older form, this repo only, deduplicated", () => {
  const b = "a " + URL1 + " b (" + URL1 + ") https://github.com/owner/k2/files/9/x.json https://github.com/evil/r/files/9/y.json https://evil.com/user-attachments/files/1/z.json";
  assert.deepEqual(S.attachments(b, REPO), [URL1, "https://github.com/owner/k2/files/9/x.json"]);
  assert.deepEqual(S.attachments(null, REPO), []);
});

test("comment values are inert: no backtick, newline, HTML or mention leaves the code span", () => {
  assert.equal(S.code("@admin <img src=x> #1"), "`@admin <img src=x> #1`");
  assert.equal(S.code("a`b\n- [x](javascript:)"), "`a b - [x](javascript:)`");
  assert.equal(S.code("x".repeat(200)).length, 80 + 5);
});

test("opened: a preview comment with the facts and the file's sha256, nothing written", async () => {
  const r = repo("open"), buf = fx("bench-100w"), w = world(r.dir, { [URL1]: buf });
  const out = await S.run(Object.assign(w, { mode: "preview", event: { action: "opened", issue: issue("file: " + URL1), sender: { login: "anyone" } } }));
  assert.equal(out.preview, true);
  const [c] = said(w);
  for (const s of ["Bench 100W", "Lists: 2", "1.4.2-3-abcd1234", "sha256=" + sha(buf), "docs/charger-tests/bench-100w/charger.json", "new file", "Exported: `2026-12-08`"])
    assert.ok(c.includes(s), s + " in\n" + c);
  assert.ok(!existsSync(path.join(r.dir, "docs/charger-tests/bench-100w")));
  assert.equal(w.calls.filter((c) => c[0] !== "POST").length, 0, "no other API call");
});

test("a bad file, no file, two files: an error comment", async () => {
  const r = repo("bad"), evil = Buffer.from(JSON.stringify({ format: 2, lists: [{ card: { name: "<script>@x" } }] }));
  const cases = [[URL1, { [URL1]: evil }, /cannot be published/], ["no link", {}, /no .json attachment/],
                 [URL1 + " https://github.com/user-attachments/files/124/b.json", {}, /attach one charger file, not 2/],
                 [URL1, { [URL1]: Buffer.from("{not json") }, /not JSON/], [URL1, {}, /did not download/]];
  for (const [body, files, re] of cases) {
    const w = world(r.dir, files);
    const out = await S.run(Object.assign(w, { mode: "preview", event: { action: "edited", issue: issue(body), sender: { login: "a" } } }));
    assert.equal(out.preview, false);
    assert.match(said(w)[0], re);
    assert.doesNotMatch(said(w)[0], /<script>/);
  }
});

test("another charger with the same title goes to <slug>-2, its sibling list follows it, the first charger keeps its folder", async () => {
  const r = repo("other"), b = JSON.parse(fx("bench-100w"));
  const twin = (fp, no) => {   // a charger titled like the published desk-65w (sid 99), one list
    const e = structuredClone(b.lists[0]);
    e.card.name = "Desk 65W"; e.card.fp = fp; e.card.no = no; e.card.list.sid = 99; e.card.list.fp = parseInt(fp, 16); e.lists = [];
    return { format: 2, lists: [e] };
  };
  const publish = async (f) => {
    const w = world(r.dir, { [URL1]: Buffer.from(JSON.stringify(f)) }), ev = { issue: issue(URL1), sender: { login: "maint" } };
    const pv = await S.run(Object.assign(w, { mode: "preview", event: Object.assign({ action: "opened" }, ev) }));
    assert.equal(pv.preview, true, said(w)[0]);
    assert.equal((await S.run(Object.assign(w, { mode: "commit", event: Object.assign({ action: "labeled", label: { name: S.APPROVED } }, ev) }))).committed, true);
    return said(w)[0];
  };
  const p1 = await publish(twin("0BADBEEF", 4));
  assert.match(p1, /docs\/charger-tests\/desk-65w-2\/charger\.json/);
  assert.match(p1, /another charger holds `desk-65w`/);
  const p2 = await publish(twin("0BADBEE2", 5));   // a sibling list (same charger id) of the second charger
  assert.match(p2, /desk-65w-2\/charger\.json`, adds list/);
  const show = (s) => JSON.parse(gitIn(r.origin, ["show", "main:docs/charger-tests/" + s + "/charger.json"]));
  assert.deepEqual(show("desk-65w-2").lists.map((e) => e.card.fp), ["0BADBEEF", "0BADBEE2"]);
  assert.deepEqual(show("desk-65w"), JSON.parse(fx("desk-65w")), "the first charger untouched");
  const p3 = await publish(JSON.parse(fx("desk-65w")));   // the first charger again: its own folder
  assert.match(p3, /desk-65w\/charger\.json`, replaces list/);
});

test("approved: merged on the latest main, pushed, commented, closed, pages dispatched", async () => {
  const r = repo("ok"), buf = fx("bench-100w"), w = world(r.dir, { [URL1]: buf });
  const ev = (action, extra) => Object.assign({ action, issue: issue(URL1), sender: { login: "maint" } }, extra);
  await S.run(Object.assign(w, { mode: "preview", event: ev("opened") }));
  // main moves on after the clone: the job must merge on top of it
  const other = path.join(tmp, "ok-other");
  gitIn(tmp, ["clone", "-q", r.origin, other]);
  writeFileSync(path.join(other, "README"), "x\n");
  gitIn(other, ["add", "README"]);
  gitIn(other, ["-c", "user.name=t", "-c", "user.email=t@t", "commit", "-q", "-m", "other"]);
  gitIn(other, ["push", "-q", "origin", "main"]);
  const out = await S.run(Object.assign(w, { mode: "commit", event: ev("labeled", { label: { name: S.APPROVED } }) }));
  assert.equal(out.committed, true);
  const head = gitIn(r.origin, ["rev-parse", "main"]);
  assert.equal(out.sha, head);
  assert.equal(gitIn(r.origin, ["log", "-1", "--format=%s", "main"]), "charger: publish bench-100w (#7)");
  assert.deepEqual(gitIn(r.origin, ["show", "--name-only", "--format=", "main"]).split("\n"), ["docs/charger-tests/bench-100w/charger.json"]);
  assert.equal(gitIn(r.origin, ["show", "main~1:README"]), "x", "on top of the newer main");
  const pub = JSON.parse(gitIn(r.origin, ["show", "main:docs/charger-tests/bench-100w/charger.json"]));
  assert.deepEqual(pub, JSON.parse(buf));
  assert.match(said(w).at(-1), new RegExp("commit/" + head));
  assert.ok(w.calls.some((c) => c[0] === "POST" && c[1] === "/actions/workflows/pages.yml/dispatches" && c[2].ref === "main"));
  assert.ok(w.calls.some((c) => c[0] === "PATCH" && c[1] === "/issues/7" && c[2].state === "closed"));
});

test("approved adds a sibling list to a published charger", async () => {
  const r = repo("sib"), b = JSON.parse(fx("bench-100w"));
  const first = Buffer.from(JSON.stringify({ format: 2, lists: [b.lists[0]] })), second = Buffer.from(JSON.stringify({ format: 2, lists: [b.lists[1]] }));
  for (const buf of [first, second]) {
    const w = world(r.dir, { [URL1]: buf }), ev = { issue: issue(URL1), sender: { login: "maint" } };
    await S.run(Object.assign(w, { mode: "preview", event: Object.assign({ action: "opened" }, ev) }));
    if (buf === second) assert.match(said(w)[0], /adds list/);
    assert.equal((await S.run(Object.assign(w, { mode: "commit", event: Object.assign({ action: "labeled", label: { name: S.APPROVED } }, ev) }))).committed, true);
  }
  const pub = JSON.parse(gitIn(r.origin, ["show", "main:docs/charger-tests/bench-100w/charger.json"]));
  assert.deepEqual(pub.lists.map((e) => e.card.no), b.lists.map((e) => e.card.no));
});

test("approved refuses: a file swapped after the preview, no preview, a forged preview, no triage, another label", async () => {
  const r = repo("ref"), buf = fx("bench-100w"), head0 = gitIn(r.origin, ["rev-parse", "main"]);
  const ev = (o) => Object.assign({ action: "labeled", label: { name: S.APPROVED }, issue: issue(URL1), sender: { login: "maint" } }, o);
  // the preview named another file
  let w = world(r.dir, { [URL1]: buf }, [{ user: { login: S.BOT, type: "Bot" }, body: "<!-- k2-charger-preview sha256=" + "0".repeat(64) + " -->" }]);
  assert.equal((await S.run(Object.assign(w, { mode: "commit", event: ev() }))).committed, false);
  assert.match(said(w)[0], /not the one the last preview showed/);
  // a user's comment that looks like a preview
  w = world(r.dir, { [URL1]: buf }, [{ user: { login: "mallory", type: "User" }, body: "<!-- k2-charger-preview sha256=" + sha(buf) + " -->" }]);
  assert.equal((await S.run(Object.assign(w, { mode: "commit", event: ev() }))).committed, false);
  assert.match(said(w)[0], /no valid preview/);
  // the newest preview is an error
  w = world(r.dir, { [URL1]: buf }, [{ user: { login: S.BOT, type: "Bot" }, body: "<!-- k2-charger-preview sha256=" + sha(buf) + " -->" },
                                     { user: { login: S.BOT, type: "Bot" }, body: "<!-- k2-charger-preview error -->" }]);
  assert.equal((await S.run(Object.assign(w, { mode: "commit", event: ev() }))).committed, false);
  // labelled by someone who cannot triage (a label in the new-issue URL)
  w = world(r.dir, { [URL1]: buf }, [], "read");
  assert.match((await S.run(Object.assign(w, { mode: "commit", event: ev() }))).skip, /triage/);
  w = world(r.dir, { [URL1]: buf });
  assert.match((await S.run(Object.assign(w, { mode: "commit", event: ev({ label: { name: "bug" } }) }))).skip, /approved/);
  assert.match((await S.run(Object.assign(w, { mode: "commit", event: ev({ issue: issue(URL1, { labels: [] }) }) }))).skip, /not a charger/);
  assert.equal(gitIn(r.origin, ["rev-parse", "main"]), head0, "nothing pushed");
});

test("a refusal does not hide the preview before it; a card the renderer cannot read is an error comment", async () => {
  const buf = fx("bench-100w"), pv = "<!-- k2-charger-preview sha256=" + sha(buf) + " -->";
  const bot = (body) => ({ user: { login: S.BOT, type: "Bot" }, body });
  assert.equal(S.approvedSha([bot(pv), bot("<!-- k2-charger-preview refused -->\nNot published")]), sha(buf));
  assert.equal(S.approvedSha([bot(pv), bot("<!-- k2-charger-preview error -->")]), null);
  const f = JSON.parse(buf);
  f.lists[0].card.ranges = "x"; f.lists[0].card.groups = 5; f.lists[0].card.brand = 7;   // wrong inner types
  const r = repo("odd"), w = world(r.dir, { [URL1]: Buffer.from(JSON.stringify(f)) });
  const out = await S.run(Object.assign(w, { mode: "preview", event: { action: "opened", issue: issue(URL1), sender: { login: "a" } } }));
  assert.equal(said(w).length, 1, "one comment, no crash");
  if (!out.preview) assert.match(said(w)[0], /cannot be published/);
});

test("a failed site dispatch still closes the issue and says so", async () => {
  const r = repo("nodispatch"), buf = fx("bench-100w"), w = world(r.dir, { [URL1]: buf }), api = w.api;
  w.api = async (m, p, b) => { if (p.includes("/dispatches")) throw new Error("403"); return api(m, p, b); };
  const ev = (action, extra) => Object.assign({ action, issue: issue(URL1), sender: { login: "maint" } }, extra);
  await S.run(Object.assign(w, { mode: "preview", event: ev("opened") }));
  assert.equal((await S.run(Object.assign(w, { mode: "commit", event: ev("labeled", { label: { name: S.APPROVED } }) }))).committed, true);
  assert.match(said(w).at(-1), /did not start/);
  assert.ok(w.calls.some((c) => c[0] === "PATCH" && c[2].state === "closed"));
});

test("the committed file is what chargerfile.merge makes and passes its validator", () => {
  const f = JSON.parse(fx("pocket-30w"));
  const c = S.check(Buffer.from(JSON.stringify(f)), path.join(tmp, "nothing-here"));
  assert.equal(c.ok, true);
  assert.deepEqual(F.validate(c.file), []);
  assert.equal(c.slug, F.slugOf(f.lists[0].card));
});
