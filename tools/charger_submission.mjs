#!/usr/bin/env node
// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The charger-submission workflow (.github/workflows/charger-submission.yml): an "Add charger" issue carries a charger file the
// dashboard's Publish button saved. Opened or edited: validate it and comment a preview (or the errors), never commit. Labelled
// "approved" by a maintainer: re-validate the same file (its sha256 must be the one the newest preview names), merge it into
// docs/charger-tests/<slug>/charger.json on the latest main, push, comment the commit, close the issue and start pages.yml.
// The form's fields (brand, model, port, cable...: what the K2 cannot know) go into the file (chargerfile.js applyMeta: the charger's
// meta from the newest approved submission, the list fields to the lists it brings); a label photo (a GitHub image upload, PNG /
// JPEG / WebP by its bytes, at most 2 MB) is stored as label.<ext> beside it. The preview's sha256 covers the file, the fields and
// the photo, so an edit after the preview needs a new one. A submission that brings nothing new (the published lists and facts,
// export dates aside) is labelled "duplicate" by its preview (an edit that brings something removes it); its approval commits
// nothing and leaves the issue open. Against a published charger the form's facts never clear one: an empty field keeps the old
// value, a published empty field is filled, a new Version with a differing model number / link goes on the lists as a variant;
// another brand / model spelling, port count or label photo is refused. The preview names every difference.
// The issue text and the file are untrusted: read from $GITHUB_EVENT_PATH, never passed to a shell, every value in a comment sits
// in a code span. Usage: node tools/charger_submission.mjs preview|commit
import { createRequire } from "node:module";
import { createHash } from "node:crypto";
import { inflateRawSync } from "node:zlib";
import { execFile } from "node:child_process";
import { readFileSync, writeFileSync, mkdirSync, existsSync, readdirSync } from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const require = createRequire(import.meta.url);
const F = require("./web/chargerfile.js");
const R = require("./web/k2report.js");

export const LABEL = "charger-submission", APPROVED = "approved", DUPLICATE = "duplicate", MAX_BYTES = 512 * 1024, BOT = "github-actions[bot]";
export const PHOTO_MAX = F.PHOTO_MAX;
const MARK = "<!-- k2-charger-preview ", DATA = "docs/charger-tests", SITE = "https://yarost12.github.io/open-k2-firmware/chargers/";

// The attachment links in an issue body: the current form (github.com/user-attachments/files/<id>/<name>) and the older
// one (github.com/<owner>/<repo>/files/<id>/<name>, this repo only).
export function attachments(body, repo) {
  const re = /https:\/\/github\.com\/(?:user-attachments\/files|([A-Za-z0-9_.-]+\/[A-Za-z0-9_.-]+)\/files)\/\d+\/[^\s)\]"'<>]+/g;
  const out = [];
  for (const m of String(body || "").slice(0, 65536).matchAll(re)) {
    if (m[1] && m[1].toLowerCase() !== String(repo).toLowerCase()) continue;
    if (!out.includes(m[0])) out.push(m[0]);
  }
  return out;
}

// The Charger file field's pasted text (Publish copies it inside a json code block; bare text works too), or null when it holds no pasted file
// (a dropped .json attachment, or nothing).
export function pasted(field) {
  const s = unfence(field);
  return s.startsWith("{") ? Buffer.from(s, "utf8") : null;
}
const unfence = (field) => String(field || "").trim().replace(/^```[\w-]*[ \t]*\r?\n([\s\S]*?)\r?\n?```$/, "$1").trim();
// The field's file: pasted text, or the K2's raw records Publish put into the form's link (chargerfile.js packRaw: a "k2-charger-raw
// v1 deflate" line, then the deflated records in base64url), rebuilt by the dashboard's own read() (chargerfile.js rebuild) into the
// file Publish saves. Records that do not rebuild throw one error that says so.
export async function pastedFile(field) {
  const s = unfence(field);
  if (!s.startsWith(F.RAW_HEAD)) return pasted(field);
  const b64 = s.slice(F.RAW_HEAD.length).replace(/\s+/g, "");
  if (!b64 || !/^[A-Za-z0-9_-]+$/.test(b64)) throw new Error(BAD_PACK);
  let file;
  try { file = await F.rebuild(new Uint8Array(inflateRawSync(Buffer.from(b64, "base64url"), { maxOutputLength: MAX_BYTES }))); }
  catch (e) { throw new Error(BAD_PACK); }
  return Buffer.from(JSON.stringify(file), "utf8");
}
const BAD_PACK = "the charger records in the form are cut or damaged: press Publish on the dashboard again, or paste the file's text";

// ---- the issue form (.github/ISSUE_TEMPLATE/add-charger.yml): GitHub writes each field as "### <label>", a blank line, the value;
// an empty optional field reads "_No response_" -----------------------------------------------------------------------------------
export const FORM = [["file", "Charger file"], ["brand", "Brand"], ["model", "Model name"], ["model_no", "Model number"], ["ports", "Ports"],
  ["version", "Hardware / firmware version"], ["port", "Port tested"], ["other_ports", "Other ports loaded during the test"],
  ["other_ports_what", "Which other ports, and what was on them"], ["cable_used", "Cable used"], ["link", "Link"], ["photo", "Label photo"],
  ["notes", "Notes"]];
const LABEL_OF = Object.fromEntries(FORM), ID_OF = new Map(FORM.map(([k, l]) => [l, k]));   // a Map: "### constructor" is no field
ID_OF.set("Ports on the charger", "ports");   // the label before 2026-12-09: issues filed with it still parse
// {fields: {id: value}, errors}. Only the form's own headings split; a heading twice is an error, never a silent pick.
export function parseForm(body) {
  const fields = {}, errors = [];
  let at = null, buf = [];
  const close = () => { if (at) fields[at] = buf.join("\n").trim().replace(/^_No response_$/, ""); };
  for (const line of String(body || "").slice(0, 65536).split(/\r?\n/)) {
    const m = /^###\s+(.+?)\s*$/.exec(line), id = m && ID_OF.get(m[1]);
    if (!id) { if (at) buf.push(line); continue; }
    close();
    if (Object.prototype.hasOwnProperty.call(fields, id)) { errors.push("the form has two " + JSON.stringify(m[1]) + " sections"); at = null; continue; }
    at = id; buf = [];
  }
  close();
  return { fields, errors };
}
const IMAGE = /https:\/\/github\.com\/user-attachments\/assets\/[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}/g;
// The form's fields as the file's facts: {meta, listMeta, photo (the image URL or null), errors}; messages name the form's labels.
export function formFacts(form) {
  const f = form.fields, errors = form.errors.slice();
  for (const k of ["brand", "model", "ports"]) if (!f[k]) errors.push(LABEL_OF[k] + ": required");
  const other = f.other_ports === "None" ? "" : f.other_ports;   // an optional dropdown left alone: the file's own setup says it
  if (other && other !== "No" && other !== "Yes") errors.push(LABEL_OF.other_ports + ": not No or Yes");
  const meta = { brand: f.brand, model: f.model, ports: F.portsNorm(f.ports), model_no: f.model_no, version: f.version, link: f.link };
  const listMeta = { port: f.port, other_ports: other === "Yes" ? true : other === "No" ? false : undefined, other_ports_what: f.other_ports_what,
                     cable_used: f.cable_used, notes: f.notes };
  const imgs = [...new Set(String(f.photo || "").match(IMAGE) || [])];
  if (imgs.length > 1) errors.push(LABEL_OF.photo + ": one photo, not " + imgs.length);
  else if (f.photo && !imgs.length) errors.push(LABEL_OF.photo + ": not a picture dropped into the form (a github.com/user-attachments image)");
  // the file's rules (chargerfile.js metaErrors) on the fields alone, said with the form's labels
  const probe = F.applyMeta({ format: 2, lists: [{ card: { fp: "00000000" } }] }, meta, listMeta, true);
  if (!probe.meta) probe.meta = {};
  for (const e of F.metaErrors(probe)) {
    if (/brand and model are needed/.test(e)) continue;   // said above as "required"
    const m = /^(?:file\.meta|lists\[0\]\.meta)\.(\w+): (.*)$/.exec(e);
    errors.push(m ? (LABEL_OF[m[1]] || m[1]) + ": " + m[2] : e);
  }
  return { meta, listMeta, photo: imgs[0] || null, errors };
}

// A value in a comment: one line, no backticks, cut, inside a code span (no Markdown, HTML, @mention or #ref is live there).
export function code(v, n = 80) {
  const s = String(v === null || v === undefined ? "" : v).replace(/[\x00-\x1f\x7f`]/g, " ").trim();
  return "`" + (s.length > n ? s.slice(0, n) + "..." : s || " ") + "`";
}

const clone = (v) => JSON.parse(JSON.stringify(v));   // K2Report annotates the objects it draws
function tally(t, unit) {
  const n = t ? t.pass || 0 : 0;
  return t ? n + " " + unit + (n === 1 ? "" : "s") + " pass, " + (t.fail || 0) + " fail, " + (t.skip || 0) + " skip" : "not run";
}
function cableText(c) {
  if (!c || !c.kind) return "unknown";
  const f = [c.kind];
  if (c.name) f.push(c.name);
  if (c.max_voltage_v) f.push(c.max_voltage_v + "V " + c.max_current_a + "A");
  return f.join(", ");
}

const hash = (b) => createHash("sha256").update(b).digest("hex");
// What the approval binds: the file, the form's facts and the photo (a field edited after the preview changes it).
export function submissionSha(fileSha, facts, photo) {
  return hash(fileSha + "\n" + JSON.stringify(facts ? { meta: facts.meta, listMeta: facts.listMeta } : null) + "\n" + (photo ? photo.sha : ""));
}
// A downloaded photo: {buf, type, sha} or an error message.
export function checkPhoto(buf) {
  if (buf.length > PHOTO_MAX) return "the label photo is larger than " + (PHOTO_MAX >> 20) + " MB";
  const type = F.photoType(buf);
  return type ? { buf, type, sha: hash(buf) } : "the label photo is not a PNG, JPEG or WebP image";
}

// Another file the dashboard saves, attached by mistake (issue #4: the charger test's run file): one line that says which and what to
// attach instead, not an "unknown key" per field. null for anything shaped like a charger file (format or lists): validate() says the rest.
const PUBLISH_HOW = "open the card in the Charger library (or the finished run on the Charger test page) and press Publish: it copies the charger file and opens this form.";
const NOT_JSON = "This is not a charger file (not JSON): " + PUBLISH_HOW;
export function wrongFile(sub) {
  if (!sub || typeof sub !== "object" || Array.isArray(sub)) return "This is not a charger file: " + PUBLISH_HOW;
  if ("format" in sub || "lists" in sub) return null;
  if ("run_id" in sub && "steps" in sub) return "This is the charger test's run log (Save run log), not the charger file: " + PUBLISH_HOW;
  if (sub.source === "open-k2 PD black box") return "This is a PD black box capture, not the charger file: " + PUBLISH_HOW;
  return "This is not a charger file (it has no format and lists): " + PUBLISH_HOW;
}

// The submission, checked and merged against the file in root (no write): {ok, slug, sha (the submission's), fileSha, file,
// actions, sub, photo} or {ok: false, errors}. facts: formFacts(...) or null (the file alone); photo: checkPhoto(...) or null.
export function check(buf, root, facts = null, photo = null) {
  const fileSha = hash(buf), sha = submissionSha(fileSha, facts, photo);
  const pre = facts ? facts.errors : [];   // the form's errors and the file's, said together
  let sub;
  try { sub = JSON.parse(buf.toString("utf8")); } catch (e) { return { ok: false, sha, wrong: true, errors: [NOT_JSON].concat(pre) }; }
  const wrong = wrongFile(sub);
  if (wrong) return { ok: false, sha, wrong: true, errors: [wrong].concat(pre) };
  const errors = pre.concat(F.validate(sub), F.importedErrors(sub));   // an imported list is committed by hand only
  if (errors.length) return { ok: false, sha, errors };
  // the charger's facts from the form; the list facts fill only what a list lacks (the dashboard's Publish asks each list's setup)
  if (facts) sub = F.applyMeta(sub, facts.meta, null, true);
  try { return merged(sub, sha, root, facts, photo, fileSha); } catch (e) { return { ok: false, sha, errors: ["the file cannot be read: " + e.message] }; }
}
function merged(sub, sha, root, facts, photo, fileSha) {
  const base = F.baseOf(sub);
  if (!F.SLUG.test(base) || base.length > 60) return { ok: false, sha, errors: ["no usable folder name from the card title"] };
  const read = (s) => {
    const p = path.join(root, DATA, s, F.FILE);
    if (!existsSync(p)) return null;
    try { return JSON.parse(readFileSync(p, "utf8")); } catch (e) { throw new Error(DATA + "/" + s + " is not readable JSON"); }
  };
  // the brand + model's folder (user 2026-12-08: the name decides, never the PDO list); a file without a name: the card title's
  const dir = path.join(root, DATA), all = existsSync(dir) ? readdirSync(dir).filter((s) => F.SLUG.test(s)).sort() : [];
  const named = !!(sub.meta && sub.meta.brand && sub.meta.model);
  let at;
  try { at = F.place(sub.lists[0], base, read, all, sub.meta); } catch (e) { if (!e.refused) throw e; return { ok: false, sha, errors: [e.message] }; }
  const slug = at.slug, dest = path.join(root, DATA, slug, F.FILE);
  const oldPhoto0 = at.old && at.old.meta && at.old.meta.photo;
  const oldPhotoBuf = oldPhoto0 && existsSync(path.join(root, DATA, slug, oldPhoto0)) ? readFileSync(path.join(root, DATA, slug, oldPhoto0)) : null;
  // a re-submission against the published charger's facts (Q2 a): empty fields keep the old values, a published empty field is filled,
  // a differing version / model number / link goes on the lists as a variant when the version is new, anything else is refused
  // placed by brand + model number (another name for a published charger): the published name wins, the preview says both
  if (at.published && facts) facts = Object.assign({}, facts, { meta: Object.assign({}, facts.meta, at.published) });
  const pd = at.old && facts ? publishedDiff(at.old, facts.meta, photo, oldPhotoBuf) : null;
  if (pd && pd.errors.length) return { ok: false, sha, errors: pd.errors };
  if (pd && pd.variant) sub.lists.forEach((e) => { e.meta = Object.assign({}, e.meta || {}, { variant: pd.variant }); });
  // each list's setup: its own (the dashboard asks it), the form filling what it lacks; a list still without one takes its list's in
  // the folder. Another setup is another list (Q1 b).
  let unused = [];
  if (facts) { const fl = F.fillListMeta(sub, facts.listMeta); sub = fl.file; unused = fl.unused; }
  sub.lists.forEach((e) => F.inheritSetup(e, at.old));
  // a form value that differs from the file's is the user's to settle (user 2026-12-09: no silent pick); a blank one took the file's
  const setupErrs = unused.map((u) => LABEL_OF[u.field] + ": the form says " + JSON.stringify(formWord(u.field, u.form)) + ", the file's card " +
    sub.lists[u.list].card.no + " says " + JSON.stringify(u.kept === null ? "nothing" : formWord(u.field, u.kept)) + ": make them the same, or leave the field blank");
  if (facts) sub.lists.forEach((e) => {
    const m = e.meta || {};
    if (!m.port) setupErrs.push(LABEL_OF.port + ": required (the file's card " + e.card.no + " has none)");
    if (typeof m.other_ports !== "boolean") setupErrs.push(LABEL_OF.other_ports + ": required (the file's card " + e.card.no + " has none)");
  });
  if (setupErrs.length) return { ok: false, sha, errors: setupErrs };
  unused = [];
  let file = at.old;
  const actions = [];
  try {
    for (const e of JSON.parse(JSON.stringify(sub.lists))) { const r = F.merge(e, file, false, named); file = r.file; actions.push(r.action); }
  } catch (e) {
    if (!e.refused) throw e;
    return { ok: false, sha, errors: [DATA + "/" + slug + ": " + e.message] };
  }
  const clash = F.setupClashes(file, sub.lists.map((e) => F.fpHex(e.card.fp)));
  if (clash.length) return { ok: false, sha, errors: clash.map((x) => DATA + "/" + slug + ": " + x) };
  const oldPhoto = file.meta && file.meta.photo, oldName = at.old && at.old.meta ? at.old.meta.brand + " " + at.old.meta.model : null;
  if (pd) file = Object.assign({}, file, { meta: Object.assign({}, pd.meta, photo && !pd.meta.photo ? { photo: "label." + photo.type } : {}) });
  else if (facts) file = F.applyMeta(file, Object.assign({}, facts.meta, photo ? { photo: "label." + photo.type } : {}), null, true);
  const errs = F.validate(file).concat(facts ? F.submitErrors(file) : []);
  if (errs.length) return { ok: false, sha, errors: errs.map((x) => "merged file: " + x) };
  // nothing new (user 2026-12-08): the published file again, the export dates aside, and no other label photo
  const canon = (v) => (Array.isArray(v) ? v.map(canon) : v && typeof v === "object" ? Object.fromEntries(Object.keys(v).sort().map((k) => [k, canon(v[k])])) : v);
  const bare = (f) => JSON.stringify(canon(Object.assign({}, f, { lists: f.lists.map((e) => Object.assign({}, e, { exported: null })) })));
  const nothing = !!at.old && bare(file) === bare(at.old) && (!photo || (oldPhotoBuf !== null && hash(oldPhotoBuf) === photo.sha));
  let row;
  try { const p = clone(file); R.chargerRow(p); R.chargerHtml(p, {}); row = R.chargerRow(clone(sub)); }
  catch (e) { return { ok: false, sha, errors: ["the chargers page cannot draw it: " + e.message] }; }
  return { ok: true, sha, fileSha, slug, base, nothing, unused, diff: pd ? pd.lines : [], why: at.why, warn: at.warn, oldName, dest, file, actions, sub, row, facts, photo,
           dropPhoto: photo && oldPhoto && oldPhoto !== "label." + photo.type ? oldPhoto : null };
}

// The form's charger facts against the published file's: {meta (the published, its empty fields filled), variant (or null), lines (every
// difference in words), errors}. Brand and model spelling, ports and the label photo must match (or the published one be empty); a
// differing version / model number / link becomes this submission's variant when its Version is one no published list has.
const NAMES = { brand: "Brand", model: "Model name", ports: "Ports", model_no: "Model number", version: "Hardware / firmware version", link: "Link" };
function publishedDiff(old, form, photo, oldPhotoBuf) {
  const om = old.meta || {}, fm = Object.fromEntries(Object.entries(form || {}).filter(([, v]) => v !== undefined && v !== null && v !== ""));
  const meta = Object.assign({}, om), lines = [], errors = [], vary = {}, fills = [];
  for (const k of ["brand", "model", "ports", "model_no", "version", "link"]) {
    if (fm[k] === undefined) continue;
    if (om[k] === undefined) { meta[k] = fm[k]; if (Object.keys(om).length) fills.push([k, NAMES[k] + " " + code(fm[k]) + ": the published charger has none, filled in"]); continue; }
    if (fm[k] === om[k]) continue;
    if (F.VARIANT.includes(k)) { vary[k] = [fm[k], om[k]]; lines.push(NAMES[k] + " " + code(fm[k]) + " differs from the published " + code(om[k])); continue; }
    lines.push(NAMES[k] + " " + code(fm[k]) + " differs from the published " + code(om[k]));
    errors.push(NAMES[k] + ": " + JSON.stringify(fm[k]) + " differs from the published " + JSON.stringify(om[k]) + ": use the published value or edit by hand");
  }
  if (photo && oldPhotoBuf && hash(oldPhotoBuf) !== photo.sha) {
    lines.push("Label photo differs from the published one");
    errors.push("Label photo: differs from the published one: leave it empty or edit by hand");
  }
  let variant = null;
  if (Object.keys(vary).length) {
    const versions = [om.version].concat((old.lists || []).map((e) => e.meta && e.meta.variant && e.meta.variant.version)).filter(Boolean);
    const want = {};
    for (const k of F.VARIANT) if (vary[k] !== undefined || (k === "version" && fm.version)) want[k] = fm[k];
    const same = (old.lists || []).map((e) => e.meta && e.meta.variant).filter((v) => v && JSON.stringify(F.VARIANT.map((k) => v[k])) === JSON.stringify(F.VARIANT.map((k) => want[k])))[0];
    if (same || (fm.version && !versions.includes(fm.version))) {   // a published variant again (another list, a refresh), or a new one
      variant = Object.assign({}, same || want);
      for (const k of F.VARIANT) if (om[k] === undefined) delete meta[k]; else meta[k] = om[k];   // the charger's own facts unchanged
      lines.push("Kept on the submitted lists as a variant (the charger's facts unchanged): " + Object.entries(variant).map(([k, v]) => NAMES[k] + " " + code(v)).join(", "));
    } else {
      errors.push("Differs from the published charger (" + Object.keys(vary).map((k) => NAMES[k] + " " + JSON.stringify(vary[k][0]) + ", published " + JSON.stringify(vary[k][1])).join("; ") +
                  "): another hardware needs a Version no published list has" +
                  (versions.length ? " (published: " + versions.join(", ") + ")" : "") + "; else leave the field empty or edit by hand");
    }
  }
  fills.forEach(([k, l]) => { if (!variant || !F.VARIANT.includes(k)) lines.unshift(l); });
  return { meta, variant, lines, errors };
}

// The charger's Discover Identity in one line: "2B01:0020 XID 291 bcd 0100 power brick", or its outcome; older files have none.
function identText(i) {
  if (!i) return "not recorded (older firmware)";
  if (i.outcome !== "ack") return i.outcome;
  if (i.vid === null) return "ack, no VDOs";
  const h = (v) => v.toString(16).toUpperCase().padStart(4, "0");
  return [h(i.vid) + (i.pid !== null ? ":" + h(i.pid) : ""), i.xid !== null ? (i.xid ? "XID " + i.xid : "no XID") : "",
          i.bcd !== null ? "bcd " + h(i.bcd) : "", i.dfp || i.ufp || ""].filter(Boolean).join(" ");
}

const formWord = (k, v) => (k === "other_ports" && typeof v === "boolean" ? (v ? "Yes" : "No") : v);
const FIELD = { port: "Port tested", other_ports: "Other ports loaded", other_ports_what: "Which other ports", cable_used: "Cable used", notes: "Notes" };
function setupText(m) {
  m = m || {};
  return [m.port ? "port " + code(m.port) : "port not given", m.other_ports === true ? "other ports loaded, " + code(m.other_ports_what) : m.other_ports === false ? "other ports idle" : "other ports not given",
          "cable " + (m.cable_used ? code(m.cable_used, 160) : "not given"), "notes " + (m.notes ? code(m.notes, 400) : "none")].join(", ");
}
export function previewBody(c) {
  if (!c.ok) {
    return MARK + "error -->\n**The charger file cannot be published.**\n\n" + c.errors.slice(0, 20).map((e) => "- " + code(e, 300)).join("\n") +
      (c.wrong ? "\n\nEdit the issue to replace the file." : "\n\nPublish on the dashboard copies the charger file: paste it into the Charger file box (edit the issue to replace it).");
  }
  const row = c.row, e0 = c.sub.lists[0], m = (c.facts && c.facts.meta) || {};
  const opt = (v, n) => (v ? code(v, n) : "none");
  const facts = c.facts ? [
    "Brand: " + code(m.brand), "Model: " + code(m.model), "Ports: " + code(m.ports), "Model number: " + opt(m.model_no), "Version: " + opt(m.version), "Link: " + opt(m.link, 200),
    "Label photo: " + (c.photo ? code(c.photo.type + ", " + Math.round(c.photo.buf.length / 1024) + " KB") + " as " + code("label." + c.photo.type) + ", sha256 " + code(c.photo.sha, 64) : "none"),
  ] : [];
  if (c.nothing) {
    return MARK + "sha256=" + c.sha + " -->\n**Nothing new: already published.** " + code(DATA + "/" + c.slug + "/" + F.FILE) + " holds these lists and facts" +
      " (only the export dates differ, if anything): " + SITE + "?c=" + c.slug + "\n\nLabelled " + code(DUPLICATE) + "; approving it commits nothing. Edit the issue" +
      " (another list, a changed fact) for a new preview.";
  }
  const act = c.actions.map((a) => (a.kind === "new" ? "new file" : (a.kind === "add" ? "adds list " : "replaces list ") + code(a.fp))).join("; ");
  return MARK + "sha256=" + c.sha + " -->\n**Charger file preview**\n\n" + [
    "Charger: " + code(row.name),
    ...facts,
    ...c.sub.lists.map((e) => "Setup of card " + e.card.no + " " + code(F.fpHex(e.card.fp)) + ": " + setupText(e.meta)),
    "VID:PID: " + code(row.id || "unknown"),
    "Lists: " + c.sub.lists.length + " (" + c.sub.lists.map((e) => code((e.card.list ? e.card.list.cls + " " + e.card.list.w + "W " : "") + F.fpHex(e.card.fp))).join(", ") + ")",
    "PD revision: " + code(row.rev || "unknown"),
    "Max offer: " + code(row.w ? row.w + " W" : "unknown"),
    "Charger test: " + code(tally(row.test, "step")),
    "PD Spec: " + code(tally(row.spec, "check")),
    "Firmware: " + code(row.fw || "unknown"),
    "Cable seen: " + code(cableText(e0.card.cable_seen)),
    "Exported: " + code(row.exported),
    "Charger identity: " + code(identText(e0.card.identity)),
    "Writes: " + code(DATA + "/" + c.slug + "/" + F.FILE) + (c.photo ? " and " + code("label." + c.photo.type) : "") + ", " + act + " (" + c.why.replace("; given as ", "; the form said ") + ")",
    ...(c.warn ? ["Warning: " + code(c.warn)] : []),
    ...(c.diff || []).map((l) => "Published facts: " + l),
    "File sha256: " + code(c.fileSha || c.sha, 64),
  ].map((l) => "- " + l).join("\n") + "\n\nA maintainer publishes it by adding the " + code(APPROVED) + " label.";
}

// The newest preview the workflow itself wrote: its sha256, or null (none yet, or the newest says the file is bad).
export function approvedSha(comments) {
  const own = comments.filter((c) => c.user && c.user.login === BOT && c.user.type === "Bot" && String(c.body || "").startsWith(MARK) &&
                                   !String(c.body).startsWith(MARK + "refused"));   // a refusal says nothing about the file
  if (!own.length) return null;
  const m = /^<!-- k2-charger-preview sha256=([0-9a-f]{64}) -->/.exec(own[own.length - 1].body);
  return m ? m[1] : null;
}

// ---- the world: GitHub's REST API, the attachment download, git ---------------------------------------------------------------
export function github(token, repo) {
  return async (method, p, body) => {
    const r = await fetch("https://api.github.com/repos/" + repo + p, {
      method, body: body ? JSON.stringify(body) : undefined,
      headers: { authorization: "Bearer " + token, accept: "application/vnd.github+json", "x-github-api-version": "2022-11-28",
                 "content-type": "application/json", "user-agent": "k2-charger-submission" } });
    if (!r.ok) throw new Error(method + " " + p + ": " + r.status);
    return r.status === 204 ? null : r.json();
  };
}
// No token: an attachment of a public repo needs none, and the redirect leaves github.com.
export async function download(url, cap = MAX_BYTES) {
  const ac = new AbortController(), t = setTimeout(() => ac.abort(), 30000);
  try {
    const r = await fetch(url, { redirect: "follow", signal: ac.signal, headers: { "user-agent": "k2-charger-submission" } });
    if (!r.ok) throw new Error("the attachment did not download (" + r.status + ")");
    const parts = [];
    let n = 0;
    for await (const chunk of r.body) {
      n += chunk.length;
      if (n > cap) { ac.abort(); throw new Error("the attachment is larger than " + (cap >> 10) + " KB"); }
      parts.push(Buffer.from(chunk));
    }
    return Buffer.concat(parts);
  } finally { clearTimeout(t); }
}
export function git(root) {
  return (args) => new Promise((res, rej) => execFile("git", args, { cwd: root, maxBuffer: 1 << 20 },
    (e, out, err) => (e ? rej(new Error("git " + args[0] + ": " + String(err || e.message).trim())) : res(String(out).trim()))));
}

async function allComments(api, no) {
  const out = [];
  for (let page = 1; page <= 20; page++) {
    const a = await api("GET", "/issues/" + no + "/comments?per_page=100&page=" + page);
    out.push(...a);
    if (a.length < 100) break;
  }
  return out;
}

// One event. w: {event, mode: "preview"|"commit", repo, root, api, download, git}; returns what it did (the tests read it).
export async function run(w) {
  const ev = w.event, issue = ev.issue;
  if (!issue || issue.pull_request) return { skip: "not an issue" };
  const labels = (issue.labels || []).map((l) => (typeof l === "string" ? l : l.name));
  if (!labels.includes(LABEL)) return { skip: "not a charger submission" };
  if (issue.state && issue.state !== "open") return { skip: "closed" };
  const no = issue.number, say = (body) => w.api("POST", "/issues/" + no + "/comments", { body });
  if (w.mode === "commit") {
    if (ev.action !== "labeled" || !ev.label || ev.label.name !== APPROVED) return { skip: "not the approved label" };
    // labels need triage, but a label in the new-issue URL must not count: check who added it
    const perm = await w.api("GET", "/collaborators/" + encodeURIComponent(ev.sender.login) + "/permission");
    if (!["admin", "write"].includes(perm.permission) && !["admin", "maintain", "write", "triage"].includes(perm.role_name)) return { skip: "labelled without triage" };
  } else if (ev.action !== "opened" && ev.action !== "edited") return { skip: "not opened or edited" };

  const form = parseForm(issue.body), facts = formFacts(form);
  // the file pasted into its field, else exactly one .json attachment anywhere in the issue
  let paste = null, packErr = null;
  try { paste = await pastedFile(form.fields.file); } catch (e) { packErr = e.message; }
  const urls = paste || packErr ? [] : attachments(issue.body, w.repo).filter((u) => /\.json$/i.test(u));
  let c, buf = paste, photo = null;
  if (packErr) c = { ok: false, sha: null, wrong: true, errors: [packErr] };
  else if (!paste && urls.length !== 1)
    c = { ok: false, sha: null, errors: [urls.length ? "attach one charger file, not " + urls.length : "no charger file: paste its text or attach the .json file"] };
  else {
    if (!paste) try { buf = await w.download(urls[0]); } catch (e) { c = { ok: false, sha: null, errors: [e.message] }; }
    if (buf && facts.photo && !facts.errors.length) {
      let p = null;
      try { p = checkPhoto(await w.download(facts.photo, PHOTO_MAX + 1)); } catch (e) { p = "the label photo did not download: " + e.message; }
      if (typeof p === "string") c = { ok: false, sha: null, errors: [p] }; else photo = p;
    }
    if (buf && !c) c = check(buf, w.root, facts, photo);
  }
  if (w.mode !== "commit") {
    await say(previewBody(c));
    // the duplicate label follows the newest preview: on for nothing new, off again after an edit that brings something
    const dup = !!(c.ok && c.nothing);
    if (dup && !labels.includes(DUPLICATE)) await w.api("POST", "/issues/" + no + "/labels", { labels: [DUPLICATE] });
    if (!dup && labels.includes(DUPLICATE)) await w.api("DELETE", "/issues/" + no + "/labels/" + DUPLICATE);
    return { preview: c.ok, errors: c.errors || [], duplicate: dup };
  }

  const want = approvedSha(await allComments(w.api, no));
  if (!c.ok || !want || c.sha !== want) {
    await say(MARK + "refused -->\nNot published: " + (!c.ok ? "the file does not pass the checks (see the preview)." : !want ?
      "no valid preview of this file yet." : "the charger file is not the one the last preview showed. Remove and re-add the label after the new preview."));
    return { committed: false };
  }
  // Merge on the latest main and push; a push that loses a race fetches and merges again.
  let done = null;
  for (let attempt = 0; attempt < 3 && !done; attempt++) {
    await w.git(["fetch", "--quiet", "origin", "main"]);
    await w.git(["checkout", "--quiet", "-B", "main", "origin/main"]);
    const m = check(buf, w.root, facts, photo);
    if (!m.ok) { await say(previewBody(m)); return { committed: false }; }
    if (m.nothing) {   // a duplicate: nothing to commit, the issue stays open for the maintainer
      await say("Nothing committed: " + code(DATA + "/" + m.slug + "/" + F.FILE) + " already holds these lists and facts (" + SITE + "?c=" + m.slug + ").");
      return { committed: false, duplicate: true };
    }
    const rel = DATA + "/" + m.slug + "/" + F.FILE, paths = [rel];
    mkdirSync(path.dirname(m.dest), { recursive: true });
    writeFileSync(m.dest, JSON.stringify(m.file, null, 1) + "\n");
    if (photo) {   // the label beside the file; a label of another type there goes
      const pr = DATA + "/" + m.slug + "/label." + photo.type;
      writeFileSync(path.join(w.root, pr), photo.buf);
      paths.push(pr);
      if (m.dropPhoto) { const dr = DATA + "/" + m.slug + "/" + m.dropPhoto; await w.git(["rm", "--quiet", "--ignore-unmatch", "--", dr]); paths.push(dr); }
    }
    await w.git(["add", "--", ...paths.filter((p) => existsSync(path.join(w.root, p)))]);
    if (!(await w.git(["status", "--porcelain", "--", ...paths]))) { await say("Nothing committed: " + code(rel) + " already holds this file."); return { committed: false, duplicate: true }; }
    await w.git(["-c", "user.name=" + BOT, "-c", "user.email=41898282+github-actions[bot]@users.noreply.github.com",
                 "commit", "--quiet", "-m", "charger: publish " + m.slug + " (#" + no + ")", "--", ...paths]);
    try { await w.git(["push", "--quiet", "origin", "HEAD:main"]); }
    catch (e) { if (attempt === 2) throw e; continue; }
    const sha = await w.git(["rev-parse", "HEAD"]);
    // a push made with the workflow token starts no workflow; a dispatch does
    let site = "The site updates in a few minutes.";
    try { await w.api("POST", "/actions/workflows/pages.yml/dispatches", { ref: "main" }); }
    catch (e) { site = "The site rebuild did not start: run the pages workflow on main."; }
    await say("Published in https://github.com/" + w.repo + "/commit/" + sha + " (" + code(rel) + "). " + site);
    done = sha;
  }
  await w.api("PATCH", "/issues/" + no, { state: "closed", state_reason: "completed" });
  return { committed: true, sha: done };
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  const mode = process.argv[2], env = process.env;
  if (mode !== "preview" && mode !== "commit") { console.error("usage: charger_submission.mjs preview|commit"); process.exit(2); }
  const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
  const event = JSON.parse(readFileSync(env.GITHUB_EVENT_PATH, "utf8"));
  run({ event, mode, repo: env.GITHUB_REPOSITORY, root, api: github(env.GITHUB_TOKEN, env.GITHUB_REPOSITORY), download, git: git(root) })
    .then((r) => console.log(JSON.stringify(r)), (e) => { console.error(e.message); process.exit(1); });
}
