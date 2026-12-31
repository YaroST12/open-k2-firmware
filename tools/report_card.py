#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Decode a charger report card (the 144 byte payload of include/k2/chargertest/report_card.hpp) into the dict that
src/chargertest/report_card_json.cpp writes, so `k2_remote.py cards export` and the firmware agree.

Usage: report_card.py PAYLOAD.hex   (prints the JSON)
The name tables mirror src/chargertest/charger_test.cpp; tests/test_report_card_py.py parses that file and compares.
"""
import json
import sys

import gen_vendors   # tools/vendors.csv, the one vendor table

PAYLOAD = 198   # v8 size, kept for the QR expand path; v9 cards are 214, v10 250
PAYLOAD_V9 = 214   # v9: + the 16-byte spread block at V9_AT
PAYLOAD_V10 = 250   # v10: + the 36-byte deep-sweep summary at V10_AT
PAYLOAD_V7 = 196
PAYLOAD_V6 = 190
UFCS_AT = 178   # v6: 4 modes of u24 (lo_dv 8 bits, hi_dv 9 bits, current in 50 mA units 7 bits); hi_dv 0 = unused slot
REPEAT_AT = 190   # v7: times u8, last_boots u16, last_uptime_s u24 (a v6 payload has its CRC here: read only when b[33] >= 7)
V8_AT = 196     # v8: rebalanced u8 + spare (a v7 payload ends at 196: its CRC sits here and is not read)
V9_AT = 198     # v9: 4 ranges x 4 levels of int8 mV setpoint error, -128 = none (a v8 payload ends at 198: its CRC is not read)
V10_AT = 214    # v10: 4 ranges x 9 bytes deep-sweep summary (int8 min/max/worst mV, then 5 x 9-bit 100 mV fields in 6 bytes)
MAX_UFCS = 4
ALGORITHMS = ["PD2.0 fixed", "PD3.x fixed", "PD3.1+ EPR", "PD3.2+ SPR AVS", "PPS (PD3.x)",
              "QC2", "QC3", "QC3+", "AFC", "FCP", "SCP", "VOOC 5V handshake", "SVOOC 5V handshake",
              "SVOOC65 5V handshake", "UFCS", "VIVO", "PD3.0 revision", "PD3.1 revision", "PD3.2 revision", "EPR AVS",
              "QC2 Class B", "QC3 Class B"]
GROUPS = ["PD", "QC2", "QC3", "QC3+", "AFC", "FCP", "SCP", "VOOC", "SVOOC", "SVOOC65", "UFCS", "VIVO"]
REASONS = ["", "disabled", "not advertised", "over voltage cap", "not implemented", "confirm no load",
           "no power monitor", "no source", "load attached", "tool busy", "fake offers",
           "request failed", "timeout", "voltage outside band", "hard reset", "source lost",
           "cancelled", "5V release failed", "offers changed", "PD active: use QC port",
           "revision cannot be forced", "select at least one test", "physical cable limit", "unsupported PDO layout",
           "charger stayed in PD", "rebooted during request", "rebooted during handover", "EPR entry refused", "no contract", "source shut off (needs replug)", "no PD after re-attach", "VBUS cut, source recovered", "blocked by PD", "no QC3+ response", "rebooted 3x", "needs external power", "PD gave up before START", "Class A only (no 20 V)", "not unlocked", "20 V via QC3 only", "PD only (output off)", "capped below target", "withdrawn by source", "wrong voltage on 5V contract", "needs load", "floored above target", "step resolution", "HID-cable loop: 5V lock", "advertised", "light run: not asked", "port cuts without load", "output folds back", "Xiaomi chain", "transition check", "D+/D- open: flip or data cable", "VID not OPPO/OnePlus/vivo", "no VBUS with OPPO cable", "output dips", "VBUS lost, no handshake", "no QC2 level", "floor above QC3 min", "floor above SCP min", "max current failed"]
STATES = ["Setup", "Verify 5V", "Negotiating", "Hold", "Return to 5V", "Complete", "Stopped",
          "UNSAFE: unplug source", "Detach charger", "Initializing...", "SVOOC ceiling", "PD spec"]
HANDOVER = ["not tried", "fell back", "stayed PD", "fault", "reboot", "in PD contract", "dark"]
VERDICT = ["none", "pass", "fail", "skip"]
LEVELS = ["medium", "light", "deep", "old"]   # charger_test::Level, the wire values (0 = Medium; 3 = a retired preset, old cards only)
MAX_RANGES = 4
# What a group's detail byte means: pd::Err (stored as 128 + err) and pd::SinkResult for PD, fc::Fail for the rest.
# Mirrors fc::name(Fail), pd::err_name and pd::result_name; tests/test_report_card_py.py parses those and compares.
FC_FAILS = ["none", "need confirm", "over limit", "no power monitor", "busy", "unsupported", "no handshake",
            "no response", "voltage not reached", "overvoltage", "source lost", "aborted", "PD or load active",
            "no answer", "handshake ok", "detected", "acked, no change", "set not taken", "no VBUS", "no ready answer"]
PD_ERRS = ["ok", "no source capabilities", "bad PDO position", "above the voltage cap", "bad voltage",
           "live sink attached", "busy", "PDO advertises no current"]
SINK_RESULTS = ["none", "ok", "rejected", "source busy", "timeout", "no GoodCRC", "hard reset", "soft reset",
                "dropped to 5V", "over the cap", "EPR refused", "bad choice", "not offered"]
# Step.detail of an EPR skip, above 128 + pd::Err; mirrors ct::epr_detail_name(), tests/test_report_card_py.py compares.
EPR_DETAILS = {136: "cause unknown", 137: "cable not EPR capable", 138: "no VCONN from source",
               139: "no EPR bit in RDO", 140: "source busy, retry", 141: "no EPR bit in PDO", 142: "invalid reason", 143: "invalid reason",
               144: "EPR: above K2's 36V monitor", 145: "EPR: above K2's 48V monitor", 146: "EPR: above the K2's monitor",
               147: "EPR offered: needs EPR cable", 148: "EPR list withheld: cable-gated",
               149: "cause unknown", 150: "cable not EPR capable",
               151: "no VCONN from source", 152: "no EPR bit in RDO",
               153: "source busy, retry", 154: "no EPR bit in PDO",
               155: "not unlocked (no OEM chain)", 156: "not unlocked (chain unfinished)", 157: "not unlocked (3 A cable)",
               158: "not unlocked (vendor not accepted)", 159: "not unlocked (source reset)"}
FORMAT = 17   # payload byte 33: 17 = the block may carry the SCP sweep section (no payload change), 16 = the block's spec part may carry the caps power rule cells (form 31: a cell count and the ranges bit), 15 = the block's spec part may carry the PDO order cell (forms 29 / 30), 14 = per-step record keyed card_no | 0x8000 (no payload change), 13 = the block's spec part may carry each range's word (form 28), 12 = the block may carry the Xiaomi section, on a card of any level (no payload change), 11 = the record is v10's and a Deep run's blob (decode_deep) travels beside it, 0 = first cards (u16 mV max, plain detail), 1 = 9+9 bit 100 mV voltages, 6 bit detail, ... 7 = repeat counter, 8 = + the re-balance count at V8_AT, 9 = + the spread block at V9_AT, 10 = + the deep-sweep summary at V10_AT, 11 = the Deep block beside the record
             # 2 = byte 54 pdp_w and byte 55 flags (bit0 name_auto),
             # 3 = range lo bits 9..15 = APDO max current (50 mA), flags bits 1..7 = highest fixed PDO current (50 mA),
             # 4 = per-EPR-level verdicts (3 entries of 6 bytes: u16 dv + 4-byte group packing),
             # 5 = the 16-byte cable block at offset 162 (seq, vid/pid, max mV/mA, kind, flags),
             # 6 = the UFCS modes at offset 178 (4 x u24: lo 100 mV, hi 100 mV, current in 50 mA),
             # 7 = the repeat block at offset 190 (times, last boot, last uptime of identical re-runs)
# VID -> vendor name in capitals: the firmware's table (pd::vendor_find), read from tools/vendors.csv.
BRANDS = {r.vid: r.display for r in gen_vendors.load(gen_vendors.CSV)}


class BadCard(ValueError):
    pass


# ---- the Deep block (format 11): include/k2/chargertest/report_card_deep.hpp, tests/test_report_card_py.py compares the name tables ----
DEEP_MAX_BITS = 4020   # report_card::deep::kMaxBits (3853 before the caps power rules, 3813 before the PDO order cell, 3811 before the step tail, 3638 before the format 13 ranges, 3274 without the Xiaomi section)
DEEP_SPEC_FORM_EXT = 31   # report_card::deep::kSpecFormExt: the cell count u6 and the ranges bit follow
DEEP_DEPTHS = ((100, "100 mV"), (200, "200 mV"), (20, "Phone"), (20, "20 mV"))   # ctsweep::Depth order: the step tail's names
VERDICTS = ["pending", "running", "pass", "fail", "skip"]   # charger_test::Verdict, the Xiaomi section's verdict field
MI_BEFORE_LOST = 0xFFFFFFFF   # deep::kBeforeLost: the PDO before the chain is not known (the run resumed)
DEEP_BUCKETS = 32
DEEP_SCP_MARK = 31          # report_card::deep::kScpMark (format 17): the SCP sweep section's first five bits, no Xiaomi chain code
DEEP_SCP_HEAD_BITS = 5 + 9 + 10 + 3 + 8   # kScpHeadBits: mark, lo, n, scale, untaken
SVOOC_ENDS = ["none", "refused", "no adapter", "aborted", "time cap", "judged", "cancelled", "stopped"]   # svooc_ceiling::End
SVOOC_ABORTS = ["", "over 12V", "current", "off-script", "host gone", "no monitor", "sink", "PD", "edge storm", "no adapter", "time cap",
                "stopped", "PD lost", "PD changed"]                                                          # svooc_ceiling::abort_word
SVOOC_REFUSALS = ["none", "not confirmed", "D+/D- busy", "no host link", "no power monitor", "sink on the bottom port", "inline mode",
                  "PD contract not own 5 V", "current over 50 mA", "VBUS not 5 V", "no RAM: shared buffer in use",
                  "USB-A waiver but PD is active"]                                                         # svooc::name(Refusal)


class _Bits:
    """LSB-first bit reader over the blob's stream (the writer is report_card_deep.cpp's BitW)."""

    def __init__(self, b):
        self.b, self.pos = b, 0

    def left(self):
        return len(self.b) * 8 - self.pos

    def get(self, n):
        if n > self.left():
            raise BadCard("Deep block ends early")
        v = 0
        for i in range(n):
            v |= (self.b[self.pos >> 3] >> (self.pos & 7) & 1) << i
            self.pos += 1
        return v

    def sget(self, n):
        v = self.get(n)
        return v - (1 << n) if v >> (n - 1) else v


def decode_deep(blob, ranges=()):
    """The Deep block (u16 LE bit count, then the bits) -> {"spec": ..., "svooc": ..., "graphs": [...]} with the keys that were set.
    spec: the section's end, tally and one cell per check in grid order (the key / label / unit tables come from pdspec_blob.py, which
    parses the firmware headers); svooc: the ceiling stage; graphs: one per range with a sweep, the error in mV per bucket as
    {"mean_mv", "min_mv", "max_mv"} (None = nothing recorded there). `ranges` are the card's decoded ranges (their algorithm names the graph)."""
    blob = bytes(blob)
    if len(blob) < 3:
        raise BadCard("Deep block is empty")
    nbits = blob[0] | blob[1] << 8
    if not 0 < nbits <= DEEP_MAX_BITS or len(blob) != 2 + (nbits + 7) // 8:
        raise BadCard("Deep block length does not match its bit count")
    r = _Bits(blob[2:])
    has_spec, has_sv, mask = r.get(1), r.get(1), r.get(MAX_RANGES)
    out = {}
    if has_sv:
        end, why, asks, word, vmax, stop = r.get(3), r.get(4), r.get(3), r.get(8), r.get(9), r.get(10)
        sv = {"end": SVOOC_ENDS[end], "asks": asks, "ceiling_ma": word * 100, "vmax_mv": vmax * 100, "stop_ms": stop * 100}
        if end == 1:
            sv["why"] = SVOOC_REFUSALS[why] if why < len(SVOOC_REFUSALS) else f"#{why}"
        elif end == 3:
            sv["why"] = SVOOC_ABORTS[why] if why < len(SVOOC_ABORTS) else f"#{why}"
        out["svooc"] = sv
    if has_spec:
        import pdspec_blob as pb   # parses the firmware headers: imported here so a card without a spec section needs none of it
        s, t = pb.section_tables(), pb.load_tables()
        end, why, unconfirmed, form = r.get(3), r.get(6), r.get(1), r.get(5)
        # the form: the cells it carries and whether each range's word follows them (format 13: form 28; format 15 adds the PDO
        # order cell: form 29, 30 with the ranges; format 16: form 31, then the cell count u6 and the ranges bit)
        v1, v2 = s["cells_v1"], s["cells_v2"]
        ncells, with_ranges = {v1: (v1, False), v1 + 1: (v1, True), v1 + 2: (v2, False), v1 + 3: (v2, True)}.get(form, (0, False))
        ext = form == DEEP_SPEC_FORM_EXT
        if ext:
            ncells, with_ranges = r.get(6), bool(r.get(1))
        if v2 != v1 + 1 or not ncells or ncells > len(s["cells"]) or end >= len(s["ends"]):
            raise BadCard("Deep spec section does not match this decoder's check list")
        end_name = s["ends"][end]
        cells = []
        for i, d in enumerate(s["cells"][:ncells]):
            vi = r.get(3)
            if vi >= len(t["verdicts"]):
                raise BadCard("Deep spec verdict out of range")
            name = t["verdicts"][vi]
            cell = {"key": d["key"], "label": d["label"], "unit": d["unit"], "verdict": name}
            if name == "skip":
                k = r.get(4)
                cell["skip"] = t["skips"][k] if k < len(t["skips"]) else f"#{k}"
            elif name != "pending":
                raw = r.sget(13)
                if raw == -4096:
                    cell["value"], cell["value_text"] = pb.NEVER, "not seen"
                else:
                    v = raw * s["steps"][d["unit"]] if d["unit"] in s["steps"] else raw
                    cell["value"] = v
                    cell["value_text"] = pb.cell_text(d["key"], d["unit"], v)
                    if abs(raw) >= 4094:
                        cell["saturated"] = True
                # a fail keeps its count and place; in form 31 a note of a check that reads in words keeps its place too
                word = d["key"] == "pdo_order" or d["key"] in t["caps_keys"]
                if name == "fail" or (ext and name == "unverified" and word):
                    if name == "fail":
                        cell["fails"] = r.get(8)
                    a, b = r.get(8), r.get(8)
                    k = next(j for j, x in enumerate(t["checks"]) if x["key"] == d["key"])
                    cell["at_text"] = pb.fmt_at(k, {"key": d["key"], "a": a, "b": b})
                    if d["key"] in t["caps_keys"] and "value" in cell:
                        cell["value_text"] = pb.cell_text(d["key"], d["unit"], cell["value"], b)
            cells.append(cell)
        tally = {v: sum(1 for c in cells if c["verdict"] == v) for v in ("pass", "fail", "skip", "unverified", "pending")}
        why_text = (pb._name(t["stops"], why) if end_name in ("cancelled", "fault") else
                    pb._name(t["starts"], why) if end_name == "refused" else None)
        out["spec"] = {"end": end_name, "why": why_text, "unconfirmed": bool(unconfirmed), "tally": tally, "cells": cells}
        if with_ranges:
            out["spec"].update(_decode_spec_ranges(r, s, t))
    def buckets_of(n, e):
        out_b = []
        for _ in range(min(DEEP_BUCKETS, n)):
            m, dn, up = r.sget(8), r.get(4), r.get(4)
            out_b.append(None if m == -128 else {"mean_mv": m * e, "min_mv": (m - dn) * e, "max_mv": (m + up) * e})
        return out_b
    graphs = []
    for i in range(MAX_RANGES):
        if not mask >> i & 1:
            continue
        lo, n, sc = r.get(9), r.get(10), r.get(3)
        e = 1 << sc
        g = {"range": i, "lo_mv": lo * 100, "n": n, "step_mv": 100, "unit_mv": e, "buckets": buckets_of(n, e)}
        if i < len(ranges):
            g["alg"] = ranges[i]["alg"]
        graphs.append(g)
    if nbits - r.pos >= DEEP_SCP_HEAD_BITS:   # format 17: the SCP sweep, the block's 5th range, told by its mark
        at = r.pos
        if r.get(5) == DEEP_SCP_MARK:
            lo, n, sc, untaken = r.get(9), r.get(10), r.get(3), r.get(8)
            e = 1 << sc
            graphs.append({"range": MAX_RANGES, "lo_mv": lo * 100, "n": n, "step_mv": 100, "unit_mv": e, "buckets": buckets_of(n, e),
                           "alg": "Scp", "untaken": untaken})
        else:
            r.pos = at
    if graphs:
        out["graphs"] = graphs
    left = nbits - r.pos   # bits, not the padded bytes: the two-bit step tail must not read as 8 bits to a byte count
    if left >= 8:   # format 12: the Xiaomi section is the block's tail
        out["xiaomi"] = _decode_mi(r)
        left = nbits - r.pos
    if left == 2:   # the step tail (two bits: an older reader never takes it for the Xiaomi section); no tail = 100 mV
        out["sweep_depth"] = DEEP_DEPTHS[r.get(2)][1]
    if nbits - r.pos >= 8:
        raise BadCard("Deep block has trailing data")
    return out


def _decode_spec_ranges(r, s, t):
    """Format 13's ranges (report_card_deep.cpp): the count, which merged blocks the K2 grid left to the range lines, then per range
    its APDO position, kind, word and one verdict per check of its kind (pdspec_blob's kApdoPps / kApdoAvs slot tables)."""
    import pdspec_blob as pb
    n, split = r.get(3), {"pps": bool(r.get(1)), "avs": bool(r.get(1))}
    ranges = []
    for _ in range(n):
        pos, avs, tone, group = r.get(4), r.get(1), r.get(2), r.get(2)
        slots = []
        for d in s["apdo"]["avs" if avs else "pps"]:
            vi = r.get(3)
            if d is None:
                continue
            if vi >= len(t["verdicts"]):
                raise BadCard("Deep spec range verdict out of range")
            slots.append({"key": d["key"], "label": d["label"], "verdict": t["verdicts"][vi]})
        ranges.append({"pos": pos, "kind": "avs" if avs else "pps", "tone": pb._name(s["range_tones"], tone),
                       "word": pb.range_word(tone, group), "cells": slots})
    return {"split": split, "ranges": ranges}


def pdo_text(raw):
    """One PDO in the words of the Xiaomi section: 'PD 20V 3A', 'EPR 28V 5A', 'PPS 5-11V 3A', 'AVS 15-28V 5A'."""
    import step_label
    if raw >> 30 == 0:
        mv, ma = (raw >> 10 & 0x3FF) * 50, (raw & 0x3FF) * 10
        return f"{'EPR' if mv > 20000 else 'PD'} {step_label.milli(mv)}V {step_label.milli(ma)}A"
    if raw >> 30 == 3:
        return ("PPS " if (raw >> 28) & 3 == 0 else "AVS ") + step_label.pdo_range(raw)
    return f"PDO 0x{raw:08X}"


def _decode_mi(r):
    """The Xiaomi section (report_card_deep.hpp): how the 0x2717 chain ended and each mode it unlocked, before and after, the level
    the row asked, its watts ("Mi 55W") and verdict."""
    import step_label
    chain, n = r.get(5), r.get(3)
    out = {"chain": chain, "chain_text": step_label.mi_chain_text(chain), "done": step_label.mi_chain_done(chain), "modes": []}
    for _ in range(n):
        before, after = r.get(32), r.get(32)
        mv, ma, verdict, reason = r.get(9) * 100, r.get(7) * 50, r.get(3), r.get(6)
        if verdict >= len(VERDICTS) or reason >= len(REASONS):
            raise BadCard("Xiaomi mode verdict or reason out of range")
        w = (mv * ma + 500000) // 1000000
        out["modes"].append({
            "label": f"Mi {w}W", "watts": w, "mv": mv, "ma": ma, "before_pdo": before, "after_pdo": after,
            "before": "not kept" if before == MI_BEFORE_LOST else "not listed" if before == 0 else pdo_text(before),
            "after": pdo_text(after), "verdict": VERDICTS[verdict], "reason": REASONS[reason]})
    return out


EPR_LEVELS = ["28V", "36V", "48V"]   # v4: per-EPR-level verdicts, target voltages in 100 mV units (280, 360, 480)


def _u(b, at, n):
    return int.from_bytes(b[at:at + n], "little")


LINES_OPEN = "D+/D- open: flip or data cable"   # charger_test::Reason::LinesOpen's name


# A skipped unit whose protocol never answered its first request is "not offered", not a failure (report_card.hpp silent_skip).
SILENT_SKIPS = {("AFC", "unsupported"), ("FCP", "unsupported"), ("SCP", "unsupported"), ("UFCS", "no response"), ("VIVO", "no response"),
                ("QC2", "no handshake"), ("QC3", "no handshake"), ("QC3+", "no handshake"), ("UFCS", "no handshake"),
                ("QC2 Class B", "no handshake"), ("QC3 Class B", "no handshake")}   # report_card.hpp silent_skip / charger_test.hpp never_answered


def group_why(group, detail, reason, skipped=False):
    """The readable cause of a failed or skipped group: the engine's code when one was stored, else the reason."""
    if reason == "no QC3+ response":
        return "no QC3+"   # the engine code is "no response"; the group says "no QC3+" (report_card.hpp group_why)
    if reason == LINES_OPEN:
        return "lines open"   # the engine code stays as detail; the cell says the cause (charger_test.hpp kLinesOpenCell)
    if reason == "VID not OPPO/OnePlus/vivo":
        return "other vendor"   # report_card.cpp group_why: the cell word; the full cause is the reason's name
    if reason == "no VBUS with OPPO cable":
        return "no VBUS"
    if reason == "VBUS lost, no handshake":
        return "VBUS lost"   # report_card.cpp group_why: the retry's engine word stays as detail
    if detail:
        if group == "PD":
            if detail in EPR_DETAILS:   # an EPR skip: the monitor ceiling or Enter_Failed's reason (charger_test.hpp kDetailEprFail)
                return EPR_DETAILS[detail]
            if detail >= 128 and detail - 128 < len(PD_ERRS):
                return PD_ERRS[detail - 128]
            if detail < len(SINK_RESULTS):
                return SINK_RESULTS[detail]
        elif detail < len(FC_FAILS):
            if FC_FAILS[detail] == "no answer" and group in ("VOOC", "SVOOC", "SVOOC65"):
                return "no answer to either wake, unloaded"   # report_card.cpp group_why
            if skipped and (group, FC_FAILS[detail]) in SILENT_SKIPS:
                return "no reply"
            return FC_FAILS[detail]
    return reason


QUALCOMM_VID = 0x05C6
QC5_MIN_WATTS = 100
SAMSUNG_VID = 0x04E8   # the SFC labels are a brand claim: they need the brand's own VID (report_card.hpp kSamsungVid)


MOTOROLA_VID, LENOVO_VID = 0x22B8, 0x17EF


def qc_label(vid, pdp_w, ranges, cable_ma=0):
    """Passive OEM label, mirrors report_card::qc_label() (never a behaviour key). A Qualcomm VID with a PPS range is "QC4+";
    100 W or more (or an EPR AVS range) makes it "QC5". "Moto TurboPower" needs a Motorola / Lenovo VID and a PPS APDO above
    5 A. The SFC labels are a brand claim, so they need the brand's own VID (SAMSUNG_VID): a probe that read vid 0 or another
    vendor's VID gets no Samsung label, however SFC-shaped the capability is; anything else has none."""
    pps = [r for r in ranges if r["alg"] == "PPS (PD3.x)"]
    if not pps:
        return ""
    if vid == QUALCOMM_VID:
        return "QC5" if pdp_w >= QC5_MIN_WATTS or any(r["alg"] == "EPR AVS" for r in ranges) else "QC4+"
    ma = lambda r: r.get("max_ma", 0)
    if vid in (MOTOROLA_VID, LENOVO_VID) and any(ma(r) > 5000 for r in pps):
        return "Moto TurboPower"
    if vid != SAMSUNG_VID:
        return ""   # no brand claim without the brand's VID
    if any(r["hi_mv"] >= 20000 and ma(r) >= 3000 for r in pps):
        return "Samsung SFC 3.0"
    if any(r["hi_mv"] >= 15000 and ma(r) >= 3000 for r in pps) or (
            cable_ma >= 5000 and any(0 < r["lo_mv"] <= 3300 and r["hi_mv"] >= 11000 and ma(r) >= 4050 for r in pps)):
        return "Samsung SFC 2.0"
    return ""


def decode(b):
    """Payload bytes -> card dict (key order and omissions as in the C++ renderer)."""
    b = bytes(b)
    if len(b) not in (144, 162, 178, PAYLOAD_V6, PAYLOAD_V7, PAYLOAD, PAYLOAD_V9, PAYLOAD_V10):   # accept v3..v10 payloads
        raise BadCard(f"card payload is {len(b)} bytes, expected 144, 162, 178, {PAYLOAD_V6}, {PAYLOAD_V7}, {PAYLOAD}, {PAYLOAD_V9} or {PAYLOAD_V10}")
    if b[33] > FORMAT:
        raise BadCard("card format is newer than this decoder")
    if b[28] >= len(HANDOVER) or b[29] >= len(STATES) or b[30] >= len(REASONS) or b[31] > MAX_RANGES:
        raise BadCard("card header field out of range")
    name = b[34:54].split(b"\0")[0].decode("ascii", errors="replace")
    groups = {}
    for g in range(len(GROUPS)):
        q = 56 + 4 * g
        verdict, reason = b[q] >> 6, b[q] & 0x3F
        if reason >= len(REASONS):
            raise BadCard("group reason out of range")
        if verdict == 0:
            continue
        if b[33] == 0:   # first cards: detail byte, u16 mV, no failing target
            detail, max_mv, fail_mv = b[q + 1], (_u(b, q + 2, 2) + 50) // 100 * 100, 0
        else:
            v = _u(b, q + 1, 3)
            detail = 128 + (v >> 18 & 0x1F) if v >> 23 & 1 else v >> 18 & 0x1F
            max_mv, fail_mv = (v & 0x1FF) * 100, (v >> 9 & 0x1FF) * 100
        e = {"verdict": VERDICT[verdict]}
        if g == 0 and b[33] >= 3 and b[55] >> 1:
            e["max_ma"] = (b[55] >> 1) * 50
        if max_mv:
            e["max_mv"] = max_mv
        if fail_mv:
            e["fail_mv"] = fail_mv
        if reason:
            e["reason"] = REASONS[reason]
        if detail:
            e["detail"] = detail
            e["why"] = group_why(GROUPS[g], detail, REASONS[reason], VERDICT[verdict] == "skip")
        groups[GROUPS[g]] = e
    ranges = []
    for i in range(b[31]):
        q = 104 + 10 * i
        if b[q] >= len(ALGORITHMS):
            raise BadCard("range algorithm out of range")
        lo = _u(b, q + 2, 2)
        r = {"alg": ALGORITHMS[b[q]], "lo_mv": (lo & 0x1FF) * 100, "hi_mv": _u(b, q + 4, 2) * 100,
             "max_mv": _u(b, q + 6, 2) * 100, "fail_mv": _u(b, q + 8, 2) * 100}
        if b[33] >= 3 and lo >> 9:
            r["max_ma"] = (lo >> 9) * 50
        if b[33] >= 9 and len(b) >= PAYLOAD_V9:   # v9: the setpoint error in mV per passed level, low to high
            errs = []
            for k in range(4):
                e = b[V9_AT + 4 * i + k]
                if e == 0x80:
                    continue
                errs.append(e - 256 if e > 127 else e)
            if errs:
                r["err_mv"] = errs
        if b[33] >= 10 and len(b) >= PAYLOAD_V10:   # v10: the deep sweep of this APDO (all-zero block = none)
            q = V10_AT + 9 * i
            v = int.from_bytes(b[q + 3:q + 9], "little")
            peak_dv = v >> 9 & 0x1FF
            if peak_dv:
                sw = {"min_mv": b[q] - 256 if b[q] > 127 else b[q],
                      "max_mv": b[q + 1] - 256 if b[q + 1] > 127 else b[q + 1],
                      "worst_mv": b[q + 2] - 256 if b[q + 2] > 127 else b[q + 2],
                      "worst_at_mv": (v & 0x1FF) * 100, "peak_mv": peak_dv * 100, "peak_at_mv": (v >> 18 & 0x1FF) * 100}
                fold_dv, fold_from_dv = v >> 27 & 0x1FF, v >> 36 & 0x1FF
                if fold_dv:
                    sw["fold_mv"] = fold_dv * 100
                    sw["fold_from_mv"] = fold_from_dv * 100
                r["sweep"] = sw
        ranges.append(r)
    # V4: per-EPR-level verdicts
    epr_levels = {}
    if b[33] >= 4:
        for i in range(len(EPR_LEVELS)):
            q = 144 + 6 * i
            dv = _u(b, q, 2)
            if dv == 0:
                continue   # no EPR at this level
            verdict, reason = b[q + 2] >> 6, b[q + 2] & 0x3F
            if reason >= len(REASONS):
                raise BadCard("EPR level reason out of range")
            v = _u(b, q + 3, 3)
            detail = 128 + (v >> 18 & 0x1F) if v >> 23 & 1 else v >> 18 & 0x1F
            max_mv, fail_mv = (v & 0x1FF) * 100, (v >> 9 & 0x1FF) * 100
            e = {"verdict": VERDICT[verdict]}
            if max_mv:
                e["max_mv"] = max_mv
            if fail_mv:
                e["fail_mv"] = fail_mv
            if reason:
                e["reason"] = REASONS[reason]
            if detail:
                e["detail"] = detail
                e["why"] = group_why("PD", detail, REASONS[reason])
            epr_levels[EPR_LEVELS[i]] = e
    card = {"no": _u(b, 8, 2), "name": name, "fp": f"{_u(b, 0, 4):08X}", "vid": _u(b, 4, 2), "pid": _u(b, 6, 2)}
    if card["vid"] in BRANDS:
        card["brand"] = BRANDS[card["vid"]]
    if b[33] >= 2:
        if b[54]:
            card["pdp_w"] = b[54]
        if b[55] & 1 and name:
            card["name_auto"] = True
    label = qc_label(card["vid"], card.get("pdp_w", 0), ranges, _u(b, 172, 2) if b[33] >= 5 and len(b) >= 178 else 0)   # the cable's max_ma
    if label:
        card["qc"] = label
    card.update({"runs": _u(b, 10, 2), "boots": _u(b, 12, 4), "uptime_s": _u(b, 16, 4)})
    if b[33] >= 7 and len(b) >= PAYLOAD_V7 and b[REPEAT_AT] > 1:   # v7: identical repeats of the stored run (key only when there were any)
        card.update({"times": b[REPEAT_AT], "last_boots": _u(b, REPEAT_AT + 1, 2), "last_uptime_s": _u(b, REPEAT_AT + 3, 3)})
    if b[33] >= 8 and len(b) >= PAYLOAD and b[V8_AT]:   # v8: the source re-balanced its budget mid-run this often
        card["rebalanced"] = b[V8_AT]
    if b[33] >= 8 and len(b) >= PAYLOAD and b[V8_AT + 1] in (1, 2, 3):   # the run's level (v8 spare byte; 0 = Medium, no key)
        card["level"] = LEVELS[b[V8_AT + 1]]
    card.update({"fw": f"{_u(b, 20, 4):08X}",
            "state": STATES[b[29]], "reason": REASONS[b[30]], "pdos": b[27], "spec_rev": b[26],
            "handover": HANDOVER[b[28]], "handover_ms": _u(b, 24, 2) * 100, "groups": groups, "ranges": ranges})
    # Always include epr_levels for v4+ cards (even if empty) at the end for consistent ordering
    if b[33] >= 4:
        card["epr_levels"] = epr_levels
    if b[33] >= 5 and len(b) >= 178:   # v5: the cable block at offset 162
        q = 162
        card["cable"] = {"seq": _u(b, q, 4), "vid": _u(b, q + 4, 2), "pid": _u(b, q + 6, 2),
                         "max_mv": _u(b, q + 8, 2), "max_ma": _u(b, q + 10, 2), "kind": b[q + 12],
                         "observed": b[q + 13] & 1, "spoofed": (b[q + 13] >> 1) & 1}
        if b[q + 13] & 4:   # the charger under test powered the K2 (the key only appears then, as in the firmware's JSON)
            card["cable"]["self_powered"] = 1
        g = (b[q + 13] >> 3) & 7   # the Ra guard's reading + 1 (0 = not judged: the key is then absent, as in the firmware's JSON)
        if 1 <= g <= 5:
            card["cable"]["guard"] = ("unknown", "none", "cable", "direct", "one-wire")[g - 1]
        if b[q + 13] & 0x40:       # the user started anyway against a refusing reading
            card["cable"]["guard_bypassed"] = 1
        if b[q + 15] & 1:   # src_flags: the source listed OPPO's SVID (the key only appears then, as in the firmware's JSON)
            card["oppo_svid"] = 1
        if b[q + 15] >> 1:  # bits 1..7: the adapter's SCP current limit in 50 mA units (key only when it was read)
            card["scp_ma"] = (b[q + 15] >> 1) * 50
    if b[33] >= 6 and len(b) >= PAYLOAD_V6:   # v6: the UFCS modes (older cards: the key is absent, their amps are unknown)
        modes = []
        for i in range(MAX_UFCS):
            v = _u(b, UFCS_AT + 3 * i, 3)
            if (v >> 8 & 0x1FF) == 0:
                break   # an unused slot ends the list
            m = {"lo_mv": (v & 0xFF) * 100, "hi_mv": (v >> 8 & 0x1FF) * 100}
            if v >> 17:
                m["max_ma"] = (v >> 17) * 50
            modes.append(m)
        if modes:
            card["ufcs"] = modes
    return card


def title(card):
    """The card's name as the K2 shows it (ui_cards.cpp cards_title_text): the user's name; else the auto name (an old "VID xxxx"
    one rebuilt), the vendor of the VID or "VVVV:PPPP", and the PDP, then " N<card no>" ("ANKER 100W N3"; "Charger N3" with neither)."""
    name = card.get("name") or ""
    if name and not card.get("name_auto"):
        return name
    if name and not name.startswith("VID "):
        base = name
    else:
        vid = card.get("vid", 0)
        base = card.get("brand") or (f"{vid:04X}:{card.get('pid', 0):04X}" if vid not in (0, 0xFFFF) else "")
        if card.get("pdp_w"):
            base = f"{base} {card['pdp_w']}W" if base else f"{card['pdp_w']}W"
    return f"{base or 'Charger'} N{card.get('no', 0)}"


# ---- provenance (k2/chargertest/provenance.hpp): the build and the cable the charger saw, CARDS op 8 ----
PROV_BYTES = 30
CABLE_SEEN = ("not-read", "emarker", "no-emarker", "spoof")
CABLE_SPEEDS = ("USB 2.0 (480M)", "USB 3.2 Gen1 (5G)", "USB 3.2 Gen2 (10G)", "USB4 Gen3 (40G)", "USB4 Gen4 (80G)", "Thunderbolt (40G)")


# emrec builtin_info labels by id (src/pd/emrec.cpp): a record with no name sent beside it (the PD Spec blob's tail) names its built-in
PROV_BUILTINS = {0: "generic 20V 5A", 1: "EPR 50V 5A", 2: "Xiaomi 6A", 3: "OnePlus 100W", 4: "OnePlus 100W",
                 8: "Lenovo 135W", 9: "Lenovo 140W", 10: "Lenovo 150W", 11: "Lenovo 170W"}


def decode_prov(p, name=None):
    """A 30-byte provenance record (+ the spoof name the K2 sent) -> {"fw": str | None, "cable_seen": {...}}; None for a record this
    tool cannot read. fw is the version string "1.4.2-3-abcd1234[-dirty]" (None when the build had none); cable_seen.kind is
    not-read / emarker / no-emarker / spoof, its numbers None unless the charger saw an identity (emarker, spoof)."""
    p = bytes(p)
    if len(p) != PROV_BYTES or p[0] != 1 or p[1] & 0xC0 or p[26] >= len(CABLE_SPEEDS):
        return None
    f = p[1]
    u32 = lambda o: int.from_bytes(p[o:o + 4], "little")
    fw = None
    if f & 32:
        it = p[5] | p[6] << 8 | p[7] << 16
        fw = f"{p[2]}.{p[3]}.{p[4]}-{it}-{u32(8):08x}" + ("-dirty" if f & 16 else "")
    kind = CABLE_SEEN[f & 3]
    known = kind in ("emarker", "spoof")
    a, v = p[24], p[25]
    vdo1, vdo2 = u32(16), u32(20)
    cable = {"kind": kind,
             "vid": int.from_bytes(p[12:14], "little") if known else None,
             "pid": int.from_bytes(p[14:16], "little") if known else None,
             "vdos": ([vdo1] + ([vdo2] if vdo2 else [])) if known else [],
             "max_current_a": a if known else None, "max_voltage_v": v if known else None,
             # the e-marker's power class (pd.cpp parse_emarker): 5 A at 48 V and up is 240 W, other 5 A 100 W, 3 A 60 W
             "max_power_w": ((240 if v >= 48 else 100) if a >= 5 else 60) if known else None,
             "epr": bool(f & 8), "active": bool(f & 4),
             "speed": CABLE_SPEEDS[p[26]] if known else None,
             "name": (name or (PROV_BUILTINS.get(p[27] - 1) if p[27] else None)) if kind == "spoof" else None,
             "spoof_id": p[27] - 1 if kind == "spoof" and p[27] else None,       # emrec built-in id
             "clone": int.from_bytes(p[28:30], "little") if kind == "spoof" and not p[27] else None}   # saved clone entry
    return {"fw": fw, "cable_seen": cable}


# ---- the charger's Discover Identity (k2/chargertest/list_tag.hpp kSideIdent, pd::IdOut), CARDS op 9 ----
IDENT_BYTES = 28
IDENT_OUTCOMES = ("none", "ack", "nak", "busy", "not-supported", "reject", "wait", "no-reply", "tx-fail", "reset", "stopped",
                  "not-asked", "resumed")
# ID header product types (PD 3.x; 5 = a PD 2.0 alternate mode adapter); 0 = undefined
IDENT_UFP = {1: "PDUSB hub", 2: "PDUSB peripheral", 3: "PSD", 5: "alternate mode adapter"}
IDENT_DFP = {1: "PDUSB hub", 2: "PDUSB host", 3: "power brick"}


def _ptype(table, v):
    return table.get(v, f"reserved ({v})") if v else None


def ident_fields(vdos):
    """The decoded part of card.identity from the ACK's VDOs (ID header, Cert Stat, Product VDO, ...): one rule with
    tools/web/chargerfile.js identFields."""
    n = len(vdos)
    h = vdos[0] if n >= 1 else None
    return {"vid": h & 0xFFFF if h is not None else None,
            "pid": vdos[2] >> 16 if n >= 3 else None,
            "xid": vdos[1] if n >= 2 else None,
            "bcd": vdos[2] & 0xFFFF if n >= 3 else None,
            "ufp": _ptype(IDENT_UFP, (h >> 27) & 7) if h is not None else None,
            "dfp": _ptype(IDENT_DFP, (h >> 23) & 7) if h is not None else None,
            "certified": vdos[1] != 0 if n >= 2 else None}


def decode_ident(p):
    """A 28-byte identity record -> card.identity {outcome, vdos, vid, pid, xid, bcd, ufp, dfp, certified}; None for a record this
    tool cannot read. Only an ACK carries VDOs; every other outcome has its decoded fields None."""
    p = bytes(p)
    if len(p) != IDENT_BYTES or p[0] != 1 or not 1 <= p[1] < len(IDENT_OUTCOMES) or p[2] > 6 or (p[2] and p[1] != 1):
        return None
    vdos = [int.from_bytes(p[4 + 4 * i:8 + 4 * i], "little") for i in range(p[2])]
    return {"outcome": IDENT_OUTCOMES[p[1]], "vdos": vdos, **ident_fields(vdos)}


def ident_errors(ident, at="identity"):
    """The errors of a card.identity from an untrusted file ([] = ok; None / absent is an older card): tools/web/chargerfile.js
    identErrors, the same rules."""
    if ident is None:
        return []
    if not isinstance(ident, dict):
        return [f"{at}: not an object"]
    errs = [f"{at}: unknown key {json.dumps(k[:40])}" for k in ident if k not in ("outcome", "vdos", *ident_fields([]))]
    if ident.get("outcome") not in IDENT_OUTCOMES[1:]:
        errs.append(f"{at}.outcome: not one of {', '.join(IDENT_OUTCOMES[1:])}")
    v = ident.get("vdos")
    if not isinstance(v, list) or len(v) > 6 or not all(isinstance(w, int) and not isinstance(w, bool) and 0 <= w <= 0xFFFFFFFF for w in v):
        return errs + [f"{at}.vdos: 0..6 u32 words"]
    if v and ident.get("outcome") != "ack":
        errs.append(f"{at}.vdos: only an ack carries VDOs")
    want = ident_fields(v)
    errs += [f"{at}.{k}: does not match the VDOs" for k in want if ident.get(k) != want[k] or type(ident.get(k)) is not type(want[k])]
    return errs


def ident_key(card):
    """The list key's identity part: "VVVV:PPPP" from an ACKed identity, else None (chargerfile.js identKey)."""
    i = (card or {}).get("identity") or {}
    return f"{i['vid']:04X}:{i['pid']:04X}" if i.get("outcome") == "ack" and i.get("vid") is not None and i.get("pid") is not None else None


def prov_text(prov):
    """The K2's cell words: ("1.4.2-3", "5A 50V EPR" | "Spoof Xiaomi 6A" | "No e-marker" | "Not read")."""
    if not prov:
        return None, None
    fw = "-".join(prov["fw"].split("-")[:2]) if prov["fw"] else "n/a"
    c = prov["cable_seen"]
    if c["kind"] == "spoof":
        cab = "Spoof " + (c["name"] if c["name"] and c["spoof_id"] is not None else "clone")
    elif c["kind"] == "emarker":
        cab = f"{c['max_current_a']}A {c['max_voltage_v']}V" + (" EPR" if c["epr"] else "")
    else:
        cab = "No e-marker" if c["kind"] == "no-emarker" else "Not read"
    return fw, cab


def dumps(card):
    """The same compact text the firmware renders (no spaces after , and :)."""
    return json.dumps(card, separators=(",", ":"), ensure_ascii=False)


def _mv2(mv):
    """One mV value at 10 mV resolution with one or two decimals: 19748 -> '19.75', 19900 -> '19.9', 20000 -> '20.0'."""
    r = (mv + 5) // 10 * 10
    frac = (r // 10) % 100
    if frac % 10:
        return f"{r // 1000}.{frac // 10}{frac % 10}"
    return f"{r // 1000}.{frac // 10}"


def _dv(mv):
    """A level at the nearest 0.1 V, a whole volt without its '.0': 19419 -> '19.4V', 20000 -> '20V' (the firmware's put_volts)."""
    t = (mv + 50) // 100
    return f"{t // 10}.{t % 10}V" if t % 10 else f"{t // 10}V"


dv_text = _dv   # the whole-volt-without-".0" form of one level, for the callers that print a measured value


def fold_text(sw):
    """A range's sweep dict -> the caution note: 'folds to 19.4V above 19.9V' (the level the output fell to, and the last
    setpoint that still tracked, one 100 mV step under the first folded one); '' when the sweep found no fold. Mirrors
    ctsweep::format_fold, the card sheet's Note row and the page's note, so every surface says the same."""
    if not sw or not sw.get("fold_mv"):
        return ""
    return f"folds to {_dv(sw['fold_mv'])} above {_dv(max(sw['fold_from_mv'] - 100, 0))}"


def sweep_text(sw, with_fold=True):
    """A range's sweep dict -> the summary line: 'peak 19.75 V at 19.9 V, folds back to 19.42 V from 20.0 V'
    (the FH22 shape); 'peak 21.0 V at 21.0 V' without a fold-back. Mirrors ctsweep::format_summary. with_fold=False leaves the
    fold-back clause out (a caution line already carries fold_text)."""
    if not sw or not sw.get("peak_mv"):
        return "no points"
    t = f"peak {_mv2(sw['peak_mv'])} V at {_mv2(sw['peak_at_mv'])} V"
    if with_fold and sw.get("fold_mv"):
        t += f", folds back to {_mv2(sw['fold_mv'])} V from {_mv2(sw['fold_from_mv'])} V"
    return t


def steps_dropped(blob: bytes) -> int:
    """Rows the run's plan wanted past kMaxSteps (Evidence::plan_dropped), from a steps blob's head; 0 before format 4."""
    if not blob or len(blob) < 5:
        return 0
    bits = int.from_bytes(blob[2:], "little")
    return (bits >> 14) & 0x7F if (bits & 7) >= 4 else 0


def steps_deep(blob: bytes):
    """The Deep-only checks a format 5 steps blob carries (Evidence::deep), or None: divider, switching, sw_unit (1 + the legacy Unit
    the switching check followed, 0 none) and the three cable reads (st, epr, top_ma, fp) in the order no e-marker, 3 A, 5 A EPR."""
    if not blob or len(blob) < 5:
        return None
    nbits = int.from_bytes(blob[:2], "little")
    bits = int.from_bytes(blob[2:], "little")
    if (bits & 7) < 5 or nbits < 21 + 98:
        return None
    pos = 21

    def get(n):
        nonlocal pos
        v = (bits >> pos) & ((1 << n) - 1)
        pos += n
        return v
    d = {"divider": get(3), "switching": get(4), "sw_unit": get(4), "cable": []}
    for _ in range(3):
        st, epr, top = get(4), get(1), get(8)
        d["cable"].append({"st": st, "epr": bool(epr), "top_ma": top * 50, "fp": get(16)})
    return d


DIVIDERS = ["unknown", "none", "Apple 1A", "Apple 2.1A", "Apple 2.4A", "Samsung 2A", "DCP short"]   # charger_test::Divider
SWITCHING = ["not run", "PD back", "no PD", "PD at the wrong voltage", "no legacy unit passed", "not a PD source", "self-powered",
             "PD held through the legacy unit", "rebooted"]                                          # charger_test::Switching
SW_UNITS = ["PD", "QC2", "QC3", "QC3+", "AFC", "FCP", "SCP", "VOOC", "SVOOC", "SVOOC65", "UFCS", "VIVO", "PD low"]   # charger_test::Unit
CABLE_IDS = ["no e-marker", "3A cable", "5A EPR cable"]                                             # charger_test::CableId
CABLE_SKIPS = ["not run", "read", "e-marker answered", "Ra refused", "inline", "self-powered", "no spoof", "no list", "rebooted",
               "one-wire cable"]


def cable_flagged(cable, i: int, pdp_w: int) -> bool:
    """charger_test::cable_cell_flagged: an offer above 3 A or EPR with no e-marker or the 3 A identity; nothing above 3 A under the
    5 A identity on a charger whose PDP is above 60 W (pdp_w 0 = unknown: no such note). A note, never a fail."""
    c = cable[i]
    if c["st"] != 1:
        return False
    if i == 2:
        return pdp_w > 60 and c["top_ma"] <= 3000
    return c["top_ma"] > 3000 or c["epr"]


def deep_lines(d, pdp_w: int = 0):
    """The Deep-only checks (steps_deep) as text lines, the K2's rows in words: Cable, D+/D-, Switch."""
    out = []
    if not d:
        return out
    cable = d.get("cable") or []
    if any(c["st"] for c in cable):
        cells = []
        for i, c in enumerate(cable):
            if c["st"] != 1:
                cells.append(f"{CABLE_IDS[i]}: skipped ({CABLE_SKIPS[c['st']] if c['st'] < len(CABLE_SKIPS) else c['st']})")
                continue
            t = f"{CABLE_IDS[i]}: {c['top_ma'] / 1000:g}A" + (" EPR" if c["epr"] else "")
            cells.append(t + (" (note: the offer does not follow the cable)" if cable_flagged(cable, i, pdp_w) else ""))
        out.append("Cable: " + "; ".join(cells))
    if d.get("divider"):
        out.append("D+/D-: " + (DIVIDERS[d["divider"]] if d["divider"] < len(DIVIDERS) else str(d["divider"])))
    sw = d.get("switching", 0)
    if sw:
        unit = SW_UNITS[d["sw_unit"] - 1] if 0 < d.get("sw_unit", 0) <= len(SW_UNITS) else "legacy"
        name = SWITCHING[sw] if sw < len(SWITCHING) else str(sw)
        out.append(f"Switch: PD, {unit}, {name}" if sw in (1, 2, 3) else f"Switch: {name}")
    return out


def decode_steps(blob: bytes):
    """Decodes a per-step blob (u16 LE bit count + LSB-first stream) from report_card_steps.cpp."""
    if not blob or len(blob) < 2:
        return None
    nbits = int.from_bytes(blob[:2], "little")
    if nbits == 0 or len(blob) != 2 + (nbits + 7) // 8:
        return None
    data = blob[2:]
    pos = [0]
    bad = [False]

    def get(n):
        if pos[0] + n > nbits:
            bad[0] = True
            pos[0] = nbits
            return 0
        v = 0
        for i in range(n):
            v |= ((data[pos[0] >> 3] >> (pos[0] & 7)) & 1) << i
            pos[0] += 1
        return v

    def get_signed(n):
        v = get(n)
        return v - (1 << n) if (v & (1 << (n - 1))) else v

    def group_of(a):
        if a in (5, 20): return 1   # Qc2, Qc2ClassB -> Qc2
        if a in (6, 21): return 2   # Qc3, Qc3ClassB -> Qc3
        if a == 7: return 3         # Qc3Plus
        if a == 8: return 4         # Afc
        if a == 9: return 5         # Fcp
        if a == 10: return 6        # Scp
        if a == 11: return 7        # Vooc
        if a == 12: return 8        # SuperVooc
        if a == 13: return 9        # SuperVooc65
        if a == 14: return 10       # Ufcs
        if a == 15: return 11       # Vivo
        return 0                    # Pd

    ver = get(3)
    if ver not in (1, 2, 3, 4, 5):   # 2: the SCP group carries a word (the SCP sweep's range, hi << 16 | lo mV); 3: the QC3 group too;
        return None                  # 4: + the rows the plan dropped past kMaxSteps (steps_dropped); 5: + the Deep checks (steps_deep)
    n = get(7)
    nw = get(4)
    if ver >= 4:
        get(7)
    if ver >= 5:
        get(98)
    if nw > 15:
        return None
    words = [get(16) | (get(16) << 16) for _ in range(nw)]
    wb = 0 if nw == 0 else 1 if nw == 1 else 2 if nw <= 3 else 3 if nw <= 7 else 4
    out = []
    key = None
    verdict_map = {0: 2, 1: 3, 2: 4}
    for i in range(n):
        if get(1) and i and key is not None:
            s = dict(key)
        else:
            alg = get(5)
            grp = get(4) if get(1) else group_of(alg)
            pos_v = cont = avs = hunt = 0
            pdo = 0
            if grp == 0:
                pos_v = get(4)
            cont = get(1)
            avs = get(1)
            hunt = get(1)
            if (grp in (0, 10) or (ver >= 2 and grp == 6) or (ver >= 3 and grp == 2)) and wb:
                wi = get(wb)
                pdo = words[wi - 1] if 0 < wi <= nw else 0
            s = {"alg": alg, "group": grp, "pos": pos_v, "flags": cont | (avs << 1) | (hunt << 2), "pdo": pdo}
            key = dict(s)
        vc = get(2)
        s["verdict"] = verdict_map[vc] if vc in verdict_map else get(3)
        wmv = ((s["pdo"] >> 10) & 0x3FF) * 50 if (s["pdo"] >> 30) == 0 else 0
        prev_mv = out[-1]["mv"] if i else 5000
        mc = get(2)
        if mc == 0:
            s["mv"] = wmv if wmv else prev_mv
        elif mc == 1:
            s["mv"] = prev_mv + get_signed(6) * 20
        elif mc == 2:
            s["mv"] = get(9) * 100
        else:
            s["mv"] = get(16)
        qc = get(2)
        if qc == 0:
            s["measured_mv"] = 0
        elif qc == 1:
            s["measured_mv"] = s["mv"] + get_signed(7)
        elif qc == 2:
            s["measured_mv"] = s["mv"] + get_signed(11)
        else:
            s["measured_mv"] = get(16)
        ac = get(2)
        if ac == 0:
            s["ma"] = 0
        elif ac == 1:
            p = s["pdo"]
            s["ma"] = (p & 0x3FF) * 10 if (p >> 30) == 0 else (p & 0x7F) * 50 if (p >> 30) == 3 else 0
        elif ac == 2:
            s["ma"] = out[-1]["ma"] if i else 0
        else:
            s["ma"] = get(10) * 10
        if get(1):
            s["reason"] = get(6)
            s["detail"] = get(8)
            s["tries"] = get(3)
        else:
            s["reason"] = 0
            s["detail"] = 0
            s["tries"] = 0
        out.append(s)
    return None if bad[0] else out


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    print(dumps(decode(bytes.fromhex(open(sys.argv[1]).read().strip()))))
