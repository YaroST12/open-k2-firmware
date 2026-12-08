#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Build a /chargers/ list entry by hand from an old K2 backup and the run logs of the same charger test: for a charger whose card
is gone from the K2 and which cannot be tested again (the Baseus FH22 100W, 2026-11). The entry carries "imported" (the provenance:
docs/charger-tests/README.md), which the validators accept only in files committed by hand; Publish and the submission refuse it.

What comes from where (nothing is filled in that the sources do not hold):
  card        the backup's card record (tools/backup_cards.py, report_card.decode); fw = the run stream's hello firmware, fw_hash = the
              card's build token; list = the run's Source_Capabilities words from the stream's trace: the card's fingerprint is over
              the first list the source sent, the list sidecar holds the card's pdos words (a longer list that starts with it: the
              FH22 adds its AVS PDO after Sink_Capabilities_Extended), keyed by the card's fingerprint as the K2's sidecar is
  steps       the run stream's run records (run.jsonl, the same run: its end uptime must be the card's uptime_s) for the rows that ran;
              the bulk-skipped rows (no start record) take alg / group / target / current from the plan of that firmware (OLD_PLAN);
              flags (continuous, avs) from that plan, the programmable rows' continuity from the arrows of the run's summary text;
              a row's detail is its group's card detail when the row holds the group's verdict and reason, else 0; UFCS rows carry
              their mode (pack_ufcs_mode) from the run's own "[UFCS] cap" log lines. The rows are checked against the summary text.
  journal     with --journal: the run journal kept on the backup's littlefs volume (format 3, tools/lfs_extract.c) after the run
              finished; its rows must be the rebuilt rows (plan, verdict, reason) and then give detail, measured_mv and tries as the K2
              recorded them
  pdspec      a saved PD Spec result's blob (tools/pdspec_blob.decode_blob, today's decoder); it names no fingerprint (an older build)

    python3 tools/charger_import.py --backup <zip> --fp 16F36DAF --stream <run stream dir> --summary <run summary .out> \
        --pdspec <pd spec result.json> --pdspec-fw 1.0.2-62-fdef1abd --from "..." --note "..." > entry.json
"""
import argparse
import datetime
import json
import os
import re
import sys
from pathlib import Path

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import backup_cards  # noqa: E402
import pdspec_blob  # noqa: E402
from card_vid_backfill import fingerprint  # noqa: E402
from report_card import REASONS  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
CT_HPP = ROOT / "include/k2/chargertest/charger_test.hpp"
VERDICT = {"Pass": 2, "Fail": 3, "Skip": 4}   # charger_test::Verdict
ARROW = chr(0x2192)   # the summary's "from->to" mark of a continuous row


def enum_names(name):
    """The member names of "enum class <name>" in charger_test.hpp, in order (today's wire values: the runs' names map onto them)."""
    src = re.sub(r"//[^\n]*", "", CT_HPP.read_text())
    m = re.search(r"enum class " + name + r"\s*:\s*uint8_t\s*\{(.*?)\};", src, re.S)
    if not m:
        raise SystemExit(f"{CT_HPP}: no enum class {name}")
    return [x.split("=")[0].strip() for x in m.group(1).split(",") if x.strip()]


ALG, GROUP, REASON = enum_names("Algorithm"), enum_names("Group"), enum_names("Reason")


def pack_ufcs_mode(lo, hi, lo_ma, hi_ma):
    """charger_test.hpp pack_ufcs_mode: 9 bits each of 100 mV, 7 bits each of 50 mA."""
    f = lambda v, u, lim: 0 if v <= 0 else min(v // u, lim)
    return f(lo, 100, 511) | f(hi, 100, 511) << 9 | f(lo_ma, 50, 127) << 18 | f(hi_ma, 50, 127) << 25


# The 1.0.2-128 plan (src/chargertest/charger_test.cpp of that commit) per legacy algorithm: (target mV, current mA, continuous) per
# row in plan order. The rows a bulk skip names without a start record take their target and current from here.
OLD_PLAN = {
    "Fcp": [(5000, 0, 0), (9000, 0, 1), (12000, 0, 1)],
    "Scp": [(5000, 0, 0), (10000, 2250, 0), (4500, 5000, 0), (5000, 4500, 0)],   # no adapter limits read: the fixed four
    "Afc": [(9000, 0, 0), (12000, 0, 1)],
    "Vooc": [(5000, 0, 0)], "SuperVooc": [(5000, 0, 0)], "SuperVooc65": [(5000, 0, 0)],
    "Vivo": [(5000, 0, 0), (9000, 0, 0), (11000, 0, 0), (5000, 0, 0)],
    "Qc2": [(5000, 0, 0), (9000, 0, 1), (12000, 0, 1)],
    "Qc2ClassB": [(20000, 0, 1)],                                                   # continuous: QC2 is in the plan
    "Qc3": [(5000, 0, 0), (9000, 0, 1), (12000, 0, 1), (9000, 0, 1), (5000, 0, 1)],
    "Qc3ClassB": [(5000, 0, 1), (12000, 0, 1), (20000, 0, 1), (12000, 0, 1), (5000, 0, 1)],
    "Qc3Plus": [(5000, 0, 0), (9000, 0, 1), (12000, 0, 1), (9000, 0, 1), (5000, 0, 1)],
}
# The plan order of 1.0.2-128 for the algorithms with rows but no start record of their own (a unit skipped whole).
NEXT_UNIT = {"Afc": "Vooc", "Vooc": "SuperVooc", "SuperVooc": "SuperVooc65", "SuperVooc65": "Vivo", "Pd3Fixed": "Epr", "Pps": "EprAvs"}
# The summary text's unit names (its "- NAME: ..." lines) per algorithm, for the row counts.
SUMMARY_NAME = {"Fcp": "FCP", "Scp": "SCP", "Afc": "AFC", "Vooc": "VOOC", "Vivo": "VIVO", "Qc2": "QC2", "Qc3": "QC3", "Qc3ClassB": "QC3B",
                "Ufcs": "UFCS"}
CARD_GROUP = {"Pd": "PD", "Qc2": "QC2", "Qc3": "QC3", "Qc3Plus": "QC3+", "Afc": "AFC", "Fcp": "FCP", "Scp": "SCP", "Vooc": "VOOC",
              "SuperVooc": "SVOOC", "SuperVooc65": "SVOOC65", "Ufcs": "UFCS", "Vivo": "VIVO"}
GROUP_OF = {"Qc2ClassB": "Qc2", "Qc3ClassB": "Qc3", "Pd2Fixed": "Pd", "Pd3Fixed": "Pd", "Epr": "Pd", "SprAvs": "Pd", "Pps": "Pd", "EprAvs": "Pd"}


def jsonl(p):
    with open(p) as f:
        return [json.loads(x) for x in f if x.strip()]


def run_rows(stream):
    """The rows of the run stream: {index: {...}} from the start / request / end records and the bulk skips, and the run end record.
    A bulk skip logged before rows were added mid-run names old indices: the start records' indices win (final numbering)."""
    rows, end = {}, None
    for r in jsonl(Path(stream) / "run.jsonl"):
        t = r["text"]
        if m := re.match(r"row (\d+) start group=(\w+) algo=(\w+) pos=(\d+)$", t):
            rows.setdefault(int(m[1]), {}).update(group=m[2], alg=m[3], pos=int(m[4]))
        elif m := re.match(r"row (\d+) end (\w+) reason=(\w+) measured=(\d+) mV$", t):
            rows.setdefault(int(m[1]), {}).update(verdict=m[2], reason=m[3], measured=int(m[4]))
        elif m := re.match(r"row (\d+) request tries=(\d+) (\d+) mV (\d+) mA$", t):
            rows.setdefault(int(m[1]), {}).update(tries=int(m[2]), mv=int(m[3]), ma=int(m[4]))
        elif m := re.match(r"rows? (\d+)(?:\.\.(\d+))? end (\w+) reason=(\w+)", t):
            for i in range(int(m[1]), int(m[2] or m[1]) + 1):
                rows.setdefault(i, {}).setdefault("bulk", []).append((m[3], m[4]))
        elif t.startswith("run end"):
            end = r
    return rows, end


def summary_groups(text):
    """{NAME: [item text, ...]} of the run summary's "- NAME: a, b, c" lines."""
    out = {}
    for ln in text.splitlines():
        if m := re.match(r"- ([^:]+): (.*)$", ln):
            out[m[1]] = [x.strip() for x in m[2].split(", ")]
    return out


def source_caps(stream):
    """[(spec_rev, [words])] of every distinct Source_Capabilities the stream's trace received (RX SOP), in order."""
    out = []
    for r in jsonl(Path(stream) / "trace.jsonl"):
        if r.get("type") != "RX" or "Source_Capabilities" not in r.get("text", "") or "SOP " not in r["text"]:
            continue
        b = bytes.fromhex(r["raw"])
        hdr = b[1] | b[2] << 8   # token, header, objects, CRC (k2_remote _rx)
        n, rev = hdr >> 12 & 7, hdr >> 6 & 3
        words = [int.from_bytes(b[3 + 4 * i:7 + 4 * i], "little") for i in range(n)]
        if (rev, words) not in out:
            out.append((rev, words))
    return out


def pdo_mw(w):
    """The PDO's largest power in mW (fixed: V x I, PPS: max V x I, SPR AVS: 20 V x its 15-20 V current)."""
    t = w >> 30
    if t == 0:
        return (w >> 10 & 0x3FF) * 50 * (w & 0x3FF) * 10 // 1000
    if t == 3 and (w >> 28 & 3) == 0:
        return (w >> 17 & 0xFF) * 100 * (w & 0x7F) * 50 // 1000
    if t == 3 and (w >> 28 & 3) == 2:
        return 20000 * (w & 0x3FF) * 10 // 1000
    return 0


def ufcs_caps(stream):
    caps = []
    for r in jsonl(Path(stream) / "log.jsonl"):
        if m := re.match(r"\[UFCS\] cap \d+: (\d+)-(\d+)mV (\d+)-(\d+)mA", r["text"]):
            c = tuple(int(x) for x in m.groups())
            if c not in caps:
                caps.append(c)
    return caps


def ufcs_modes(caps):
    """The mode each UFCS row samples, 1.0.2-128 plan: the home mode's 5 V, then each mode's bottom / mid / top (a level equal to
    the one before is not repeated), the home mode's 5 V back."""
    if not caps:
        return []
    by_min = sorted(caps)
    home = by_min[0]
    for c in by_min:
        if c[0] <= 5000 <= c[1]:
            home = c
    out, last = [home], 5000
    for c in by_min:
        bottom, top = c[0], c[1]
        mid = (bottom + top) // 2 // 100 * 100
        for mv in [bottom] + ([mid] if bottom < mid < top else []) + ([top] if top > bottom else []):
            if mv != last:
                last = mv
                out.append(c)
    if last != 5000:
        out.append(home)
    return out


def build_steps(rows, total, card, pdos, summary, caps):
    """Today's step records (report_card.decode_steps keys) of rows 0..total-1, in run order."""
    sg = summary_groups(summary)
    steps, unit_pos, prev = [], {}, None
    modes = ufcs_modes(caps)
    for i in range(total):
        r = rows.get(i, {})
        if "alg" in r:
            alg = r["alg"]
        else:   # no start record: the unit before it goes on (its later rows), or the next unit in plan order when that one is full
            alg = prev if prev in OLD_PLAN and unit_pos.get(prev, 0) < len(OLD_PLAN[prev]) else NEXT_UNIT.get(prev)
            if alg is None:
                raise SystemExit(f"row {i}: no start record and no plan row after {prev}")
        prev = alg
        k = unit_pos.get(alg, 0)
        unit_pos[alg] = k + 1
        group = r.get("group") or GROUP_OF.get(alg, alg)
        if "verdict" in r:
            verdict, reason = r["verdict"], r["reason"]
        elif r.get("bulk"):
            verdict, reason = r["bulk"][-1]
        elif alg in ("Epr", "EprAvs"):
            verdict, reason = "Skip", "NoOffer"   # the summary's "Not advertised" units: no EPR on the list
        else:
            raise SystemExit(f"row {i} ({alg}): no end record")
        s = {"alg": ALG.index(alg), "group": GROUP.index(group), "pos": r.get("pos", 0), "flags": 0, "pdo": 0,
             "verdict": VERDICT[verdict], "mv": r.get("mv", 0), "measured_mv": r.get("measured", 0), "ma": r.get("ma", 0),
             "reason": REASON.index(reason), "detail": 0, "tries": r.get("tries", 0)}
        if alg in OLD_PLAN:
            mv, ma, cont = OLD_PLAN[alg][k]
            if "mv" not in r:
                s["mv"], s["ma"] = mv, ma
            elif r["mv"] != mv:
                raise SystemExit(f"row {i} ({alg} #{k}): ran {r['mv']} mV, the plan says {mv}")
            s["flags"] = cont
        elif alg == "Ufcs":
            s["flags"] = 1 if k else 0
            if modes:
                if len(modes) <= k:
                    raise SystemExit(f"row {i}: UFCS row {k} past the {len(modes)} planned")
                s["pdo"] = pack_ufcs_mode(*modes[k])
        elif group == "Pd" and s["pos"]:
            s["pdo"] = pdos[s["pos"] - 1]
            if alg == "SprAvs":
                s["flags"] |= 2
        g = card["groups"].get(CARD_GROUP[group], {})
        if g.get("detail") and g.get("verdict") == ("pass", "fail", "skip")[s["verdict"] - 2] and REASONS[s["reason"]] == g.get("reason", ""):
            s["detail"] = g["detail"]
        steps.append(s)
    # the programmable rows' continuity: the summary's "from->to" items (a plain "13V" starts from 5 V or a fresh contract)
    for alg, head in (("SprAvs", "AVS "), ("Pps", "PPS ")):
        idx = [i for i, s in enumerate(steps) if s["alg"] == ALG.index(alg)]
        if not idx:
            continue
        name = next((n for n in sg if n.startswith(head)), None)
        items = sg.get(name or "", [])
        if len(items) != len(idx):
            raise SystemExit(f"{alg}: {len(idx)} rows, the summary lists {len(items)}: {items}")
        for i, it in zip(idx, items):
            if ARROW in it:
                steps[i]["flags"] |= 1
    return steps


JR_SECTIONS = ("pd", "pps", "qc", "oem", "ext")   # charger_journal.hpp format 3 (1.0.2-128): /jr/<name>.sec, in this order
JR_PLAN = ("alg", "group", "pos", "mv", "ma", "flags", "pdo", "verdict", "reason")   # what the stream rebuild must match


def jr_record(b, kind):
    """A journal record (0xA5, type, len, 0, payload, crc16 LE over bytes 0..3+len): its payload, CRC-checked."""
    if len(b) < 6 or b[0] != 0xA5 or b[1] != kind or len(b) < 6 + b[2] or \
            backup_cards.crc16(b[:4 + b[2]]) != int.from_bytes(b[4 + b[2]:6 + b[2]], "little"):
        raise SystemExit(f"journal record type {kind}: bad")
    return b[4:4 + b[2]]


def journal_steps(d):
    """The charger test's own rows from the run journal of the backup (tools/lfs_extract.c writes /jr/x.sec as jr_x.sec): format 3,
    the plan order from the header; a run that did not finish, a bad CRC or a section the header does not name is refused."""
    d = Path(d)
    h = jr_record((d / "jr_h.rec").read_bytes(), 1)
    if h[8] != 3:
        raise SystemExit(f"journal format {h[8]}: only format 3 (1.0.2) is read")
    jr_record((d / "jr_fin.rec").read_bytes(), 4)   # the run finished
    total = int.from_bytes(h[10:12], "little")
    rows = []
    for n, name in enumerate(JR_SECTIONS):
        b = (d / f"jr_{name}.sec").read_bytes()
        cnt = int.from_bytes(h[30 + 6 * n:32 + 6 * n], "little")
        if b[0] != n or b[1] != cnt or len(b) != 8 + 18 * cnt or backup_cards.crc16(b[:6] + b[8:]) != int.from_bytes(b[6:8], "little") \
                or b[2:6] != h[32 + 6 * n:36 + 6 * n]:
            raise SystemExit(f"journal section {name}: not the one its header names")
        for i in range(cnt):
            r = b[8 + 18 * i:26 + 18 * i]
            u16 = lambda o: int.from_bytes(r[o:o + 2], "little")  # noqa: E731
            rows.append({"alg": r[1], "group": r[0], "pos": r[2], "flags": r[12], "pdo": int.from_bytes(r[14:18], "little"),
                         "verdict": r[3], "mv": u16(4), "measured_mv": u16(8), "ma": u16(6), "reason": r[10], "detail": r[11],
                         "tries": r[13]})
    order = list(h[60:60 + total])
    if len(rows) != total or sorted(order) != list(range(total)):
        raise SystemExit("journal: the plan order is not the rows")
    return [rows[i] for i in order]


def take_journal(steps, jr):
    """The journal's rows replace the rebuilt ones when they are the same plan with the same results: the rebuild (stream + summary)
    binds the journal to this card's run, the journal brings what the stream lacks (detail, measured_mv, tries)."""
    if len(jr) != len(steps):
        raise SystemExit(f"journal has {len(jr)} rows, the run {len(steps)}")
    for i, (a, b) in enumerate(zip(jr, steps)):
        bad = [k for k in JR_PLAN if a[k] != b[k]]
        if bad:
            raise SystemExit(f"journal row {i} is not the run's: {', '.join(f'{k} {a[k]} != {b[k]}' for k in bad)}")
    return [{k: a[k] for k in b} for a, b in zip(jr, steps)]


def check_against_summary(steps, summary):
    """The tally line and the per-unit row counts of the run summary must match the rows."""
    m = re.search(r"(\d+) pass, (\d+) fail, (\d+) skip", summary)
    tally = [sum(1 for s in steps if s["verdict"] == v) for v in (2, 3, 4)]
    if not m or [int(x) for x in m.groups()] != tally:
        raise SystemExit(f"rows tally {tally} != the summary's {m.groups() if m else None}")
    sg = summary_groups(summary)
    for alg, name in SUMMARY_NAME.items():
        n = sum(1 for s in steps if s["alg"] == ALG.index(alg))
        if name in sg and len(sg[name]) != n:
            raise SystemExit(f"{name}: {n} rows, the summary lists {len(sg[name])}")
    return tally


def main(argv=None):
    p = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    p.add_argument("--backup", required=True)
    p.add_argument("--fp", required=True)
    p.add_argument("--stream", required=True, help="the run's stream directory (run.jsonl, log.jsonl, meta.json)")
    p.add_argument("--summary", required=True, help="the run's summary text (ct_start output)")
    p.add_argument("--journal", help="the backup's run journal, extracted (host-build/lfs_extract <flash.bin> <dir>)")
    p.add_argument("--pdspec", help="a saved PD Spec result (format 1: blob_hex)")
    p.add_argument("--pdspec-fw", help="the firmware that ran it")
    p.add_argument("--from", dest="src", required=True)
    p.add_argument("--note", required=True)
    p.add_argument("--today", default=datetime.date.today().isoformat())
    a = p.parse_args(argv)

    v = backup_cards.cards(backup_cards.read_flash(a.backup)).get(int(a.fp, 16))
    if not v:
        raise SystemExit(f"{a.backup}: no card {a.fp}")
    card = dict(v[-1]["card"])
    if v[-1]["deep"]:
        raise SystemExit("the card has a Deep block: not handled here (decode it with report_card.decode_deep)")
    meta = json.load(open(Path(a.stream) / "meta.json"))
    fw = re.sub(r"-g([0-9a-f]{8})$", r"-\1", meta["hello"]["firmware"].lstrip("v"))
    if not fw.lower().endswith(card["fw"].lower()):
        raise SystemExit(f"the stream's firmware {fw} is not the card's build {card['fw']}")
    rows, end = run_rows(a.stream)
    if end is None or abs(end["t_ms"] / 1000 - card.get("uptime_s", -9)) >= 2:   # the card's save follows the run end
        raise SystemExit(f"the stream's run end ({end and end['t_ms']} ms) is not the card's run (uptime {card.get('uptime_s')} s)")
    total = int(re.search(r"rows_finished=(\d+)", end["text"])[1])
    caps = source_caps(a.stream)
    key = next((w for rev, w in caps if f"{fingerprint(w, rev):08X}" == card["fp"]), None)
    if key is None:
        raise SystemExit("no Source_Capabilities of the stream has the card's fingerprint")
    words = next((w for _, w in caps if len(w) == card["pdos"] and w[:len(key)] == key), None)
    if words is None:
        raise SystemExit(f"no Source_Capabilities of the stream has the card's {card['pdos']} PDOs starting with its fingerprinted list")
    summary = open(a.summary).read()
    steps = build_steps(rows, total, card, words, summary, ufcs_caps(a.stream))
    check_against_summary(steps, summary)
    if a.journal:
        steps = take_journal(steps, journal_steps(a.journal))

    mw = max(pdo_mw(w) for w in words)
    cable = card.get("cable") or {}
    lst = {"cls": "5A" if cable.get("max_ma", 0) > 3000 else "plain", "n": len(words), "fp": int(card["fp"], 16), "sid": 0,
           "w": (mw + 500) // 1000, "pdos": words}
    card.update(fw=fw, fw_hash=card["fw"], list=lst, cable_seen=None,
                pd_spec={"fw": a.pdspec_fw, "cable_seen": None} if a.pdspec else None, identity=None)
    spec = pdspec_blob.decode_blob(bytes.fromhex(json.load(open(a.pdspec))["blob_hex"])) if a.pdspec else None
    date = datetime.datetime.fromtimestamp(end["wall"]).date().isoformat()
    entry = {"exported": a.today, "card": card, "steps": steps, "deep": None, "lists": [dict(lst, no=card["no"])], "pdspec": spec,
             "imported": {"from": a.src, "fw": fw, "date": date, "note": a.note}}
    json.dump(entry, sys.stdout, indent=1)
    print()
    return 0


if __name__ == "__main__":
    sys.exit(main())
