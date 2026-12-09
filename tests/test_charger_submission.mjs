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
import { baseus } from "./support/ctfixture.mjs";

const require = createRequire(import.meta.url);
const F = require("../tools/web/chargerfile.js");
const root = path.join(path.dirname(fileURLToPath(import.meta.url)), "..");
// bench-100w's second list carries the setup the dashboard's Publish asks (each list of a charger told apart)
const fx = (s) => {
  const b = readFileSync(path.join(root, "tests/fixtures/chargers", s, "charger.json"));
  if (s !== "bench-100w") return b;
  const f = JSON.parse(b); f.lists[0].meta = { port: "C1", other_ports: false }; f.lists[1].meta = { port: "C2", other_ports: false };
  return Buffer.from(JSON.stringify(f));
};
const REPO = "owner/k2";
const URL1 = "https://github.com/user-attachments/files/123/bench-100w-card3.json";
const sha = (b) => createHash("sha256").update(b).digest("hex");

let tmp;
before(() => { mkdirSync(path.join(root, "runs"), { recursive: true }); tmp = mkdtempSync(path.join(root, "runs", "submission-test-")); });
after(() => rmSync(tmp, { recursive: true, force: true }));

// desk-65w with its own fingerprint: the bench-100w fixture shares 1A2B3C4D with the real desk-65w, which makes them one charger
function deskSeed() {
  const f = JSON.parse(fx("desk-65w"));
  f.lists[0].card.fp = "0D35C065"; f.lists[0].lists = [];
  if (f.lists[0].card.list) { f.lists[0].card.list.fp = 0x0D35C065; f.lists[0].card.list.sid = 98; }
  return f;
}
function gitIn(dir, args) { return execFileSync("git", args, { cwd: dir, encoding: "utf8" }).trim(); }
// a bare origin with main holding one published charger (desk-65w), and a clone the workflow works in
function repo(name) {
  const o = path.join(tmp, name + "-origin.git"), w = path.join(tmp, name), seed = path.join(tmp, name + "-seed");
  gitIn(tmp, ["init", "-q", "--bare", "-b", "main", o]);
  gitIn(tmp, ["init", "-q", "-b", "main", seed]);
  mkdirSync(path.join(seed, "docs/charger-tests/desk-65w"), { recursive: true });
  writeFileSync(path.join(seed, "docs/charger-tests/desk-65w/charger.json"), JSON.stringify(deskSeed()));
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
// The issue body GitHub writes for the form (FORM labels, "_No response_" for an empty field); o overrides a field by id.
const form = (url, o = {}) => {
  const v = Object.assign({ file: url, brand: "Bench", model: "100W", ports: "1c", other_ports: "No" }, o);   // Port tested blank: each list's own (user 2026-12-09)
  return S.FORM.map(([id, label]) => "### " + label + "\n\n" + (v[id] || "_No response_")).join("\n\n");
};
const FACTS = { meta: { brand: "Bench", model: "100W", ports: "1C" }, list: { port: "C1", other_ports: false } };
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
  const out = await S.run(Object.assign(w, { mode: "preview", event: { action: "opened", issue: issue(form(URL1)), sender: { login: "anyone" } } }));
  assert.equal(out.preview, true);
  const [c] = said(w);
  for (const s of ["Bench 100W", "Lists: 2", "1.4.2-3-abcd1234", "File sha256: `" + sha(buf), "docs/charger-tests/bench-100w/charger.json", "new file", "Exported: `2026-12-08`",
                   "Brand: `Bench`", "Setup of card 3 `1A2B3C4D`: port `C1`, other ports idle, cable not given, notes none",
                   "Setup of card 9 `0BADF009`: port `C2`, other ports idle", "Label photo: none"])
    assert.ok(c.includes(s), s + " in\n" + c);
  assert.ok(!existsSync(path.join(r.dir, "docs/charger-tests/bench-100w")));
  assert.equal(w.calls.filter((c) => c[0] !== "POST").length, 0, "no other API call");
});

test("a bad file, no file, two files: an error comment", async () => {
  const r = repo("bad"), evil = Buffer.from(JSON.stringify({ format: 2, lists: [{ card: { name: "<script>@x" } }] }));
  const cases = [[URL1, { [URL1]: evil }, /cannot be published/], ["no link", {}, /no charger file: paste its text or attach/],
                 [URL1 + " https://github.com/user-attachments/files/124/b.json", {}, /attach one charger file, not 2/],
                 [URL1, { [URL1]: Buffer.from("{not json") }, /not JSON/], [URL1, {}, /did not download/]];
  for (const [body, files, re] of cases) {
    const w = world(r.dir, files);
    const out = await S.run(Object.assign(w, { mode: "preview", event: { action: "edited", issue: issue(form(body)), sender: { login: "a" } } }));
    assert.equal(out.preview, false);
    assert.match(said(w)[0], re);
    assert.doesNotMatch(said(w)[0], /<script>/);
  }
});

// User 2026-12-08: the brand + model typed in the form decide the folder, never the PDO list: the same name is one folder whatever
// lists come (added or replaced by fingerprint + identity), another name with the same lists gets its own.
test("a pasted file: the field's json block (or bare text) is the file, no download; text that is not JSON says so", async () => {
  const r = repo("paste"), text = String(fx("bench-100w")).trim();
  for (const body of ["```json\n" + text + "\n```", text, JSON.stringify(JSON.parse(text))]) {
    const w = world(r.dir, {});
    const out = await S.run(Object.assign(w, { mode: "preview", event: { action: "opened", issue: issue(form(body)), sender: { login: "a" } } }));
    assert.equal(out.preview, true, said(w)[0]);
  }
  const w = world(r.dir, {});
  const out = await S.run(Object.assign(w, { mode: "preview", event: { action: "opened", issue: issue(form("```json\n{not json\n```")), sender: { login: "a" } } }));
  assert.equal(out.preview, false);
  assert.match(said(w)[0], /not a charger file \(not JSON\)/);
  assert.equal(S.pasted("[bench.json](" + URL1 + ")"), null);
  assert.equal(S.pasted(""), null);
});

test("the same brand + model is one folder whatever its lists; another name its own", async () => {
  const r = repo("other"), b = JSON.parse(fx("bench-100w"));
  const twin = (fp, no) => {   // a charger titled like the published desk-65w (sid 99), one list
    const e = structuredClone(b.lists[0]);
    e.card.name = "Desk 65W"; e.card.fp = fp; e.card.no = no; e.card.list.sid = 99; e.card.list.fp = parseInt(fp, 16); e.lists = []; delete e.meta;
    return { format: 2, lists: [e] };
  };
  const publish = async (f, o = {}) => {
    const w = world(r.dir, { [URL1]: Buffer.from(JSON.stringify(f)) }), ev = { issue: issue(form(URL1, Object.assign({ brand: "Desk", model: "65W", port: "C1" }, o))), sender: { login: "maint" } };
    const pv = await S.run(Object.assign(w, { mode: "preview", event: Object.assign({ action: "opened" }, ev) }));
    assert.equal(pv.preview, true, said(w)[0]);
    assert.equal((await S.run(Object.assign(w, { mode: "commit", event: Object.assign({ action: "labeled", label: { name: S.APPROVED } }, ev) }))).committed, true);
    return said(w)[0];
  };
  const show = (s) => JSON.parse(gitIn(r.origin, ["show", "main:docs/charger-tests/" + s + "/charger.json"]));
  const seedFps = deskSeed().lists.map((e) => e.card.fp);
  const p1 = await publish(twin("0BADBEEF", 4));
  assert.match(p1, /- Writes: `docs\/charger-tests\/desk-65w\/charger\.json`, adds list `0BADBEEF` \(this brand \+ model's folder\)\n/);
  // another list with the same setup as 0BADBEEF: refused, both named, the fields to fill said
  const wc = world(r.dir, { [URL1]: Buffer.from(JSON.stringify(twin("0BADBEE2", 5))) });
  assert.equal((await S.run(Object.assign(wc, { mode: "preview", event: { action: "opened", issue: issue(form(URL1, { brand: "Desk", model: "65W", port: "C1" })), sender: { login: "a" } } }))).preview, false);
  assert.match(said(wc)[0], /list 2 \(card 4, 0BADBEEF\) and list 3 \(card 5, 0BADBEE2\) have the same test setup: give one a different Port tested, Other ports loaded, Which other ports, Cable used or Notes/);
  const p2 = await publish(twin("0BADBEE2", 5), { notes: "a phone on A1" });
  assert.match(p2, /desk-65w\/charger\.json`, adds list/);
  assert.deepEqual(show("desk-65w").lists.map((e) => e.card.fp), seedFps.concat(["0BADBEEF", "0BADBEE2"]));
  assert.deepEqual(show("desk-65w").meta, { brand: "Desk", model: "65W", ports: "1C" });
  const p3 = await publish(twin("0BADBEEF", 6));   // the same list again (from another card): replaced in place
  assert.match(p3, /desk-65w\/charger\.json`, replaces list `0BADBEEF`/);
  const p4 = await publish(twin("0BADBEEF", 7), { port: "C2" });   // the same PDOs on another port: another list (Q1 b)
  assert.match(p4, /desk-65w\/charger\.json`, adds list `0BADBEEF`/);
  assert.deepEqual(show("desk-65w").lists.map((e) => [e.card.fp, (e.meta || {}).port || null]),
    [["0D35C065", null], ["0BADBEEF", "C1"], ["0BADBEE2", "C1"], ["0BADBEEF", "C2"]]);
  const w = world(r.dir, { [URL1]: Buffer.from(JSON.stringify(twin("0BADBEEF", 4))) });
  await S.run(Object.assign(w, { mode: "preview", event: { action: "opened", issue: issue(form(URL1, { brand: "Desk", model: "65W Pro", port: "C1" })), sender: { login: "a" } } }));
  assert.match(said(w)[0], /desk-65w-pro\/charger\.json`, new file \(a new folder for this brand \+ model\)/, "the same PDOs under another name");
});

// User 2026-12-08: the charger database takes Deep runs only; the preview names the refused list and an approval commits nothing.
test("a Light or Medium run, a charger with no USB PD: the preview names the refused list, approval commits nothing", async () => {
  for (const [lvl, word] of [["light", "a light"], [null, "a medium"], ["deep", null]]) {
    const r = repo("level-" + (word ? word.slice(2) : "nopd")), b = JSON.parse(fx("bench-100w")), head0 = gitIn(r.origin, ["rev-parse", "main"]);
    if (lvl) b.lists[1].card.level = lvl; else delete b.lists[1].card.level;
    if (!word) b.lists[1].card.pdos = 0;   // user 2026-12-08: PD chargers only for now
    const w = world(r.dir, { [URL1]: Buffer.from(JSON.stringify(b)) });
    const ev = (action, extra) => Object.assign({ action, issue: issue(form(URL1)), sender: { login: "maint" } }, extra);
    const out = await S.run(Object.assign(w, { mode: "preview", event: ev("opened") }));
    assert.equal(out.preview, false);
    assert.match(said(w)[0], /cannot be published/);
    const want = word ? "lists[1].card.level: card " + b.lists[1].card.no + " is " + word + " run: the charger database takes Deep runs only (run a Deep test"
                      : "lists[1].card.pdos: card " + b.lists[1].card.no + " has no USB PD: the charger database takes PD chargers only for now";
    assert.ok(said(w)[0].includes(want), said(w)[0]);
    const done = await S.run(Object.assign(w, { mode: "commit", event: ev("labeled", { label: { name: S.APPROVED } }) }));
    assert.equal(done.committed, false);
    assert.equal(gitIn(r.origin, ["rev-parse", "main"]), head0, "nothing pushed");
    assert.ok(!existsSync(path.join(r.dir, "docs/charger-tests/bench-100w")), "nothing written");
    assert.match(said(w).at(-1), /Not published: the file does not pass the checks/);
  }
});

test("an imported list (older firmware logs) is refused: committed by hand only", async () => {
  const r = repo("imported"), b = JSON.parse(fx("bench-100w")), head0 = gitIn(r.origin, ["rev-parse", "main"]);
  b.lists[1].imported = { from: "K2 backup", fw: "1.0.2-128-14b7b3c7", date: "2026-11-16", note: "rebuilt from logs" };
  const w = world(r.dir, { [URL1]: Buffer.from(JSON.stringify(b)) });
  const ev = (action, extra) => Object.assign({ action, issue: issue(form(URL1)), sender: { login: "maint" } }, extra);
  const out = await S.run(Object.assign(w, { mode: "preview", event: ev("opened") }));
  assert.equal(out.preview, false);
  assert.ok(said(w)[0].includes("lists[1].imported: " + F.HAND_ONLY), said(w)[0]);
  const done = await S.run(Object.assign(w, { mode: "commit", event: ev("labeled", { label: { name: S.APPROVED } }) }));
  assert.equal(done.committed, false);
  assert.equal(gitIn(r.origin, ["rev-parse", "main"]), head0, "nothing pushed");
  assert.ok(!existsSync(path.join(r.dir, "docs/charger-tests/bench-100w")), "nothing written");
});

test("approved: merged on the latest main, pushed, commented, closed, pages dispatched", async () => {
  const r = repo("ok"), buf = fx("bench-100w"), w = world(r.dir, { [URL1]: buf });
  const ev = (action, extra) => Object.assign({ action, issue: issue(form(URL1)), sender: { login: "maint" } }, extra);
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
  assert.deepEqual(pub, F.fillListMeta(F.applyMeta(JSON.parse(buf), FACTS.meta, null, true), FACTS.list).file, "the file with the form's facts, the lists' own setup first");
  assert.deepEqual(pub.lists.map((e) => e.meta), [{ port: "C1", other_ports: false }, { port: "C2", other_ports: false }]);
  assert.match(said(w).at(-1), new RegExp("commit/" + head));
  assert.ok(w.calls.some((c) => c[0] === "POST" && c[1] === "/actions/workflows/pages.yml/dispatches" && c[2].ref === "main"));
  assert.ok(w.calls.some((c) => c[0] === "PATCH" && c[1] === "/issues/7" && c[2].state === "closed"));
});

test("nothing new: the preview says so and labels it duplicate, an edit that brings something unlabels it, approval commits nothing", async () => {
  const r = repo("dup"), b = JSON.parse(fx("bench-100w"));
  const one = { format: 2, lists: [b.lists[0]] }, buf = Buffer.from(JSON.stringify(one));
  const w = world(r.dir, { [URL1]: buf }), ev = (action, extra, labels = [S.LABEL]) =>
    Object.assign({ action, issue: issue(form(URL1), { labels: labels.map((name) => ({ name })) }), sender: { login: "maint" } }, extra);
  await S.run(Object.assign(w, { mode: "preview", event: ev("opened") }));
  assert.equal((await S.run(Object.assign(w, { mode: "commit", event: ev("labeled", { label: { name: S.APPROVED } }) }))).committed, true);
  gitIn(r.dir, ["checkout", "-q", "main"]);
  const head = gitIn(r.origin, ["rev-parse", "main"]);
  // the same list and facts again, exported on another day: nothing new
  const again = structuredClone(one); again.lists[0].exported = "2027-01-02";
  const w2 = world(r.dir, { [URL1]: Buffer.from(JSON.stringify(again)) });
  const pv = await S.run(Object.assign(w2, { mode: "preview", event: ev("opened") }));
  assert.equal(pv.duplicate, true, said(w2)[0]);
  assert.match(said(w2)[0], /\*\*Nothing new: already published\.\*\* `docs\/charger-tests\/bench-100w\/charger\.json`.*\?c=bench-100w/);
  assert.deepEqual(w2.calls.filter((c) => c[1].includes("/labels")), [["POST", "/issues/7/labels", { labels: ["duplicate"] }]]);
  const out = await S.run(Object.assign(w2, { mode: "commit", event: ev("labeled", { label: { name: S.APPROVED } }, [S.LABEL, "duplicate", S.APPROVED]) }));
  assert.deepEqual(out, { committed: false, duplicate: true });
  assert.match(said(w2).at(-1), /^Nothing committed: `docs\/charger-tests\/bench-100w\/charger\.json` already holds these lists and facts/);
  assert.equal(gitIn(r.origin, ["rev-parse", "main"]), head, "no commit");
  assert.ok(!w2.calls.some((c) => c[0] === "PATCH" || c[1].includes("dispatches")), "not closed, no site build");
  // already labelled: no second POST; an edit with a new fact takes the label off
  const w3 = world(r.dir, { [URL1]: Buffer.from(JSON.stringify(again)) });
  await S.run(Object.assign(w3, { mode: "preview", event: ev("edited", {}, [S.LABEL, "duplicate"]) }));
  assert.ok(!w3.calls.some((c) => c[1].includes("/labels")));
  const ev4 = Object.assign(ev("edited", {}, [S.LABEL, "duplicate"]), {});
  ev4.issue.body = form(URL1, { notes: "now with a phone on A1" });
  const pv4 = await S.run(Object.assign(w3, { mode: "preview", event: ev4 }));
  assert.equal(pv4.duplicate, false);
  assert.deepEqual(w3.calls.filter((c) => c[1].includes("/labels")), [["DELETE", "/issues/7/labels/duplicate", undefined]]);
  assert.doesNotMatch(said(w3).at(-1), /Nothing new/);
});

test("approved adds a sibling list to a published charger", async () => {
  const r = repo("sib"), b = JSON.parse(fx("bench-100w"));
  const first = Buffer.from(JSON.stringify({ format: 2, lists: [b.lists[0]] })), second = Buffer.from(JSON.stringify({ format: 2, lists: [b.lists[1]] }));
  for (const buf of [first, second]) {
    const w = world(r.dir, { [URL1]: buf }), ev = { issue: issue(form(URL1)), sender: { login: "maint" } };
    await S.run(Object.assign(w, { mode: "preview", event: Object.assign({ action: "opened" }, ev) }));
    if (buf === second) assert.match(said(w)[0], /adds list/);
    assert.equal((await S.run(Object.assign(w, { mode: "commit", event: Object.assign({ action: "labeled", label: { name: S.APPROVED } }, ev) }))).committed, true);
  }
  const pub = JSON.parse(gitIn(r.origin, ["show", "main:docs/charger-tests/bench-100w/charger.json"]));
  assert.deepEqual(pub.lists.map((e) => e.card.no), b.lists.map((e) => e.card.no));
});

test("approved refuses: a file swapped after the preview, no preview, a forged preview, no triage, another label", async () => {
  const r = repo("ref"), buf = fx("bench-100w"), head0 = gitIn(r.origin, ["rev-parse", "main"]);
  const ev = (o) => Object.assign({ action: "labeled", label: { name: S.APPROVED }, issue: issue(form(URL1)), sender: { login: "maint" } }, o);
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
  assert.match((await S.run(Object.assign(w, { mode: "commit", event: ev({ issue: issue(form(URL1), { labels: [] }) }) }))).skip, /not a charger/);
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
  const out = await S.run(Object.assign(w, { mode: "preview", event: { action: "opened", issue: issue(form(URL1)), sender: { login: "a" } } }));
  assert.equal(said(w).length, 1, "one comment, no crash");
  if (!out.preview) assert.match(said(w)[0], /cannot be published/);
});

test("a failed site dispatch still closes the issue and says so", async () => {
  const r = repo("nodispatch"), buf = fx("bench-100w"), w = world(r.dir, { [URL1]: buf }), api = w.api;
  w.api = async (m, p, b) => { if (p.includes("/dispatches")) throw new Error("403"); return api(m, p, b); };
  const ev = (action, extra) => Object.assign({ action, issue: issue(form(URL1)), sender: { login: "maint" } }, extra);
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

// ---- the form's fields and the label photo ------------------------------------------------------------------------------------
const IMG = "https://github.com/user-attachments/assets/0f1e2d3c-4b5a-4968-8776-655443322110";
const IMG2 = "https://github.com/user-attachments/assets/aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee";
const PNG = readFileSync(path.join(root, "tests/fixtures/chargers/baseus-140w/label.png"));
const JPG = Buffer.concat([Buffer.from([0xFF, 0xD8, 0xFF, 0xE0]), Buffer.alloc(60)]);

test("the form: sections by the form's own labels, _No response_ is empty, a heading twice is an error", () => {
  const b = form(URL1, { notes: "line 1\n### Not a field\nline 3", model_no: "" }).replace(/\n/g, "\r\n");
  const f = S.parseForm(b);
  assert.deepEqual(f.errors, []);
  assert.equal(f.fields.brand, "Bench");
  assert.equal(f.fields.model_no, "", "_No response_");
  assert.equal(f.fields.notes, "line 1\n### Not a field\nline 3", "an unknown heading stays in the value");
  assert.match(S.parseForm(form(URL1) + "\n\n### Brand\n\nEvil").errors[0], /two "Brand" sections/);
  for (const h of ["constructor", "toString", "__proto__", "hasOwnProperty"]) {
    const p = S.parseForm(form(URL1, { notes: "a\n### " + h + "\nb" }));
    assert.equal(p.fields.notes, "a\n### " + h + "\nb", h + " is no field");
  }
  const none = S.formFacts(S.parseForm("just a link " + URL1));
  for (const l of ["Brand: required", "Model name: required", "Ports: required"]) assert.ok(none.errors.includes(l), l);
  for (const l of ["Port tested: required", "Other ports loaded during the test: required"]) assert.ok(!none.errors.includes(l), l + ": the file's setup may hold it");
});

test("hostile input in every field: refused with the form's label, nothing written, every value inert in the comment", async () => {
  const long = (n) => "x".repeat(n + 1), ctl = "a" + String.fromCharCode(7) + "b";
  const cases = [
    [{ brand: long(40) }, /Brand: not a text of 1 to 40/], [{ brand: ctl }, /Brand: holds control characters/],
    [{ model: long(80) }, /Model name: not a text/], [{ model_no: ctl }, /Model number: holds control/], [{ version: long(60) }, /version: not a text/],
    [{ port: "x".repeat(41) }, /Port tested: not a text of 1 to 40/], [{ port: "C1" + String.fromCharCode(7) }, /Port tested: holds control/],
    [{ other_ports: "Maybe" }, /Other ports loaded during the test: not No or Yes/],
    [{ other_ports: "Yes" }, /Which other ports, and what was on them: say which/],
    [{ other_ports_what: "A1 phone" }, /given, but other ports are not marked loaded/],
    [{ cable_used: long(160) }, /Cable used: not a text/], [{ notes: long(400) }, /Notes: not a text/], [{ notes: ctl }, /Notes: holds control/],
    [{ link: "javascript:alert(1)" }, /Link: not an https link/], [{ link: "http://example.com" }, /Link: not an https link/],
    [{ link: "https://user:pw@example.com/" }, /Link: not an https link/], [{ link: "https://example.com/a\"onmouseover=x" }, /Link: not an https link/],
    [{ link: "https://localhost/" }, /Link: not an https link/],
    [{ photo: "https://evil.example/a.png" }, /Label photo: not a picture dropped into the form/],
    [{ photo: "![a](" + IMG + ") ![b](" + IMG2 + ")" }, /Label photo: one photo, not 2/],
  ];
  const r = repo("hostile");
  for (const [o, re] of cases) {
    const w = world(r.dir, { [URL1]: fx("bench-100w") });
    const out = await S.run(Object.assign(w, { mode: "preview", event: { action: "opened", issue: issue(form(URL1, o)), sender: { login: "a" } } }));
    assert.equal(out.preview, false, JSON.stringify(o));
    assert.match(said(w)[0], re, JSON.stringify(o));
  }
  // accepted values with markup stay in code spans
  const w = world(r.dir, { [URL1]: fx("bench-100w") });
  await S.run(Object.assign(w, { mode: "preview", event: { action: "opened", issue: issue(form(URL1, { brand: "@admin <img src=x>", model: "a`b [x](javascript:y)", notes: "#1 @someone\n- [ ] x" })), sender: { login: "a" } } }));
  const c = said(w)[0];
  assert.match(c, /Brand: `@admin <img src=x>`/);
  assert.match(c, /Model: `a b \[x\]\(javascript:y\)`/);
  assert.match(c, /notes `#1 @someone - \[ \] x`/);
  assert.ok(!existsSync(path.join(r.dir, "docs/charger-tests/bench-100w")), "nothing written by a preview");
});

test("a re-submission: empty fields keep the published values, a new Version makes a variant list, any other difference is refused and named", async () => {
  const r = repo("variant"), b = JSON.parse(fx("bench-100w")), one = Buffer.from(JSON.stringify({ format: 2, lists: [b.lists[0]] }));
  const ev = (o, action, extra) => Object.assign({ action, issue: issue(form(URL1, o)), sender: { login: "maint" } }, extra);
  const preview = async (o, buf = one) => { const w = world(r.dir, { [URL1]: buf }); const out = await S.run(Object.assign(w, { mode: "preview", event: ev(o, "opened") })); return [out, said(w)[0], w]; };
  const approve = async (o, buf = one) => { const [, , w] = await preview(o, buf); return S.run(Object.assign(w, { mode: "commit", event: ev(o, "labeled", { label: { name: S.APPROVED } }) })); };
  const show = () => JSON.parse(gitIn(r.origin, ["show", "main:docs/charger-tests/bench-100w/charger.json"]));
  assert.equal((await approve({ version: "V1", model_no: "B100", link: "https://example.com/b" })).committed, true);
  gitIn(r.dir, ["checkout", "-q", "main"]);
  // empty optional fields: the published values stay, nothing new
  let [out, c] = await preview({});
  assert.equal(out.duplicate, true, c);
  // a model number alone differs: refused, every difference named
  [out, c] = await preview({ model_no: "B101" });
  assert.equal(out.preview, false);
  assert.match(c, /Differs from the published charger \(Model number "B101", published "B100"\): another hardware needs a Version no published list has \(published: V1\)/);
  // the ports on the charger differ: refused
  [out, c] = await preview({ ports: "2C" });
  assert.match(c, /Ports: "2C" differs from the published "1C"/);
  // a new Version with a new model number: the same list kept apart as a variant, the charger's facts unchanged
  [out, c] = await preview({ version: "V2", model_no: "B101" });
  assert.equal(out.preview, true, c);
  assert.match(c, /Published facts: Hardware \/ firmware version `V2` differs from the published `V1`/);
  assert.match(c, /Published facts: Kept on the submitted lists as a variant \(the charger's facts unchanged\): Hardware \/ firmware version `V2`, Model number `B101`\n/);
  assert.equal((await approve({ version: "V2", model_no: "B101" })).committed, true);
  const f = show();
  assert.deepEqual(f.meta, { brand: "Bench", model: "100W", ports: "1C", version: "V1", model_no: "B100", link: "https://example.com/b" });
  assert.deepEqual(f.lists.map((e) => (e.meta || {}).variant || null), [null, { version: "V2", model_no: "B101" }]);
  // V2 again with another model number: V2 is published now, refused
  gitIn(r.dir, ["checkout", "-q", "main"]); gitIn(r.dir, ["pull", "-q", "origin", "main"]);
  [out, c] = await preview({ version: "V2", model_no: "B102" });
  assert.match(c, /published: V1, V2/);
  // the same variant again: nothing new; on another port: another list of that variant
  [out, c] = await preview({ version: "V2", model_no: "B101" });
  assert.equal(out.duplicate, true, c);
  const bare = structuredClone(b.lists[0]); delete bare.meta;   // a file without its own setup: the form's port fills it
  assert.equal((await approve({ version: "V2", model_no: "B101", port: "C2", other_ports: "No" }, Buffer.from(JSON.stringify({ format: 2, lists: [bare] })))).committed, true);
  assert.deepEqual(show().lists.map((e) => [e.meta.port, (e.meta.variant || {}).version || null]), [["C1", null], ["C1", "V2"], ["C2", "V2"]]);
});

test("a variant against a charger published without a version leaves the charger's facts as they were", async () => {
  const r = repo("variant0"), b = JSON.parse(fx("bench-100w")), one = Buffer.from(JSON.stringify({ format: 2, lists: [b.lists[0]] }));
  const go = async (o) => {
    const w = world(r.dir, { [URL1]: one }), ev = (a, x) => Object.assign({ action: a, issue: issue(form(URL1, o)), sender: { login: "m" } }, x);
    await S.run(Object.assign(w, { mode: "preview", event: ev("opened") }));
    const out = await S.run(Object.assign(w, { mode: "commit", event: ev("labeled", { label: { name: S.APPROVED } }) }));
    gitIn(r.dir, ["checkout", "-q", "main"]); gitIn(r.dir, ["pull", "-q", "origin", "main"]);
    return [out, said(w)[0]];
  };
  assert.equal((await go({ model_no: "B100" }))[0].committed, true);
  const [out, c] = await go({ version: "V2", model_no: "B101" });
  assert.equal(out.committed, true, c);
  const f = JSON.parse(gitIn(r.origin, ["show", "main:docs/charger-tests/bench-100w/charger.json"]));
  assert.deepEqual(f.meta, { brand: "Bench", model: "100W", ports: "1C", model_no: "B100" }, "no version filled in");
  assert.deepEqual(f.lists[1].meta.variant, { version: "V2", model_no: "B101" });
  assert.doesNotMatch(c, /filled in/);
});

test("the label photo: PNG / JPEG / WebP by its bytes, at most 2 MB, committed as label.<ext>; another photo later is refused", async () => {
  assert.equal(S.checkPhoto(PNG).type, "png");
  assert.equal(S.checkPhoto(JPG).type, "jpg");
  assert.equal(S.checkPhoto(Buffer.concat([Buffer.from("RIFF0000WEBP"), Buffer.alloc(8)])).type, "webp");
  assert.match(S.checkPhoto(Buffer.from("GIF89a" + "x".repeat(20))), /not a PNG, JPEG or WebP/);
  assert.match(S.checkPhoto(Buffer.from("<svg onload=alert(1)>" + "x".repeat(20))), /not a PNG/);
  assert.match(S.checkPhoto(Buffer.concat([PNG, Buffer.alloc(S.PHOTO_MAX)])), /larger than 2 MB/);
  const r = repo("photo"), ev = (body, action, extra) => Object.assign({ action, issue: issue(body), sender: { login: "maint" } }, extra);
  for (const [img, bad] of [[Buffer.from("not an image at all"), /not a PNG, JPEG or WebP/], [null, /did not download/]]) {
    const w = world(r.dir, Object.assign({ [URL1]: fx("bench-100w") }, img ? { [IMG]: img } : {}));
    assert.equal((await S.run(Object.assign(w, { mode: "preview", event: ev(form(URL1, { photo: "![label](" + IMG + ")" }), "opened") }))).preview, false);
    assert.match(said(w)[0], bad);
  }
  const publish = async (img) => {
    const w = world(r.dir, { [URL1]: fx("bench-100w"), [IMG]: img }), body = form(URL1, { photo: '<img alt="label" src="' + IMG + '">' });
    assert.equal((await S.run(Object.assign(w, { mode: "preview", event: ev(body, "opened") }))).preview, true, said(w)[0]);
    assert.match(said(w)[0], /Label photo: `(png|jpg), \d+ KB` as `label\.(png|jpg)`/);
    assert.equal((await S.run(Object.assign(w, { mode: "commit", event: ev(body, "labeled", { label: { name: S.APPROVED } }) }))).committed, true);
  };
  await publish(JPG);
  assert.deepEqual(gitIn(r.origin, ["show", "--name-only", "--format=", "main"]).split("\n").sort(), ["docs/charger-tests/bench-100w/charger.json", "docs/charger-tests/bench-100w/label.jpg"]);
  gitIn(r.dir, ["checkout", "-q", "main"]); gitIn(r.dir, ["pull", "-q", "origin", "main"]);
  const w = world(r.dir, { [URL1]: fx("bench-100w"), [IMG]: PNG });   // another photo of a published charger (Q2 a): refused
  assert.equal((await S.run(Object.assign(w, { mode: "preview", event: ev(form(URL1, { photo: "![l](" + IMG + ")" }), "opened") }))).preview, false);
  assert.match(said(w)[0], /Label photo: differs from the published one: leave it empty or edit by hand/);
  const w2 = world(r.dir, { [URL1]: fx("bench-100w"), [IMG]: JPG });   // the same photo again: nothing new
  assert.equal((await S.run(Object.assign(w2, { mode: "preview", event: ev(form(URL1, { photo: "![l](" + IMG + ")" }), "opened") }))).duplicate, true, said(w2)[0]);
});

test("the approval binds the fields and the photo: an edit after the preview is refused", async () => {
  const r = repo("bind"), body = form(URL1, { photo: "![l](" + IMG + ")" });
  const w = world(r.dir, { [URL1]: fx("bench-100w"), [IMG]: PNG });
  await S.run(Object.assign(w, { mode: "preview", event: { action: "opened", issue: issue(body), sender: { login: "m" } } }));
  for (const [b, files] of [[form(URL1, { photo: "![l](" + IMG + ")", brand: "Other" }), { [URL1]: fx("bench-100w"), [IMG]: PNG }],
                            [body, { [URL1]: fx("bench-100w"), [IMG]: JPG }]]) {
    const w2 = world(r.dir, files, w.comments.slice());
    assert.equal((await S.run(Object.assign(w2, { mode: "commit", event: { action: "labeled", label: { name: S.APPROVED }, issue: issue(b), sender: { login: "m" } } }))).committed, false);
    assert.match(said(w2)[0], /not the one the last preview showed/);
  }
});

test("the name picks the folder: a new name a new folder; the same brand + model number its published folder (issue #5)", async () => {
  const r = repo("names"), base = JSON.parse(fx("baseus-140w"));
  delete base.meta;
  // published first as "Baseus 140W", then with the real name: its own folder (a published folder is renamed by hand, git mv)
  const pub = async (f, o) => {
    const w = world(r.dir, { [URL1]: Buffer.from(JSON.stringify(f)) }), ev = { issue: issue(form(URL1, o)), sender: { login: "m" } };
    assert.equal((await S.run(Object.assign(w, { mode: "preview", event: Object.assign({ action: "opened" }, ev) }))).preview, true, said(w)[0]);
    await S.run(Object.assign(w, { mode: "commit", event: Object.assign({ action: "labeled", label: { name: S.APPROVED } }, ev) }));
    return said(w)[0];
  };
  assert.match(await pub(base, { brand: "Baseus", model: "140W" }), /docs\/charger-tests\/baseus-140w\/charger\.json`, new file/);
  const p = await pub(base, { brand: "Baseus", model: "EnerFill FH22 2C1A 140W", model_no: "E01255" });
  assert.match(p, /- Writes: `docs\/charger-tests\/baseus-enerfill-fh22-2c1a-140w\/charger\.json`, new file \(a new folder for this brand \+ model\)\n/);
  assert.doesNotMatch(p, /Warning/);
  const f = JSON.parse(gitIn(r.origin, ["show", "main:docs/charger-tests/baseus-enerfill-fh22-2c1a-140w/charger.json"]));
  assert.deepEqual(f.meta, { brand: "Baseus", model: "EnerFill FH22 2C1A 140W", ports: "1C", model_no: "E01255" });
  assert.deepEqual(JSON.parse(gitIn(r.origin, ["show", "main:docs/charger-tests/baseus-140w/charger.json"])).meta, { brand: "Baseus", model: "140W", ports: "1C" }, "the first folder stays");
  // another name with the published brand + model number: that folder, the published name kept, both said; never "#<n>" (GitHub links it)
  const onC2 = structuredClone(base); onC2.lists[0].meta = { port: "C2", other_ports: false };   // another setup: another list
  const p2 = await pub(onC2, { brand: "BASEUS", model: "FH22", model_no: "e01255" });
  assert.match(p2, /- Writes: `docs\/charger-tests\/baseus-enerfill-fh22-2c1a-140w\/charger\.json`, adds list `[0-9A-F]+` \(this brand \+ model number's folder: published as Baseus EnerFill FH22 2C1A 140W; the form said BASEUS FH22\)\n/);
  assert.doesNotMatch(p2, /Warning|#\d/);
  assert.ok(!gitIn(r.origin, ["ls-tree", "--name-only", "main", "docs/charger-tests/"]).includes("baseus-fh22\n"), "no new folder");
  const f2 = JSON.parse(gitIn(r.origin, ["show", "main:docs/charger-tests/baseus-enerfill-fh22-2c1a-140w/charger.json"]));
  assert.deepEqual(f2.meta, { brand: "Baseus", model: "EnerFill FH22 2C1A 140W", ports: "1C", model_no: "E01255" });
  assert.equal(f2.lists.length, 2);
  // the model number under another brand: refused, said
  const wb = world(r.dir, { [URL1]: Buffer.from(JSON.stringify(base)) });
  assert.equal((await S.run(Object.assign(wb, { mode: "preview", event: { action: "opened", issue: issue(form(URL1, { brand: "Acme", model: "Z", model_no: "E01255" })), sender: { login: "m" } } }))).preview, false);
  assert.match(said(wb)[0], /model number E01255 is published under another brand \(baseus-enerfill-fh22-2c1a-140w: Baseus\): check it, or edit by hand/);
  // the same folder, other spelling (Q2 a): refused, the difference named
  const w3 = world(r.dir, { [URL1]: Buffer.from(JSON.stringify(base)) });
  assert.equal((await S.run(Object.assign(w3, { mode: "preview", event: { action: "opened", issue: issue(form(URL1, { brand: "baseus", model: "EnerFill FH22 2C1A 140W" })), sender: { login: "m" } } }))).preview, false);
  assert.match(said(w3)[0], /Brand: "baseus" differs from the published "Baseus": use the published value or edit by hand/);
  const other = structuredClone(base);
  other.lists[0].card.fp = "0123ABCD"; other.lists[0].card.vid = 0x1234;
  other.lists[0].steps = other.lists[0].steps.map((s) => Object.assign({}, s, { pdo: s.pdo ? (s.pdo ^ 1) >>> 0 : 0 }));
  assert.match(await pub(other, { brand: "Acme", model: "Brick 140W" }), /docs\/charger-tests\/acme-brick-140w\/charger\.json`, new file/);
});

test("the issue form and the parser agree: every label and id, the port as text, No / Yes as text", () => {
  const yml = readFileSync(path.join(root, ".github/ISSUE_TEMPLATE/add-charger.yml"), "utf8");
  const fields = [...yml.matchAll(/^ {4}id: (\w+)\n {4}attributes:\n {6}label: (.+)$/gm)].map((m) => [m[1], m[2].trim()]);
  assert.deepEqual(fields, S.FORM, "add-charger.yml ids and labels are tools/charger_submission.mjs FORM, in order");
  const opts = (id) => yml.split(/\n  - type: /).find((b) => b.includes("id: " + id + "\n")).match(/^ {8}- (.+)$/gm).map((l) => l.replace(/^ {8}- /, ""));
  assert.ok(yml.split(/\n  - type: /).some((b) => /^input\n {4}id: port\n/.test(b)), "the port tested is free text");
  assert.deepEqual(opts("other_ports"), ['"No"', '"Yes"'], "quoted: YAML would read No / Yes as booleans");
  assert.ok(fields.some(([id]) => id === "cable_used"), "the Publish prefill's field");
});

// Issue #4 (2026-12-09): the charger test's run file (the dashboard's Download JSON, k2proto decodeChargerTest's 13 keys) was attached.
// One line that names the file and says where the charger file comes from, never an "unknown key" per field.
test("another file the dashboard saves: one line that names it, no unknown-key list", async () => {
  const run = { schema: 2, run_id: 1, revision: 9, state: "done", reason: "none", total: 3, current: 3, start: 0, count: 3,
                selection: { level: "deep" }, stage: "results", evidence: { origin: "run-start" }, steps: baseus().slice(0, 3) };
  assert.equal(Object.keys(run).length, 13);
  const bb = { source: "open-k2 PD black box", slot: 0, trigger: "hard reset", age_ms_at_read: 1, bytes: 2, identity: null, link: null, events: [] };
  const cases = [[run, /^This is the charger test's run log \(Save run log\), not the charger file: open the card in the Charger library/],
                 [bb, /^This is a PD black box capture, not the charger file/], [{ hello: 1 }, /^This is not a charger file \(it has no format and lists\)/],
                 [[1, 2], /^This is not a charger file: /], [null, /^This is not a charger file: /]];
  const dir = repo("wrongfile").dir;
  for (const [o, re] of cases) {
    const c = S.check(Buffer.from(JSON.stringify(o)), dir);
    assert.equal(c.ok, false);
    assert.equal(c.errors.length, 1, JSON.stringify(c.errors));
    assert.match(c.errors[0], re);
    const body = S.previewBody(c);
    assert.doesNotMatch(body, /unknown key/);
    assert.doesNotMatch(body, /Publish on the dashboard copies/);
  }
  // the form's own errors still follow the file's line
  const facts = S.formFacts(S.parseForm(""));
  const c = S.check(Buffer.from(JSON.stringify(run)), dir, facts);
  assert.match(c.errors[0], /run log/);
  assert.ok(c.errors.includes("Brand: required"));
  // a charger file with a stray key still lists it
  const stray = JSON.parse(String(fx("bench-100w"))); stray.extra = 1;
  assert.ok(S.check(Buffer.from(JSON.stringify(stray)), dir).errors.some((e) => /unknown key "extra"/.test(e)));
});

test("the form's old Ports label (issue #4) still parses; both labels at once is an error", () => {
  const old = form(URL1).replace("### Ports\n", "### Ports on the charger\n");
  assert.ok(old.includes("### Ports on the charger\n"));
  const p = S.parseForm(old);
  assert.deepEqual(p.errors, []);
  assert.equal(p.fields.ports, S.parseForm(form(URL1)).fields.ports);
  assert.ok(p.fields.ports);
  assert.match(S.parseForm(form(URL1) + "\n\n### Ports on the charger\n\n1C").errors[0], /two "Ports on the charger" sections/);
});

test("issue #4 replayed: the old form layout with the run file attached gets the one line, nothing else about the file", async () => {
  const r = repo("issue4"), run = { schema: 2, run_id: 1, revision: 9, state: "done", reason: "none", total: 3, current: 3, start: 0, count: 3,
                                     selection: { level: "deep" }, stage: "results", evidence: { origin: "run-start" }, steps: baseus().slice(0, 3) };
  const old = [["Charger file", "[k2-charger-test-run1.json](" + URL1 + ")"], ["Brand", "Bench"], ["Model name", "100W"], ["Ports on the charger", "1C"],
               ["Model number", "_No response_"], ["Hardware / firmware version", "_No response_"], ["Port tested", "C1"],
               ["Other ports loaded during the test", "No"], ["Which other ports, and what was on them", "_No response_"], ["Cable used", "_No response_"],
               ["Link", "_No response_"], ["Label photo", "_No response_"], ["Notes", "_No response_"]].map(([l, v]) => "### " + l + "\n\n" + v).join("\n\n");
  const w = world(r.dir, { [URL1]: Buffer.from(JSON.stringify(run, null, 2)) });
  const out = await S.run(Object.assign(w, { mode: "preview", event: { action: "opened", issue: issue(old), sender: { login: "a" } } }));
  assert.equal(out.preview, false);
  const c = said(w)[0];
  assert.match(c, /charger test's run log \(Save run log\)/);
  assert.doesNotMatch(c, /unknown key|required|Publish on the dashboard copies/);
  assert.equal((c.match(/^- /gm) || []).length, 1, c);
});

// User 2026-12-09: the file's list setup is not typed twice. A blank field takes the file's value; a differing one is an error naming both.
test("form setup fields: blank takes the file's, a different one is an error naming both, missing in both is required", async () => {
  const r = repo("setupform"), b = JSON.parse(fx("bench-100w")), one = { format: 2, lists: [b.lists[0]] };   // card 3: C1, other ports idle
  const pv = async (o, f = one) => { const w = world(r.dir, { [URL1]: Buffer.from(JSON.stringify(f)) });
    const out = await S.run(Object.assign(w, { mode: "preview", event: { action: "opened", issue: issue(form(URL1, o)), sender: { login: "a" } } })); return [out, said(w)[0]]; };
  let [out, c] = await pv({ other_ports: "" });
  assert.equal(out.preview, true, c);
  assert.match(c, /Setup of card 3 `[0-9A-F]+`: port `C1`, other ports idle/);
  [out, c] = await pv({ other_ports: "None" });
  assert.equal(out.preview, true, "an untouched optional dropdown is blank: " + c);
  [out, c] = await pv({ port: "C1", other_ports: "No" });
  assert.equal(out.preview, true, "the same values: fine");
  [out, c] = await pv({ port: "A1", other_ports: "Yes", other_ports_what: "phone" });
  assert.equal(out.preview, false);
  assert.match(c, /Port tested: the form says "A1", the file's card 3 says "C1": make them the same, or leave the field blank/);
  assert.match(c, /Other ports loaded during the test: the form says "Yes", the file's card 3 says "No"/);
  const bare = structuredClone(b.lists[0]); delete bare.meta;
  [out, c] = await pv({ other_ports: "" }, { format: 2, lists: [bare] });
  assert.match(c, /Port tested: required \(the file's card 3 has none\)/);
  assert.match(c, /Other ports loaded during the test: required \(the file's card 3 has none\)/);
});

test("the raw records in the form's field (Publish's link): previewed as the rebuilt file; damaged ones are one error", async () => {
  const F2 = require("../tools/web/chargerfile.js"), P2 = require("../tools/web/k2proto.js"), r = repo("packed");
  const real = JSON.parse(readFileSync(path.join(root, "tests/fixtures/k2raw_card1_140w.json"), "utf8"));
  const link = { call: async (cmd, p) => { const x = real.answers[cmd + ":" + Buffer.from(p || []).toString("hex")];
    if (!x) { if (cmd === P2.CMD.PD_SPEC) return { payload: new Uint8Array([0, 0, 0, 0, 0]) }; throw new Error("not recorded"); }
    if (x.err !== undefined) throw new P2.RemoteError(x.err, cmd); return { payload: Uint8Array.from(Buffer.from(x.ans, "hex")) }; } };
  const c = await F2.capture(new P2.K2Remote(link), 1, { pdspec: "auto", today: "2026-12-09" });
  c.entry.meta = { port: "C1", other_ports: false };
  const pack = await F2.packRaw(c.records, c.entry, 1);
  let w = world(r.dir, {});
  let out = await S.run(Object.assign(w, { mode: "preview", event: { action: "opened", issue: issue(form(pack, { brand: "Baseus", model: "140W", ports: "2C1A" })), sender: { login: "a" } } }));
  assert.equal(out.preview, true, said(w)[0]);
  assert.match(said(w)[0], /File sha256: `/);
  w = world(r.dir, {});
  out = await S.run(Object.assign(w, { mode: "preview", event: { action: "opened", issue: issue(form(pack.slice(0, -40))), sender: { login: "a" } } }));
  assert.equal(out.preview, false);
  assert.match(said(w)[0], /charger records in the form are cut or damaged/);
  assert.doesNotMatch(said(w)[0], /Publish on the dashboard copies/);
});
