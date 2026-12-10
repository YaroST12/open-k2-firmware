#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Add or refresh one charger card from a connected K2 in docs/charger-tests/<slug>/charger.json, the data of the site's
/chargers/ page.

    python3 tools/charger_export.py <card no> [--slug baseus-140w] [--pdspec auto|yes|no] [--force]
        [--brand B --model M --ports 2C1A --model-no N --version V --link URL --photo label.png]
        [--port C1 --other-ports no|"A1 phone" --cable-used C --notes T] [--no-k2]

A charger file holds one entry per exported PDO list (the K2 keeps one card per list: a plain cable, a 5 A cable...): "card"
(cards show, with its list sidecar), "steps" (cards steps), "deep" (cards deep), "lists" (the list sidecars of every card of the
same charger, the Lists note), "pdspec" (pd-spec result) and "exported" (the date of the export: a card has no wall-clock time),
each part as k2_remote --json reads it, the card with the charger's Discover Identity ("identity"). An export replaces the entry of
the same list (same fingerprint, same identity VID:PID when both have one) or adds one; without a name, a file of another charger is
never touched without --force (which starts the file over). The K2 keeps only its last PD Spec run: auto
takes it when its fingerprint is this list's, yes takes it anyway; a refresh without one keeps the entry's stored run.

PD chargers, Deep runs only (user 2026-12-08): a card with no USB PD or whose latest run is not a Deep charger test is refused
(publish_errors), never written.
What the K2 cannot know comes from the flags, the same fields as the "Add charger" issue form (tools/web/chargerfile.js):
the charger's meta (brand, model, ports, model_no, version, link, photo: label.<ext> beside the file; --ports is needed with
--brand / --model) and this list's meta (port,
other_ports + other_ports_what, cable_used, notes). A given flag replaces its field; the rest stay. --no-k2 writes only the
flags into the list of card <no> in an existing file. The folder is the name: --brand + --model (needed, as on the form; a refresh
of a named folder keeps its name), the same name always the same folder; another name with a published brand + model number goes to
that folder under its published name (the number under another brand, or in two folders: refused).
"""
import argparse
import datetime
import json
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import k2_lock  # noqa: E402
from charger_rules import DEEP_ONLY, PD_ONLY, imported_shape, level_error, pd_error, publish_errors  # noqa: E402,F401  (the database's rule)
import k2_remote as kr  # noqa: E402
import pdspec_blob  # noqa: E402
import report_card  # noqa: E402

FORMAT = 2
FILE = "charger.json"
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT_DIR = os.path.join(ROOT, "docs", "charger-tests")
SLUG_RE = re.compile(r"^[a-z0-9]+(-[a-z0-9]+)*$")

# The user's facts: one rule set with tools/web/chargerfile.js (metaErrors, applyMeta, LINK, photoType); the messages match.
PORT_MAX = 40   # the port tested: free text, one line
META = {"brand": 40, "model": 80, "model_no": 40, "version": 60, "link": 300}
LIST_META = {"other_ports_what": 160, "cable_used": 160, "notes": 400}
PHOTO_RE = re.compile(r"^label\.(png|jpg|webp)$")
PHOTO_MAX = 2 * 1024 * 1024
VARIANT = ("version", "model_no", "link")
PORTS_ON_RE = re.compile(r"^(?:[1-9]|1[0-6]|[1-9]C(?:[1-9]A)?|[1-9]A)$")   # the ports the charger has: "3" or "2C1A"
LINK_RE = re.compile(r"^https://([A-Za-z0-9-]+\.)+[A-Za-z0-9-]+(:\d{1,5})?([/?#][^\s\"'<>`\\]*)?$")
CTRL = re.compile(r"[\x00-\x1f\x7f]")
CTRL_MULTI = re.compile(r"[\x00-\x09\x0b-\x1f\x7f]")


def slugify(t):
    return re.sub(r"[^a-z0-9]+", "-", str(t).lower()).strip("-")


def base_of(data):
    """The folder base: brand + model when the user named the charger, else the K2's title (slug_of)."""
    m = data.get("meta") or {}
    s = slugify(m["brand"] + " " + m["model"])[:60].rstrip("-") if m.get("brand") and m.get("model") else ""
    return s or slug_of(data["lists"][0]["card"])


def photo_type(b):
    if len(b) < 12:
        return None
    if b[:8] == b"\x89PNG\r\n\x1a\n":
        return "png"
    if b[:3] == b"\xff\xd8\xff":
        return "jpg"
    if b[:4] == b"RIFF" and b[8:12] == b"WEBP":
        return "webp"
    return None


def ports_norm(s):
    return None if s is None else re.sub(r"\s+", "", str(s)).upper()


def submit_errors(data):
    """chargerfile.js submitErrors: what a new submission needs beyond meta_errors (old files without it stay valid)."""
    m = data.get("meta") or {}
    if not m.get("brand") or not m.get("model"):
        return ["file.meta: brand and model are needed (the form's Brand and Model name; --brand / --model)"]
    return [] if m.get("ports") else ["file.meta.ports: needed (the ports on the charger: 2C1A, or a count)"]


def meta_errors(data):
    """The errors of the user's facts in a charger file ([] = ok)."""
    errs = []
    def text(o, k, n, at, multi=False):
        v = o.get(k)
        if v is None:
            return
        if not isinstance(v, str) or not v.strip() or len(v) > n:
            errs.append(f"{at}.{k}: not a text of 1 to {n} characters")
            return
        if (CTRL_MULTI if multi else CTRL).search(v):
            errs.append(f"{at}.{k}: holds control characters")
    def keys(o, at, allowed):
        for k in o:
            if k not in allowed:
                errs.append(f"{at}: unknown key {json.dumps(k[:40], ensure_ascii=False)}")
    m = data.get("meta")
    if m is not None:
        if not isinstance(m, dict):
            errs.append("file.meta: not an object")
        else:
            keys(m, "file.meta", list(META) + ["photo", "ports"])
            for k, n in META.items():
                text(m, k, n, "file.meta")
            if not m.get("brand") or not m.get("model"):
                errs.append("file.meta: brand and model are needed")
            if isinstance(m.get("link"), str) and not LINK_RE.match(m["link"]):
                errs.append("file.meta.link: not an https link")
            if m.get("photo") is not None and (not isinstance(m["photo"], str) or not PHOTO_RE.match(m["photo"])):
                errs.append("file.meta.photo: not label.png, label.jpg or label.webp")
            if m.get("ports") is not None and (not isinstance(m["ports"], str) or not PORTS_ON_RE.match(m["ports"])):
                errs.append("file.meta.ports: not a count (3) or ports like 2C1A")
    for i, e in enumerate(data.get("lists") or ()):
        lm, at = (e or {}).get("meta"), f"lists[{i}].meta"
        if lm is None:
            continue
        if not isinstance(lm, dict):
            errs.append(f"{at}: not an object")
            continue
        keys(lm, at, ["port", "other_ports", "variant"] + list(LIST_META))
        if "variant" in lm:   # a re-submission's differing version / model number / link, on this list
            v = lm["variant"]
            if not isinstance(v, dict) or not v:
                errs.append(f"{at}.variant: not an object of version, model_no, link")
            else:
                keys(v, f"{at}.variant", list(VARIANT))
                for k in VARIANT:
                    text(v, k, META[k], f"{at}.variant")
                if isinstance(v.get("link"), str) and not LINK_RE.match(v["link"]):
                    errs.append(f"{at}.variant.link: not an https link")
        text(lm, "port", PORT_MAX, at)
        if lm.get("other_ports") is not None and not isinstance(lm["other_ports"], bool):
            errs.append(f"{at}.other_ports: not true or false")
        for k, n in LIST_META.items():
            text(lm, k, n, at, k == "notes")
        if lm.get("other_ports") is True and not lm.get("other_ports_what"):
            errs.append(f"{at}.other_ports_what: say which other ports were loaded")
        if lm.get("other_ports") is not True and lm.get("other_ports_what"):
            errs.append(f"{at}.other_ports_what: given, but other ports are not marked loaded")
    return errs


SETUP = ("port", "other_ports", "other_ports_what", "cable_used", "notes")
SETUP_WORDS = "Port tested, Other ports loaded, Which other ports, Cable used or Notes"


def setup_key(e):
    """chargerfile.js setupKey: the setup fields and the variant."""
    m = (e or {}).get("meta") or {}
    v = m.get("variant")
    return [None if m.get(k) in (None, "") else m[k] for k in SETUP] + [";".join(f"{k}={v[k]}" for k in sorted(v)) if v else None]


def has_setup(e):
    return setup_key(e) != setup_key(None)


def inherit_setup(entry, olds):
    """chargerfile.js inheritSetup: an entry given without any setup takes its list's setup in the folder."""
    if "meta" in entry:
        return entry
    for e in olds:
        if e.get("meta") and same_entry(e, entry):
            entry["meta"] = json.loads(json.dumps(e["meta"]))
            break
    return entry


def setup_clashes(data, fps):
    """chargerfile.js setupClashes: two lists with the same test setup, either of them in fps (the new ones)."""
    ls, errs = data.get("lists") or [], []
    key = setup_key
    name = lambda i: f"list {i + 1} (card {ls[i]['card']['no']}, {fp_hex(ls[i]['card'].get('fp'))})"
    for i in range(len(ls)):
        for j in range(i + 1, len(ls)):
            if fp_hex(ls[i]["card"].get("fp")) not in fps and fp_hex(ls[j]["card"].get("fp")) not in fps:
                continue
            if key(ls[i]) == key(ls[j]):
                errs.append(f"{name(i)} and {name(j)} have the same test setup: give one a different {SETUP_WORDS}")
    return errs


def _compact(o):
    return {k: v for k, v in (o or {}).items() if v is not None and v != ""}


def apply_meta(data, meta, list_meta, whole=False, fps=None):
    """The file with the user's facts in (chargerfile.js applyMeta): whole replaces the meta (a photo stays when none comes),
    else each given field replaces its own; list_meta goes to the lists whose fingerprint is in fps (all when None)."""
    out = json.loads(json.dumps(data))
    m = _compact(meta)
    if m:
        old = out.get("meta") or {}
        out["meta"] = dict(m) if whole else {**old, **m}
        if whole and not m.get("photo") and old.get("photo"):
            out["meta"]["photo"] = old["photo"]
    lm = _compact(list_meta)
    if lm:
        for e in out["lists"]:
            if fps is not None and fp_hex(e["card"].get("fp")) not in fps:
                continue
            e["meta"] = dict(lm) if whole else {**(e.get("meta") or {}), **lm}
            if not whole and lm.get("other_ports") is False:
                e["meta"].pop("other_ports_what", None)   # --other-ports no clears the old "which"
    return out


def slug_of(card):
    """The K2's card title without its " N<no>" tail, lower case, dashes: "ANKER 100W N3" -> "anker-100w"."""
    t = re.sub(r"\s+N\d+$", "", report_card.title(card))
    return re.sub(r"[^a-z0-9]+", "-", t.lower()).strip("-") or f"card-{card.get('no', 0)}"


def fp_hex(v):
    return f"{v:08X}" if isinstance(v, int) else str(v or "").upper()


def same_list(card, spec):
    """A PD Spec run is this list's when its fingerprint (report_card::fingerprint, the cards' key: one per PDO list) is the card's."""
    return bool(spec.get("fp")) and fp_hex(spec["fp"]) == fp_hex(card.get("fp"))


def charger_keys(entry):
    """What names the charger of an entry: its charger id (the list sidecar's sid) and the fingerprints of its sibling lists."""
    sid = (entry["card"].get("list") or {}).get("sid") or None   # 0: a list with no charger id
    fps = {fp_hex(entry["card"].get("fp"))} | {fp_hex(t["fp"]) for t in entry.get("lists") or () if t.get("fp")}
    return sid, fps - {""}


def sibling_lists(link, card):
    """The list sidecars (op 6) of every card that shares this card's charger id, this card's included."""
    sid = (card.get("list") or {}).get("sid")
    if not sid:   # 0: no charger id, the card is its own list
        return [dict(card["list"], no=card.get("no"))] if card.get("list") else []
    out = []
    for no in kr._card_numbers(link):
        t = card["list"] if no == card.get("no") else kr._card_tag(link, no)
        if t and t.get("sid") == sid:
            out.append(dict(t, no=no))
    return out


def read_pdspec(link, card=None):
    """The K2's PD Spec run (RAM, else the newest saved), or with `card` the run saved with that card (None: none, or an older build)."""
    try:
        blob = kr.pdspec_read_blob(link, card)
    except kr.RemoteError as e:
        if card is None or e.status == kr.STATUS_BUSY:   # Busy: a PD timing run holds the store, not "no run"
            raise
        return None   # a build before saved runs: no op 4
    return pdspec_blob.decode_blob(blob) if blob else None


def export(link, no, pdspec="auto", today=None):
    """One list entry of the charger file, and a note for the user about the PD Spec part (None when there is nothing to say)."""
    card = kr._card_with_tag(link, no)
    out = {"exported": (today or datetime.date.today()).isoformat(), "card": card, "steps": kr._card_steps(link, no),
           "deep": kr._card_deep(link, no), "lists": sibling_lists(link, card), "pdspec": None}
    note = None
    if pdspec != "no":
        spec = read_pdspec(link)
        if spec is None or not same_list(card, spec):   # the run saved with this card, when RAM's (or the newest saved) is another's
            saved = read_pdspec(link, no)
            if saved is not None and (spec is None or same_list(card, saved)):
                spec = saved
        if spec is None:
            note = "no PD Spec run on the K2"
        elif pdspec == "yes" or same_list(card, spec):
            out["pdspec"] = spec
            if not same_list(card, spec):
                note = "PD Spec run kept although its fingerprint is not this list's (--pdspec yes)"
        elif not spec.get("fp"):
            note = "the K2's last PD Spec run names no charger (an older build): left out; --pdspec yes keeps it"
        else:
            note = "the K2's last PD Spec run is another list's or charger's (fingerprint differs): left out; --pdspec yes keeps it"
    return out, note


class Refused(Exception):
    pass


def same_entry(a, b):
    """The list key within a folder (chargerfile.js sameEntry): the fingerprint, when both chargers ACKed Discover Identity its
    VID:PID (a list without one, an older export, is the same list as one with it), and the test setup when both have one."""
    if fp_hex(a["card"].get("fp")) != fp_hex(b["card"].get("fp")):
        return False
    x, y = report_card.ident_key(a["card"]), report_card.ident_key(b["card"])
    if x and y and x != y:
        return False
    return not has_setup(a) or not has_setup(b) or setup_key(a) == setup_key(b)   # and the test setup (Q1 b, 2026-12-08)


def merge(entry, path, force=False, named=False):
    """The charger file with entry in it, and a note or None. The entry replaces the one of the same list (same_entry) or joins
    the others; named (the folder is the charger's brand + model) takes any file there, else the file must be this charger's (same
    charger id, or a fingerprint among the sibling lists) and another charger's raises Refused unless force, which starts it over."""
    if force or not os.path.isfile(path):
        return {"format": FORMAT, "lists": [entry]}, None
    with open(path) as f:
        old = json.load(f)
    sid, fps = charger_keys(entry)
    olds = old.get("lists") or []
    def ours(e):
        s, f = charger_keys(e)
        return (sid is not None and s == sid) or bool(fps & f)
    if not named and not any(ours(e) for e in olds):
        names = ", ".join(fp_hex(e["card"].get("fp")) for e in olds)
        raise Refused(f"{path} holds another charger (fingerprint {names}): give --slug, or --force to start it over")
    note = None
    for i, e in enumerate(olds):
        if same_entry(e, entry):
            if entry["pdspec"] is None and e.get("pdspec") and same_list(entry["card"], e["pdspec"]):
                entry["pdspec"] = e["pdspec"]
                note = "kept the PD Spec run already in the file"
            if "meta" not in entry and "meta" in e:
                entry["meta"] = e["meta"]   # a re-export keeps the list's test setup
            olds[i] = entry
            break
    else:
        olds.append(entry)
    out = {"format": FORMAT}
    if "meta" in old:
        out["meta"] = old["meta"]   # the user's facts stay with the charger
    out["lists"] = olds
    return out, note


def write(data, slug, out_dir=OUT_DIR):
    d = os.path.join(out_dir, slug)
    os.makedirs(d, exist_ok=True)
    path = os.path.join(d, FILE)
    with open(path, "w") as f:
        json.dump(data, f, indent=1)
        f.write("\n")
    return path


def slug_arg(s):
    if not SLUG_RE.match(s):
        raise argparse.ArgumentTypeError("a slug is lower-case letters, digits and single dashes: baseus-140w")
    return s


def build_parser():
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("no", type=int, help="the card number (k2_remote.py cards list)")
    p.add_argument("--slug", type=slug_arg, help="the charger's folder name (default: from the card's title)")
    p.add_argument("--pdspec", choices=("auto", "yes", "no"), default="auto")
    p.add_argument("--out-dir", default=OUT_DIR)
    p.add_argument("--force", action="store_true", help="start the charger file over, even one that holds another charger")
    p.add_argument("--path", help="the K2's HID path (default: the first K2 found)")
    p.add_argument("--no-k2", action="store_true", help="write only the flags below into the list of card <no> in the --slug file")
    g = p.add_argument_group("the charger (what the K2 cannot know)")
    g.add_argument("--brand")
    g.add_argument("--model", help="the model name: \"EnerFill FH22 2C1A 140W\"")
    g.add_argument("--model-no", help="the model number printed on it")
    g.add_argument("--version", help="the hardware / firmware version printed on it")
    g.add_argument("--link", help="a storefront or maker page, https only")
    g.add_argument("--ports", help="the ports on the charger: 2C1A (USB-C then USB-A) or a count; needed with --brand / --model")
    g.add_argument("--photo", help="a label photo (PNG, JPEG or WebP, at most 2 MB), stored as label.<ext> beside the file")
    g = p.add_argument_group("this list's test")
    g.add_argument("--port", help="the port tested, as printed on the charger: C1, \"USB-A 2\", \"Single port\"")
    g.add_argument("--other-ports", help="'no', or which other ports were loaded and with what: \"A1 phone\"")
    g.add_argument("--cable-used")
    g.add_argument("--notes")
    return p


def flag_meta(a):
    """The charger meta and the list meta the flags give (None for a flag not given). --other-ports: "no" or what was loaded."""
    meta = {"brand": a.brand, "model": a.model, "model_no": a.model_no, "version": a.version, "link": a.link, "ports": ports_norm(a.ports)}
    lm = {"port": a.port, "cable_used": a.cable_used, "notes": a.notes}
    if a.other_ports is not None:
        no = a.other_ports.strip().lower() == "no"
        if a.other_ports.strip().lower() == "yes":
            raise ValueError("--other-ports: say which ports were loaded and with what (\"A1 phone\"), or no")
        lm.update(other_ports=not no, other_ports_what=None if no else a.other_ports)
    return meta, lm


def read_photo(path):
    with open(path, "rb") as f:
        b = f.read(PHOTO_MAX + 1)
    if len(b) > PHOTO_MAX:
        raise ValueError(f"{path}: larger than {PHOTO_MAX >> 20} MB")
    t = photo_type(b)
    if not t:
        raise ValueError(f"{path}: not a PNG, JPEG or WebP image")
    return b, t


def _norm(s):
    return " ".join(str(s or "").split()).lower()


def model_no_folder(meta, base, out_dir):
    """The folder of this brand + model number (chargerfile.js modelNoFolder): the same charger, its published name wins.
    The model number under another brand, or in two folders (with the name's own): Refused. -> (slug, meta) or None"""
    if not meta.get("brand") or not meta.get("model_no") or not os.path.isdir(out_dir):
        return None
    same, other = [], []
    for s in sorted(os.listdir(out_dir)):
        p = os.path.join(out_dir, s, FILE)
        if not SLUG_RE.match(s) or not os.path.isfile(p):
            continue
        m = old_meta(p)
        if m and _norm(m.get("model_no")) == _norm(meta["model_no"]):
            (same if _norm(m.get("brand")) == _norm(meta["brand"]) else other).append((s, m))
    named = [base] if os.path.isfile(os.path.join(out_dir, base, FILE)) else []
    dirs = named + [s for s, _ in same if s != base]
    if len(dirs) > 1:
        raise Refused(f"model number {meta['model_no']} is in two folders ({', '.join(dirs)}): edit by hand")
    if same:
        return same[0]
    if other:
        raise Refused(f"model number {meta['model_no']} is published under another brand ({', '.join(s + ': ' + m.get('brand') for s, m in other)}): check it, or edit by hand")
    return None


def main(argv=None):
    a = build_parser().parse_args(argv)
    try:
        meta, lm = flag_meta(a)
        photo = read_photo(a.photo) if a.photo else None
    except (ValueError, OSError) as e:
        print(f"not written: {e}", file=sys.stderr)
        return 2
    if a.no_k2:
        return offline(a, meta, lm, photo)
    try:
        with k2_lock.hold():
            link = kr.RemoteLink(kr.open_transport(a.path), 1.0)
            entry, note = export(link, a.no, a.pdspec)
    except k2_lock.DeviceLockTimeout as e:
        print(f"K2 busy: {e}", file=sys.stderr)
        return 2
    except (kr.CardsFailed, kr.RemoteError) as e:
        print(f"cannot read card {a.no}: {e}", file=sys.stderr)
        return 1
    why_not = publish_errors({"lists": [entry]})
    if why_not:
        print(f"not written: {why_not[0].split(': ', 1)[1]}", file=sys.stderr)
        return 1
    # --slug, else brand + model (user 2026-12-08: the name decides the folder, never the PDO list), else the card's title
    named_file = apply_meta({"lists": [entry]}, meta, None)
    named = not a.slug and bool(meta.get("brand") and meta.get("model"))
    slug = a.slug or base_of(named_file)
    why = "--slug" if a.slug else "this brand + model's folder" if named else "no brand + model: the card title's folder"
    try:
        hit = model_no_folder(meta, slug, a.out_dir) if named else None
    except Refused as e:
        print(f"not written: {e}", file=sys.stderr)
        return 1
    if hit and hit[0] != slug:   # another name for a published charger: its folder, its published name
        why = f"this brand + model number's folder: published as {hit[1]['brand']} {hit[1]['model']}; given as {meta['brand'].strip()} {meta['model'].strip()}"
        slug, meta = hit[0], {**meta, "brand": hit[1]["brand"], "model": hit[1]["model"], "model_no": hit[1]["model_no"]}
    warn = None
    # the list's setup: its list's in the folder, the flags over it; another setup is another list (Q1 b)
    dest = os.path.join(a.out_dir, slug, FILE)
    if not a.force and os.path.isfile(dest):
        with open(dest) as f:
            inherit_setup(entry, json.load(f).get("lists") or [])
    lmc = _compact(lm)
    if lmc:
        entry["meta"] = {**(entry.get("meta") or {}), **lmc}
        if lmc.get("other_ports") is False:
            entry["meta"].pop("other_ports_what", None)
    try:
        data, kept = merge(entry, dest, a.force, named)
    except Refused as e:
        print(f"not written: {e}", file=sys.stderr)
        return 1
    data = apply_meta(data, meta, None, False)
    if photo:
        data = apply_meta(data, {"photo": f"label.{photo[1]}"}, None)
    errs = publish_errors(data) + meta_errors(data) + submit_errors(data) + setup_clashes(data, {fp_hex(entry["card"].get("fp"))})   # nothing written when it fails
    for i, e in enumerate(data["lists"]):
        errs += report_card.ident_errors(e["card"].get("identity"), f"lists[{i}].card.identity")
        if "imported" in e:   # a hand-committed imported list stays (a refresh of its own list replaces it): its provenance must be whole
            errs += imported_shape(e["imported"], f"lists[{i}].imported")
    if errs:
        print("not written: " + "; ".join(errs), file=sys.stderr)
        return 1
    if photo:
        put_photo(data, slug, a.out_dir, photo, old_meta(os.path.join(a.out_dir, slug, FILE)))
    path = write(data, slug, a.out_dir)
    for n in (note, kept, f"warning: {warn}" if warn else None, f"folder: {slug} ({why})"):
        if n:
            print(n, file=sys.stderr)
    print(f"wrote {os.path.relpath(path, ROOT)}: {len(data['lists'])} list(s)" + (", this one with its PD Spec run" if entry["pdspec"] else ""))
    return 0


def old_meta(path):
    if not os.path.isfile(path):
        return {}
    with open(path) as f:
        return json.load(f).get("meta") or {}


def put_photo(data, slug, out_dir, photo, old):
    """label.<ext> beside the file (data already names it); the old label of another type there is removed."""
    b, t = photo
    d = os.path.join(out_dir, slug)
    os.makedirs(d, exist_ok=True)
    name, was = f"label.{t}", old.get("photo")
    if was and was != name and PHOTO_RE.match(was) and os.path.isfile(os.path.join(d, was)):
        os.remove(os.path.join(d, was))
    with open(os.path.join(d, name), "wb") as f:
        f.write(b)


def offline(a, meta, lm, photo):
    """--no-k2: the flags into an existing file, the list of card <no>; nothing is read from a K2."""
    if not a.slug:
        print("not written: --no-k2 needs --slug", file=sys.stderr)
        return 2
    path = os.path.join(a.out_dir, a.slug, FILE)
    if not os.path.isfile(path):
        print(f"not written: no {os.path.relpath(path, ROOT)}", file=sys.stderr)
        return 1
    with open(path) as f:
        data = json.load(f)
    fps = {fp_hex(e["card"].get("fp")) for e in data.get("lists") or () if e["card"].get("no") == a.no}
    if not fps:
        print(f"not written: no list of card {a.no} in {os.path.relpath(path, ROOT)}", file=sys.stderr)
        return 1
    was = data.get("meta") or {}
    data = apply_meta(data, meta, lm, False, fps)
    if photo:
        data = apply_meta(data, {"photo": f"label.{photo[1]}"}, None)
    errs = publish_errors(data) + meta_errors(data)   # the final file, photo name in: nothing is written when it fails
    if errs:
        print("not written: " + "; ".join(errs), file=sys.stderr)
        return 1
    if photo:
        put_photo(data, a.slug, a.out_dir, photo, was)
    write(data, a.slug, a.out_dir)
    print(f"wrote {os.path.relpath(path, ROOT)}: meta of card {a.no}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
