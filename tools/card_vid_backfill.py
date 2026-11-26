#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Report-card VID/PID backfill from recorded runs (host only, never touches the K2).

Cards saved before the identity-probe fix carry vid = pid = 0. A k2_stream recording (trace.jsonl, one PD black-box
record per line with its raw payload) can still hold both halves for a charger: its Source_Capabilities (raw PDOs and
spec revision, hashed exactly as report_card::fingerprint) and the source's own SOP Discover_Identity ACK. Both must sit
in the same attach session (between CC detach records). Only an RX on SOP with the source power role counts: the K2's
own ACKs (TX), a sink's ACKs, SOP'/SOP'' answers and a 0/FFFF VID are never an identity.

  card_vid_backfill.py --cards cards.json DIR... [--json OUT]    table: matched / conflicting / no evidence
  card_vid_backfill.py --check DIR...                             oracle: [CARD] save fp lines vs the hashed caps

Dry run only: it prints the `k2_remote cards set-id` commands for the matched cards, it never runs them.
"""
import argparse
import json
import sys
from pathlib import Path

T_RX, T_CC = "RX", "CC"
SOP_TOKEN = 0xE0
MSG_SOURCE_CAPS, MSG_VDM = 1, 15


def fnv_step(h, b):
    return ((h ^ b) * 16777619) & 0xFFFFFFFF


def fingerprint(pdos, spec_rev):
    """report_card::fingerprint (src/chargertest/report_card.cpp): FNV-1a over the PDO words (LE) then the spec rev."""
    h = 2166136261
    for p in pdos:
        for i in range(4):
            h = fnv_step(h, (p >> (8 * i)) & 0xFF)
    h = fnv_step(h, spec_rev & 0xFF)
    return h or 1


def _rx(payload):
    """An RX record payload: token(1) header(2) objects(4 * n) crc(4) -> (token, header, [objects]) or None."""
    if len(payload) < 7:
        return None
    tok, header = payload[0], payload[1] | payload[2] << 8
    n = header >> 12 & 7
    if len(payload) < 3 + 4 * n + 4:
        return None
    objs = [int.from_bytes(payload[3 + 4 * i:7 + 4 * i], "little") for i in range(n)]
    return tok, header, objs


def source_caps(rec):
    """(pdos, spec_rev) of a SOP Source_Capabilities from the source, else None."""
    r = _rx(rec)
    if not r:
        return None
    tok, h, objs = r
    if tok & 0xE0 != SOP_TOKEN or h >> 15 & 1 or (h & 0x1F) != MSG_SOURCE_CAPS or not objs or not h >> 8 & 1:
        return None
    return objs, h >> 6 & 3


def source_identity(rec):
    """(vid, pid) of a SOP Discover_Identity ACK sent by the source, else None."""
    r = _rx(rec)
    if not r:
        return None
    tok, h, objs = r
    if tok & 0xE0 != SOP_TOKEN or h >> 15 & 1 or (h & 0x1F) != MSG_VDM or not h >> 8 & 1 or len(objs) < 4:
        return None
    vdm = objs[0]
    if vdm >> 16 != 0xFF00 or not vdm >> 15 & 1 or vdm & 0x1F != 1 or (vdm >> 6 & 3) != 1:
        return None
    vid, pid = objs[1] & 0xFFFF, objs[3] >> 16
    if vid in (0, 0xFFFF):
        return None
    return vid, pid


def sessions(trace_path):
    """Attach sessions of one trace.jsonl: [{"fps": {fp: line}, "ids": [(vid, pid, line)], "t0", "t1"}]."""
    out, cur = [], None

    def new(t):
        s = {"fps": {}, "ids": [], "t0": t, "t1": t}
        out.append(s)
        return s

    last_t = None
    with open(trace_path, errors="replace") as f:
        for ln, line in enumerate(f, 1):
            try:
                ev = json.loads(line)
            except ValueError:
                continue
            if ev.get("kind") not in (None, "trace") or "type" not in ev:
                continue
            t = ev.get("t_ms") or 0.0
            if cur is None or (last_t is not None and t + 1000 < last_t):   # first record, or a reboot (time ran back)
                cur = new(t)
            last_t = t
            try:
                p = bytes.fromhex(ev.get("raw") or "")
            except ValueError:
                continue
            if ev["type"] == T_CC and p[:1] == b"\x00":   # detach: the next records are another attach
                cur["t1"] = t
                cur = new(t)
                continue
            cur["t1"] = t
            if ev["type"] != T_RX:
                continue
            c = source_caps(p)
            if c:
                cur["fps"].setdefault(fingerprint(*c), ln)
                continue
            i = source_identity(p)
            if i:
                cur["ids"].append((i[0], i[1], ln))
    return [s for s in out if s["fps"] or s["ids"]]


def trace_files(dirs):
    seen = set()
    for d in dirs:
        d = Path(d)
        for p in sorted([d] if d.is_file() else d.rglob("trace.jsonl")):
            rp = p.resolve()
            if rp not in seen and p.stat().st_size:
                seen.add(rp)
                yield p


def evidence(dirs):
    """fp -> {(vid, pid): [evidence "file:line"]} over every session that holds both."""
    ev = {}
    for tf in trace_files(dirs):
        for s in sessions(tf):
            if not s["fps"] or not s["ids"]:
                continue
            for fp in s["fps"]:
                for vid, pid, ln in s["ids"]:
                    ev.setdefault(fp, {}).setdefault((vid, pid), []).append(f"{tf}:{ln}")
    return ev


def classify(cards, ev):
    rows = []
    for c in sorted(cards, key=lambda c: c["no"]):
        fp = int(c["fp"], 16)
        found = ev.get(fp, {})
        row = {"no": c["no"], "fp": c["fp"], "vid": c.get("vid", 0), "pid": c.get("pid", 0)}
        if c.get("vid") or c.get("pid"):
            row["status"] = "has id"
        elif not found:
            row["status"] = "no evidence"
        elif len(found) > 1:
            row["status"] = "conflicting"
            row["candidates"] = {f"{v:04X}:{p:04X}": e[0] for (v, p), e in sorted(found.items())}
        else:
            (vid, pid), e = next(iter(found.items()))
            row.update(status="matched", new_vid=vid, new_pid=pid, evidence=e[0], sessions=len(e))
        rows.append(row)
    return rows


def card_saves(log_path):
    """[CARD] save #N fp=XXXXXXXX lines of a log.jsonl: [(t_ms, fp)]."""
    out = []
    with open(log_path, errors="replace") as f:
        for line in f:
            if "[CARD] save" not in line or "fp=" not in line:
                continue
            try:
                ev = json.loads(line)
                out.append((ev.get("t_ms") or 0.0, int(ev["text"].split("fp=")[1].split()[0], 16)))
            except (ValueError, KeyError, IndexError):
                continue
    return out


def check(dirs):
    """Oracle: every [CARD] save fp in a recording must be one of the fingerprints hashed from its trace."""
    hit = miss = 0
    misses = []
    for tf in trace_files(dirs):
        log = tf.with_name("log.jsonl")
        if not log.exists():
            continue
        saves = card_saves(log)
        if not saves:
            continue
        fps = set()
        for s in sessions(tf):
            fps |= set(s["fps"])
        for _, fp in saves:
            if fp in fps:
                hit += 1
            else:
                miss += 1
                misses.append(f"{log}: fp={fp:08X}")
    return hit, miss, misses


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("dirs", nargs="+", help="run directories (searched for trace.jsonl)")
    ap.add_argument("--cards", help="k2_remote cards export JSON")
    ap.add_argument("--check", action="store_true", help="oracle: card save fps vs hashed caps")
    ap.add_argument("--json", help="write the rows as JSON")
    a = ap.parse_args(argv)
    if a.check:
        hit, miss, misses = check(a.dirs)
        print(f"card saves matched by a hashed Source_Capabilities: {hit}, missed: {miss}")
        for m in misses[:20]:
            print("  miss", m)
        return 0 if miss == 0 else 1
    if not a.cards:
        ap.error("--cards is required without --check")
    cards = json.load(open(a.cards))
    rows = classify(cards, evidence(a.dirs))
    for r in rows:
        if r["status"] == "matched":
            print(f"{r['no']:3} {r['fp']} matched     {r['new_vid']:04X}:{r['new_pid']:04X}  "
                  f"({r['sessions']} session(s)) {r['evidence']}")
        elif r["status"] == "conflicting":
            print(f"{r['no']:3} {r['fp']} conflicting " + ", ".join(f"{k} {v}" for k, v in r["candidates"].items()))
        else:
            print(f"{r['no']:3} {r['fp']} {r['status']}")
    print("\n# dry run: apply on the K2 with")
    for r in rows:
        if r["status"] == "matched":
            print(f"python3 tools/k2_remote.py cards set-id {r['no']} --vid 0x{r['new_vid']:04X} --pid 0x{r['new_pid']:04X}")
    if a.json:
        with open(a.json, "w") as f:
            json.dump(rows, f, indent=1)
    return 0


if __name__ == "__main__":
    sys.exit(main())
