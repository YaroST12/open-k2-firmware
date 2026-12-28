# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Markdown for the decoded QR records of tools/k2_qr.py: the default output, --json keeps the raw structure.

Every record is one header line (kind, end state, tally, revision, cable, firmware where the record knows them), then
tables for list-shaped data or a short key: value list. Text the decoders already build (the PD Spec per-family summary,
the card's group lines, the log lines) is reused as it is. Only FAIL is upper case; no colour codes; units as the K2
writes them (20.01V, 22.5ms).
"""
import re

import charger_summary
import pdspec_blob

# the check order of the PD Spec tool is the group order of pdspec_blob.tool_tables(); a group name is the family column


def tight(s):
    """'5 A, 50 V' -> '5A, 50V': the K2 writes no space before a unit."""
    return re.sub(r"(\d) (mV|V|A|ms|W)\b", r"\1\2", s)


def esc(s):
    return str(s).replace("|", "\\|").replace("\n", " ")


def table(head, rows, right=()):
    """A GitHub-flavoured table; columns named in 'right' are right aligned."""
    rows = [[esc(c) for c in r] for r in rows]
    w = [max(len(h), *(len(r[i]) for r in rows)) if rows else len(h) for i, h in enumerate(head)]
    def cell(i, s):
        return s.rjust(w[i]) if head[i] in right else s.ljust(w[i])
    out = ["| " + " | ".join(cell(i, h) for i, h in enumerate(head)) + " |",
           "| " + " | ".join(("-" * (w[i] - 1) + ":") if head[i] in right else "-" * w[i] for i in range(len(head))) + " |"]
    out += ["| " + " | ".join(cell(i, c) for i, c in enumerate(r)) + " |" for r in rows]
    return "\n".join(out)


def kv(pairs):
    return "\n".join(f"- {k}: {v}" for k, v in pairs if v not in (None, ""))


def volts(mv):
    return f"{mv / 1000:.2f}V"


def amps(ma):
    return f"{ma / 1000:g}A"


def tally_text(**counts):
    """'25 pass, 7 FAIL, 15 skip': zero counts left out; FAIL is the only upper-case word."""
    return ", ".join(f"{n} {'FAIL' if k == 'fail' else k}" for k, n in counts.items() if n)


def head(kind, *parts):
    return f"**{kind}**" + "".join(f" · {p}" for p in parts if p)


# ---- PD Spec ----
def spec_value(unit, v):
    """A value as the K2 shows it: us as ms with one decimal, mV as V with two, no space before the unit."""
    if v is None:
        return "-"
    if v >= pdspec_blob.NEVER:
        return "not seen"
    if unit == "us":
        return f"{v / 1000:.1f}ms"
    if unit == "ms":
        return f"{v}ms"
    if unit == "mv":
        return f"{v / 1000:.2f}V"
    return str(v)


def spec_limit(c):
    if c["key"] == "pdo_order" or c["key"] in pdspec_blob.load_tables()["caps_keys"]:
        return pdspec_blob.fmt_limit(c)   # rule sets and PDP sources, words already
    u, lo, hi, op = c["unit"], c["lo"], c["hi"], pdspec_blob.OPEN
    if c["kind"] == "max" or (c["kind"] == "range" and lo <= -op):
        return "<= " + spec_value(u, hi)
    if c["kind"] == "min" or (c["kind"] == "range" and hi >= op):
        return ">= " + spec_value(u, lo)
    return f"{spec_value(u, lo)} .. {spec_value(u, hi)}"


def spec_worst(c):
    if c["worst"] is not None and c["worst"] < pdspec_blob.NEVER and (
            c["key"] in ("pps_status", "pdo_order") or c["key"] in pdspec_blob.load_tables()["caps_keys"]):
        return c["text"]   # a finding in words
    return spec_value(c["unit"], c["worst"]) if c["n"] else "-"


def verdict_word(v):
    return "FAIL" if v == "fail" else v


def spec_tables(d):
    """The per-family summary table, then one table of every measured check grouped by family (skipped and pending cells are
    counted in the summary only)."""
    by_key = {c["key"]: c for c in d["checks"]}
    summary = []
    for g in d["groups"]:
        w = g["worst"]
        summary.append([g["group"], g["pass"], g["fail"], g["skip"], g["notes"], pdspec_blob.penalty_text(g["penalty"]),
                        f"{w['label']}: {spec_worst(by_key[w['key']])}" if w else "-"])
    t = pdspec_blob.load_tables()
    defs = {x["key"]: x for x in t["checks"]}
    detail = []
    for key in t["by_key"]:   # the display order: by key
        c = by_key.get(key)
        if c is None or c["verdict"] in ("pending", "skip"):
            continue
        note = f"at {tight(c['at_text'])}" if c["fails"] and c.get("at_text") else ""
        if c["verdict"] == "pass" and key in t["caps_keys"] and c["worst"]:
            note = "note"
        detail.append([pdspec_blob.KEY_FAMILY_NAMES[defs[key]["fam"]], defs[key]["ref"], c["label"], verdict_word(c["verdict"]), spec_worst(c),
                       spec_limit(c) if c["n"] else "-", c["n"], c["fails"], "" if c["penalty"] == 0 else pdspec_blob.penalty_text(c["penalty"]), note])
    return (table(["Family", "Pass", "Fail", "Skip", "Note", "Penalty", "Worst finding"], summary, right=("Pass", "Fail", "Skip", "Note", "Penalty")),
            table(["Family", "Key", "Check", "Verdict", "Worst", "Limit", "n", "Fails", "Penalty", "Note"], detail, right=("n", "Fails", "Penalty")))


def caps_table(d):
    """The caps findings by the PD revision their rule comes from (pdspec_blob.caps_families): one row per revision, the PDO order apart."""
    rows = []
    for f in d.get("caps_families") or []:
        w = f["worst"]
        rows.append([f["name"], f["fail"] if f["selected"] else "-", f["notes"] if f["selected"] else "-",
                     f"{w['label']}: {w['text']}" if w else "-" if f["selected"] else "not run"])
    return table(["Caps family", "Fail", "Note", "Worst finding"], rows, right=("Fail", "Note")) if rows else ""


def render_pdspec(rec, where=""):
    tl, m = rec["tally"], rec["meta"]
    pen = pdspec_blob.penalty_text(pdspec_blob.total_penalty(rec["checks"]))
    end = rec["end"] + (f" ({rec['why']})" if rec["why"] else "")
    out = [head("PD Spec", end, tally_text(**{k: tl[k] for k in ("pass", "fail", "skip", "unverified")}) or "no result",
                f"score {pen} (0 = ideal)", f"source rev {m['revision_text']}", f"cable {tight(m['cable_text'])}", f"families {m['families_text']}", where)]
    if rec["unconfirmed"]:
        out.append("")
        out.append("WARNING: the return to 5V was not confirmed, unplug the charger.")
    summary, detail = spec_tables(rec)
    caps = caps_table(rec)
    return "\n".join(out) + "\n\n" + summary + "\n\n" + (caps + "\n\n" if caps else "") + detail


# ---- the other kinds ----
def render_identity(r, where=""):
    return head("Identity", f"fw {r['fw']}", f"git {r['git']}" + (" (dirty)" if r["dirty"] else ""), f"proto {r['proto']}", where)


def render_boot(r, where=""):
    pin = lambda v: {0: "none", 1: "CC1", 2: "CC2"}.get(v, f"0x{v:X}")
    lines = [head("Boot info", f"fw {r['fw']}", f"git {r['git']}", f"mode {r['mode']}", "warm reset" if r["warm"] else "cold reset",
                  f"up {r['t_ms']}ms", where), ""]
    p, m = r["pin"], r["move"]
    pairs = [("Keys at reset", ", ".join(r["keys_pressed"]) or "none"), ("Pins low", ", ".join(r["pins_low"]) or "none"),
             ("Reset flags", f"0x{r['reset_flags']:08X}"),
             ("Rd pin", f"first {pin(p['initial'])}, now {pin(p['now'])}, restore {pin(p['boot'])}" + (", inherited" if p["inherited"] else "")),
             ("Rd move", (f"CC{m['from']} to CC{m['to']} at {m['ms']}ms (VBUS " + ("no answer" if m["vbus_mv"] < 0 else volts(m["vbus_mv"]))
                          + f", CC1 {volts(m['cc1_mv'])}, CC2 {volts(m['cc2_mv'])})") if m else "none"),
             ("Now", f"VBUS {volts(r['vbus_mv'])}, CC1 {volts(r['cc1_mv'])}, CC2 {volts(r['cc2_mv'])}, PLUS {'held' if r['plus_held'] else 'up'}")]
    out = [lines[0], "", kv(pairs)]
    if r["readbacks"]:
        out += ["", table(["SWITCHES0 read-back at", "Value"], [[f"{x['ms']}ms", f"0x{x['sw0']:02X}"] for x in r["readbacks"]], right=("Value",))]
    if r["notes"]:
        out += ["", table(["First writes at", "Kind", "Value"], [[f"{x['ms']}ms", x["kind"], f"0x{x['val']:02X}"] for x in r["notes"]], right=("Value",))]
        if r["notes_not_shown"]:
            out.append(f"+{r['notes_not_shown']} more not shown")
    return "\n".join(out)


def render_emarker(r, where=""):
    rec = r["record"]
    cab = (f"{rec['max_v']}V {rec['max_a']}A" + (" EPR" if rec["epr"] else "")) if "max_v" in rec else None
    out = [head("E-marker", f'"{r["name"]}"' if r["name"] else None, rec["product_type"], f"{rec['vid'][2:]}:{rec['pid'][2:]}", cab,
                rec.get("speed"), f"spec rev {rec['spec_rev']}", "checksum ok" if rec["checksum_ok"] else "CHECKSUM BAD", where), "",
           kv([("VDOs", ", ".join(rec["vdos"])), ("Record name", rec["name"])])]
    qk = r.get("quirks")
    if qk:
        out += ["", f"Quirks: unmatched {qk['unmatched']}, SOP'' {'on' if qk['sop_pp'] else 'off'}, MsgID echo {'on' if qk['msgid_echo'] else 'off'}", "",
                table(["#", "SOP", "Action", "Header value", "Header mask", "Request", "Reply VDOs"],
                      [[i + 1, x["sop"] or "-", x["kind"], x["hdr_val"], x["hdr_mask"], ", ".join(x["req_val"][:x["nreq"]]) or "-",
                        ", ".join(x["rep"]) or "-"] for i, x in enumerate(qk["rows"])], right=("#",))]
    return "\n".join(out)


def render_pdcaps(r, where=""):
    out = [head("Source capabilities", f"{len(r['pdos'])} PDOs", f"spec rev {r['spec_rev']}", "EPR" + (" (partial)" if r["epr_partial"] else "") if r["epr"] or r["epr_partial"] else None,
                f"CC {r['active_cc']}", f"header {r['header']}", where), "",
           table(["Pos", "PDO", "Raw"], [[p["pos"], p["text"], p["raw"]] for p in r["pdos"]], right=("Pos",))]
    return "\n".join(out)


def render_card(c, where=""):
    lines = charger_summary.summarize_card(c).split("\n")
    extra = []
    deep = c.get("deep") or {}
    if deep.get("spec"):
        s = deep["spec"]
        extra.append(f"- Deep PD Spec: {s['end']}" + (f" ({s['why']})" if s.get("why") else "") + ", "
                     + (tally_text(**{k: s["tally"].get(k, 0) for k in ("pass", "fail", "skip", "unverified")}) or "no result"))
    if deep.get("graphs"):
        extra.append(f"- Deep sweep graphs: {len(deep['graphs'])}")
    if c.get("steps"):
        extra.append(f"- Per-step results: {len(c['steps'])}")
    if not c.get("_store_crc_ok", True):
        extra.append("- WARNING: the card's own CRC does not match")
    cut = lines.index("")   # the identity and handover lines, then a blank line, then one bullet per group
    top = [f"- {x}" for x in lines[2:cut]]
    return (f"**Card** #{lines[0][5:]} · {re.sub(r'(\d+) fail', r'\1 FAIL', lines[1])}" + (f" · {where}" if where else "") + "\n\n" + "\n".join(top) + "\n\n"
            + "\n".join(lines[cut + 1:] + extra))


def render_log(r, where=""):
    out = [head("Log", f"git {r['git']}", f"{r['entries']} entries", "older entries dropped" if r["older_dropped"] else None,
                f"clock {r['base_ms']}..{r['now_ms']}ms", f"ids from {r['logdb']}", where)]
    if r.get("warning"):
        out.append("")
        out.append(f"WARNING: {r['warning']}")
    return "\n".join(out) + "\n\n```\n" + "\n".join(r["lines"]) + "\n```"


def _stat(unit_fn, s, key):
    return [unit_fn(s[f"{p}_{key}"]) for p in ("avg", "min", "max")]


def render_loop(r, where=""):
    st = r["steps"]
    done = sum(s["status"] == "done" for s in st.values())
    out = [head("Loop probe", f"v{r['version']}", "IN PROGRESS" if r["in_progress"] else "finished", f"{done} of {len(st)} steps done",
                f"fw {r['fw']}", f"started {r['start_ms']}ms", where), "",
           table(["Step", "Status", "Why", "At", "Took"], [[n, s["status"], s["why"] or "-", f"{s['t_ms']}ms", f"{s['dur_ms']}ms"] for n, s in st.items()],
                 right=("At", "Took"))]
    b = r.get("baseline")
    if b:
        rows = [[n, *_stat(volts, b[k], "mv")] for n, k in (("VBUS", "vbus_mv"), ("AUX", "aux_mv"), ("D+", "dp_mv"), ("D-", "dm_mv"), ("CC1", "cc1_mv"), ("CC2", "cc2_mv"))]
        rows.insert(1, ["IBUS", *_stat(lambda v: f"{v}mA", b["ibus_ma"], "ma")])
        out += ["", f"Baseline ({b['samples']} samples)", "", table(["Signal", "Avg", "Min", "Max"], rows, right=("Avg", "Min", "Max")), "",
                kv([("Link", ", ".join(f"{k} {'yes' if v is True else 'no' if v is False else v}" for k, v in b["link"].items())),
                    ("BC1.2 levels", f"CC1 {b['bc_lvl']['cc1_band']}, CC2 {b['bc_lvl']['cc2_band']}")])]
    if r.get("drop"):
        out += ["", "Load steps", "", table(["Load", "n", "VBUS avg", "VBUS min", "VBUS max", "IBUS avg", "AUX"],
                [[x["load"], x["samples"], volts(x["vbus_avg_mv"]), volts(x["vbus_min_mv"]), volts(x["vbus_max_mv"]), f"{x['ibus_avg_ma']}mA", volts(x["aux_mv"])]
                 for x in r["drop"]], right=("n", "VBUS avg", "VBUS min", "VBUS max", "IBUS avg", "AUX"))]
    d = r.get("dpdm")
    if d and d.get("rows"):
        out += ["", f"D+/D- drive ({d['pull_method']})", "", table(["Drive D+", "Drive D-", "D+", "D-", "VBUS max", "HID rx"],
                [[x["drive_dp"], x["drive_dm"], volts(x["bus_dp_mv"]), volts(x["bus_dm_mv"]), volts(x["vbus_max_mv"]),
                  "".join(n for n, k in (("D+", "rx_dp"), ("D-", "rx_dm")) if x["hid"][k]) or "-"] for x in d["rows"]],
                right=("D+", "D-", "VBUS max"))]
    cc = r.get("cc")
    if cc and cc.get("rows"):
        out += ["", "CC pins" + ("" if cc["refusal"] == "none" else f" (refused: {cc['refusal']})") + ("" if cc["restored"] else " (NOT RESTORED)"), "",
                table(["Rd", "CC1", "CC2", "CC1 band", "CC2 band", "VBUS"],
                      [[x["rd"], volts(x["cc1_approx_mv"]), volts(x["cc2_approx_mv"]), x["bc_lvl"]["cc1_band"], x["bc_lvl"]["cc2_band"], volts(x["vbus_mv"])]
                       for x in cc["rows"]], right=("CC1", "CC2", "VBUS"))]
    em = r.get("emarker")
    if em and em.get("valid"):
        out += ["", f"E-marker sniffed: {em['num_vdos']} VDOs" + "".join(f" {v}" for v in em["vdos"] if isinstance(v, str))]
    return "\n".join(out)


def _wh(uwh):
    return f"{uwh / 1e6:.3f}Wh"


def _hms(s):
    return f"{s // 3600}h{s // 60 % 60:02d}m{s % 60:02d}s"


def render_battery(r, where=""):
    eff = r["efficiency_permille"]
    out = [head("Battery run", f"#{r['id']}", f"{r['mode']}, {r['wiring']}", r["state"],
                f"efficiency {eff / 10:.1f}%" if eff is not None else None, f"ends under {r['end_ma']}mA for {r['end_s']}s",
                f"resumed {r['resumes']}x" if r["resumes"] else None, where), ""]
    rows = [[i + 1, p["kind"], p["end"], _hms(p["time_s"]), _wh(p["in_uwh"]), f"{p['in_uah'] / 1000:.0f}mAh", _wh(p["out_uwh"]),
             f"{p['out_uah'] / 1000:.0f}mAh", p["gaps"] or ""] for i, p in enumerate(r["phases"])]
    t = r["totals"]
    rows.append(["", "total", "", _hms(t["time_s"]), _wh(t["in_uwh"]), f"{t['in_uah'] / 1000:.0f}mAh", _wh(t["out_uwh"]), f"{t['out_uah'] / 1000:.0f}mAh", ""])
    out.append(table(["Phase", "Kind", "End", "Time", "In", "In", "Out", "Out", "Gaps"], rows, right=("Phase", "Time", "In", "Out", "Gaps")))
    if r["resumes"]:
        out += ["", f"At least {r.get('gap_s', 0)}s not measured: each resume also lost the off time."]
    out += ["", f"Charge ratio {r['charge_ratio_permille'] / 10:.1f}% (mAh). Curve: {len(r['curve'])} points every {r['curve_interval_s']}s (--json has them)."]
    return "\n".join(out)


def render_text_record(r, where=""):
    return head("Text", where) + "\n\n" + r["text"]


RENDERERS = {"ID": render_identity, "identity": render_identity, "BI": render_boot, "boot": render_boot, "EMK": render_emarker,
             "emarker": render_emarker, "PDC": render_pdcaps, "pdcaps": render_pdcaps, "CARD": render_card, "card": render_card,
             "LOG": render_log, "LOOP": render_loop, "BATT": render_battery, "PDS": render_pdspec, "pdspec": render_pdspec,
             "text": render_text_record}


def render(res):
    """A decode_texts result, a decode_link result or a list of link results -> Markdown text."""
    if isinstance(res, list):
        return "\n\n---\n\n".join(render(x) for x in res)
    if "record_kind" in res:   # a link
        kind, where = res["record_kind"], f"link {res['version']}{res['kind']}"
    else:
        kind = res.get("type")
        where = f"frame schema {res['schema']}, {res['parts']} part{'s' if res['parts'] != 1 else ''}" if "schema" in res else ""
        if not res.get("complete", True):
            return head("Incomplete", f"{kind}", f"have parts {', '.join(str(i) for i in res.get('have', []))}", f"missing {', '.join(str(i) for i in res['missing'])}")
        if "decode_error" in res:
            return head(f"{kind}", where) + f"\n\nDecode error: {res['decode_error']}"
    return RENDERERS[kind](res["record"], where)
