# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""PD Spec Check result blob: decoder, report text, and the firmware tables parsed from the sources.

The blob layout is documented in include/k2/pdspec/result.hpp ("the blob"). Nothing here is hard-coded that the firmware headers already
say: check keys, labels, kinds, units and weights come from kDefs, skip reasons from skip_name, stop reasons, start refusals and family
names from engine.hpp, so a table edited in the firmware is what this tool uses. tests/test_pd_spec.py compiles the firmware headers,
writes a blob with the firmware's own BlobReader and checks this decoder against it.
"""
import re
import struct
from pathlib import Path

import cxx_names

ROOT = Path(__file__).resolve().parent.parent
PD_DIR = ROOT / "include" / "k2" / "pdspec"

MAGICS = (b"PSC1", b"PSC2", b"PSC3")   # PSC1: 21 checks and 14-byte PPS points; PSC2: n_checks in the header, 28-byte sweep passes; PSC3: 24-byte header (families, cable, revision, notes)
HEADER = 16             # the PSC1 / PSC2 header
HEADER3 = 24            # pdspec::kBlobHeader (PSC3)
AGG = 20
TIMERS = 32
TRANS = 20
PPS = 14                # PSC1 PPS point record
SEG_BYTES = 17          # pdspec::kSegBytes: the segment tag after the probe lists (a run a list change split; length-gated)
SEG_ACTS = ["none", "Request", "Hard Reset", "detach"]   # pdspec::Act
PROV_BYTES = 30         # pdspec::kProvBytes: the provenance record after the fingerprint (1.4.2 on; length-gated)
FP_BYTES = 4            # pdspec::kFpBytes: the fingerprint tail after everything else (1.4 on; length-gated)
CHANGE = 68             # pdspec::kChangeBytes: the list-change trailer of a "source list changed" stop (PSC3 header byte 23 = 1)
PASS = 28               # PSC2 pass record (pdspec::PassRec)
PSC1_CHECKS = 21
PASS_AVS = 0x80         # pdspec::kPassAvs
PS_BITS = [(1, "Not_Supported"), (2, "no answer"), (4, "voltage"), (8, "current"), (16, "OMF"), (32, "flags")]   # pdspec::kPs*
NEVER = 99999999        # pdspec::kNever: an event that never came
OPEN = 1000000          # pdspec::kOpenLimit: the open side of a one-sided Range limit
SEC_HEADER, SEC_CELL = 3, 4   # specsec::kWireBytes = 3 + 4 per cell
SEC_DETAIL_CELL = 8           # specsec::kDetailBytes = 8 per cell: limit lo(2) hi(2), count(2), a, b
APDO_CELL = 12                # specsec::kApdoCellBytes: a range's slot, code fails value lo hi n a b
NOT_SEEN16 = 0xFFFF
NOT_SEEN32 = 0xFFFFFFFF
# pdspec kFam*: the family mask bits in order (the run units, the sweep's AVS and EPR AVS windows, one caps rules family per PD revision).
# A mask without bit 15 (kFamNew) is an old u8 unit mask. CLI: the short names of --families.
FAM_BITS = [(0x1, "fixed", "Fixed steps"), (0x2, "pps", "PPS walk"), (0x4, "pps-timeout", "PPS timeout"), (0x8, "epr-timeout", "EPR timeout"),
            (0x10, "reset", "Hard Reset"), (0x20, "detach", "Detach"), (0x40, "avs", "AVS walk"), (0x80, "epr-avs", "EPR AVS walk"),
            (0x100, "r20", "Caps R2.0"), (0x200, "r30", "Caps R3.0"), (0x400, "r31", "Caps R3.1"), (0x800, "r32", "Caps R3.2"),
            (0x1000, "r33", "Caps R3.3")]
FAM_NEW = 0x8000        # pdspec::kFamNew
FAM_ALL = 0x9FFF        # pdspec::kFamAll
CABLES = ["unset", "off", "3 A", "5 A", "EPR 50V 5A", "vendor", "refused"]   # pdspec kCable*: Unset, Off, A3, A5, Epr, Vendor, Refused (spoof not presented)
STATES = ["idle", "running", "finished"]          # PdSpecSession::State (the status block and the blob header)
# The host's names of the tool groups (the K2's own Results labels are shorter: Caps / Fixed / PPS / AVS / Timeout / Reset / EPR AVS), the
# run families' names where there is one (FAM_BITS). The caps cells stay one group here; caps_families splits their findings by the
# rule's first revision (one family per PD revision, the PDO order apart).
CAPS_FAMS = [("r20", "Caps R2.0"), ("r30", "Caps R3.0"), ("r31", "Caps R3.1"), ("r32", "Caps R3.2"), ("r33", "Caps R3.3")]
# The key families' names (result.hpp kKeyFamilies: the letter of a check's key), in display order.
KEY_FAMILY_NAMES = {"C": "Offers and power", "T": "Fixed timing", "F": "Fixed levels", "P": "PPS", "A": "AVS", "E": "EPR AVS",
                    "R": "Resets and detach", "K": "Timeouts", "X": "Protocol answers"}
HOST_GROUPS = ["Caps", "Fixed steps", "PPS walk", "AVS walk", "Timeouts", "Hard Reset", "EPR AVS walk", "Stable levels", "Pass analysis", "Probes"]
TR_FLAGS = [(1, "epr"), (2, "live band"), (4, "refused"), (8, "no capture"), (16, "suspect stamp")]   # pdspec::kTr*
_cache = {}


def _read(name):
    return cxx_names.read(PD_DIR / name)


_LIT = r'(?:K2_P\(\s*)?"([^"]*)"\s*\)?'   # a C string literal, K2_P-packed or plain


def _strip_comments(s):
    return re.sub(r"//[^\n]*", "", s)


def _enum_names(text, enum):
    m = re.search(r"enum class " + enum + r"\b[^{]*\{(.*?)\};", text, re.S)
    if not m:
        raise ValueError(f"enum {enum} not found")
    names = [n.strip() for n in _strip_comments(m.group(1)).replace("\n", " ").split(",")]
    return [n for n in names if n and n != "Count"]


def _case_strings(text, func, enum):
    """{enum value name: returned string} from the `case Enum::Name: return "text";` lines of constexpr function `func`."""
    m = re.search(r"const char\* " + func + r"\([^)]*\)\s*\{(.*?)\n\}", text, re.S)
    if not m:
        raise ValueError(f"function {func} not found")
    return dict(re.findall(r"case " + enum + r"::(\w+):\s*return\s*" + _LIT + ";", m.group(1)))


def load_tables():
    """The checks (key, label, kind, unit, weight, inferred) in wire order, the skip reasons, stop texts, start refusals and family names."""
    if "t" in _cache:
        return _cache["t"]
    res, eng = _read("result.hpp"), _read("engine.hpp")
    check_names = _enum_names(res, "Check")
    rows = re.search(r"kDefs\s*\{\{(.*?)\n\}\};", res, re.S).group(1)
    # key: the JSON name (accept_time); ref: the check's key (T10, docs/features/PD_SPEC_CHECK.md), fam its family letter; id: the wire id
    # cols: the matrix columns it takes (kCol* bits: 1 fixed, 2 PPS, 4 AVS, 8 EPR AVS; 0 = a run check)
    col_bits = {n: int(v) for n, v in re.findall(r"\b(kCol\w+) = (\d+)", res)}
    defs = parse_defs(rows, col_bits)
    if len(defs) != len(check_names):
        raise ValueError(f"result.hpp: {len(defs)} kDefs rows for {len(check_names)} checks")
    # The marginal rows (result.hpp wire_allowance_us): a cell judged Unverified there is over its limit by no more than the wire allowance.
    marg = set(re.findall(r"case Check::(\w+):", re.search(r"wire_allowance_us\(Check c\)\s*\{(.*?)\n\}", res, re.S).group(1)))
    for i, (d, n) in enumerate(zip(defs, check_names)):
        d["enum"] = n
        d["id"] = i
        d["marginal"] = n in marg
    fam_order = re.search(r'kKeyFamilies\[\]\s*=\s*"(\w+)"', res).group(1)
    skip_txt = _case_strings(res, "skip_name", "Skip")
    stop_txt = _case_strings(eng, "stop_name", "Stop")
    start_txt = _case_strings(eng, "start_name", "StartResult")
    fam_txt = _case_strings(eng, "family_name", "Family")
    note_txt = _case_strings(res, "caps_note_name", "CapsNote")
    chg_txt = _case_strings(res, "chg_name", "ChgWhy")
    sane = cxx_names.read(ROOT / "include" / "k2" / "pd" / "caps_sane.hpp")
    fault_txt = _case_strings(sane, "caps_fault_name", "CapsFault")
    # The main-loop stage names (k2::stage::Id, stage_meter.hpp name(): one return per id in order, then the "?" fallback)
    stg = cxx_names.read(ROOT / "include" / "k2" / "core" / "stage_meter.hpp")
    stage_names = re.findall(r'return (?:K2_P\()?"([^"]*)"\)?;', re.search(r"constexpr const char\* name\(Id id\) \{(.*?)\n\}", stg, re.S).group(1))[:-1]
    stall_us = int(re.search(r"kStallUs = (\d+)", stg).group(1))
    plan = _read("plan.hpp")
    # The PDO order finding (result.hpp kOrd* bits, order_name: the first word whose bit is set, else the last one)
    ord_bits = {n: int(v) for n, v in re.findall(r"kOrd(\w+) = (\d+)", res)}
    ord_body = re.search(r"const char\* order_name\([^)]*\)\s*\{(.*?)\n\}", res, re.S).group(1)
    order_words = [(ord_bits[n], w) for n, w in re.findall(r"bits & kOrd(\w+)\) return " + _LIT, ord_body)]
    order_ok = re.findall(r"\n\s*return " + _LIT + ";", ord_body)[-1]
    # The caps power rules' findings (result.hpp kCapsWords: check, bit, unit of '#' in b, text, the first PD revision it fails on as
    # major << 4 | minor, 0 = never; the lowest set bit names the value)
    words = re.search(r"kCapsWords\{(.*?)\n\};", res, re.S).group(1)
    # (note: a note at every revision; hard: a fail at every revision; until: the last revision it fails on, 0 = every one from rev)
    caps_words = [{"enum": e, "bit": int(bit), "unit": "" if u == "0" else u.strip("'"), "text": w, "rev": int(rv, 0), "note": nt == "true",
                   "hard": hd == "true", "until": int(ut, 0) if ut else 0}
                  for e, bit, u, w, rv, nt, hd, ut in re.findall(r"CapsWord\{Check::(\w+),\s*(\d+),\s*('\w'|0),\s*" + _LIT +
                                                                 r",\s*(0x[0-9A-Fa-f]+|0)(?:,\s*(true|false))?(?:,\s*(true|false))?"
                                                                 r"(?:,\s*(0x[0-9A-Fa-f]+))?\}", words)]
    # The first revision of each PDO order bit (result.hpp kOrdWords)
    ord_revs = [(ord_bits[n], int(rv, 0)) for n, rv in re.findall(r"OrdWord\{kOrd(\w+),\s*(0x[0-9A-Fa-f]+)\}", res)]
    caps_pass = re.search(r"kCapsPass\s*=\s*" + _LIT, res).group(1)
    steps = {k: [int(x) for x in re.search(k + r"\[3\]\s*=\s*\{([^}]*)\}", plan).group(1).split(",")] for k in ("pps", "avs")}
    t = {
        "checks": defs,
        "marginal_weight": int(re.search(r"kMarginalWeight = (\d+)", res).group(1)),   # a marginal check's weight
        # the score rule's constants: fewest measurements, the two shares in %, their factors (result.hpp share_factor)
        "share": tuple(int(re.search(k + r" = (\d+)", res).group(1))
                       for k in ("kShareMinN", "kShareMidPct", "kShareHighPct", "kShareMid", "kShareHigh")),
        "key_families": fam_order,   # the display order of the key families (result.hpp kKeyFamilies)
        "by_key": by_key_of(defs, fam_order),   # the display order
        "skips": [skip_txt[n] for n in _enum_names(res, "Skip")],
        "verdicts": [n.lower() for n in _enum_names(res, "Verdict")],
        "stops": [stop_txt[n] for n in _enum_names(eng, "Stop")],
        "starts": [start_txt[n] for n in _enum_names(eng, "StartResult")],
        "families": [fam_txt[n] for n in _enum_names(eng, "Family")],
        "caps_notes": [note_txt[n] for n in _enum_names(res, "CapsNote")],
        "chg_whys": [chg_txt[n] for n in _enum_names(res, "ChgWhy")],
        "caps_faults": [fault_txt[n] for n in _enum_names(sane, "CapsFault")],
        "stages": stage_names, "stall_ms": stall_us // 1000,
        "order_words": order_words, "order_ok": order_ok, "order_avs_pps": ord_bits["AvsPps"], "order_revs": ord_revs,
        "caps_words": caps_words, "caps_pass": caps_pass, "caps_note": int(re.search(r"kCapsNote\s*=\s*0x([0-9A-Fa-f]+)", res).group(1), 16),
        "caps_no_sce": int(re.search(r"kCapsNoSce\s*=\s*(\d+)", res).group(1)),   # the flag bit: no SCEDB heard, every finding a note
        "steps": steps,   # plan.hpp step_mv: the step of class 0..2 per kind (class 3 = the slams)
    }
    by_enum = {d["enum"]: d["key"] for d in defs}
    for w in caps_words:
        w["key"] = by_enum[w["enum"]]
    t["caps_keys"] = list(dict.fromkeys(w["key"] for w in caps_words))
    _cache["t"] = t
    return t


def section_tables():
    """The Deep charger test's PD spec section (include/k2/chargertest/spec_section.hpp), parsed from the header: the checks of its
    cells in grid order (the kDefs entries kOrder names), the End names, the unit steps of the quantized value and the wire size."""
    if "s" in _cache:
        return _cache["s"]
    text = cxx_names.read(ROOT / "include" / "k2" / "chargertest" / "spec_section.hpp")
    t = load_tables()
    by_enum = {d["enum"]: d for d in t["checks"]}
    order = re.findall(r"C::(\w+)", re.search(r"kOrder\{(.*?)\};", _strip_comments(text), re.S).group(1))
    step = re.search(r"Unit::Us\s*\?\s*(\d+)\s*:\s*u\s*==\s*sc::Unit::Mv\s*\?\s*(\d+)\s*:\s*(\d+)", text)
    s = {"cells": [by_enum[n] for n in order],
         "ends": [re.sub(r"(?<!^)(?=[A-Z])", " ", n).lower() for n in _enum_names(text, "End")],
         "steps": {"us": int(step.group(1)), "mv": int(step.group(2)), "ms": int(step.group(3))},
         "unseen": int(re.search(r"kUnseen\s*=\s*(\d+)", text).group(1)),
         "wire_bytes": SEC_HEADER + SEC_CELL * len(order),
         "detail_bytes": SEC_DETAIL_CELL * len(order)}
    # A record of the first kCellsV1 cells (before the PDO order) or kCellsV2 (before the caps power rules) still loads: the cells after
    # them read as not measured. The detail travels as a head of kCellsV2 cells (spd.rec, remote [7]) and a tail of the rest ([11]).
    s["cells_v1"] = int(re.search(r"kCellsV1\s*=\s*(\d+)", text).group(1))
    s["cells_v2"] = int(re.search(r"kCellsV2\s*=\s*(\d+)", text).group(1))
    s["wire_bytes_v1"] = SEC_HEADER + SEC_CELL * s["cells_v1"]
    s["wire_bytes_v2"] = SEC_HEADER + SEC_CELL * s["cells_v2"]
    s["detail_bytes_v1"] = SEC_DETAIL_CELL * s["cells_v1"]
    s["detail_head_bytes"] = SEC_DETAIL_CELL * s["cells_v2"]
    s["detail_tail_bytes"] = s["detail_bytes"] - s["detail_head_bytes"]
    # Each PPS / AVS range's own cells (specsec::kApdoPps / kApdoAvs: one check per slot, None = no such check on that kind) and its
    # word (RangeTone, Group: range_spec / range_word).
    s["apdo"] = {kind: [None if n == "Count" else by_enum[n]
                        for n in re.findall(r"C::(\w+)", re.search(name + r"\{(.*?)\};", text, re.S).group(1))]
                 for kind, name in (("pps", "kApdoPps"), ("avs", "kApdoAvs"))}
    s["range_tones"] = [n.lower() for n in _enum_names(text, "RangeTone")]
    s["groups"] = [n.lower() for n in _enum_names(text, "Group")]
    s["apdo_bytes"] = 2 + APDO_CELL * len(s["apdo"]["pps"])
    _cache["s"] = s
    return s


def range_word(tone, group):
    """specsec::range_word: "spec" when everything judged passed, "-" when nothing was judged, else the family of the worst failure."""
    s = section_tables()
    t = _name(s["range_tones"], tone)
    return "spec" if t == "pass" else "-" if t == "none" else _name(s["groups"], group)


def split_keys(split):
    """The merged cells' keys the K2's Results grid left out (layout B): a kind whose range lines carry its checks (split["pps"] /
    split["avs"]) drops its block, the PPS block before the AVS one, the observer after them."""
    cells = section_tables()["cells"]
    enums = [d["enum"] for d in cells]
    pps, avs, obs = enums.index("PpsMonotonic"), enums.index("AvsMonotonic"), enums.index("SourceReset")
    keys = set()
    if split.get("pps"):
        keys |= {d["key"] for d in cells[pps:avs]}
    if split.get("avs"):
        keys |= {d["key"] for d in cells[avs:obs]}
    return keys


def decode_range(rec):
    """One range's own spec cells (specsec::to_apdo_wire: the journal record /jr/sa<n>.rec, one entry of the remote stream): its
    APDO position, kind, word and one entry per check of its kind (the cell rules of decode_section plus the detail form's)."""
    s, t = section_tables(), load_tables()
    rec = bytes(rec)
    if len(rec) != s["apdo_bytes"] or not 0 < rec[0] <= 15 or rec[1] > 0x1F:
        raise ValueError("not a PD spec range record")
    avs, tone, group = rec[1] & 1, rec[1] >> 1 & 3, rec[1] >> 3 & 3
    cells = []
    for i, d in enumerate(s["apdo"]["avs" if avs else "pps"]):
        if d is None:
            continue
        code, fails, raw, lo, hi, n, a, b = struct.unpack_from("<BBhhhHBB", rec, 2 + APDO_CELL * i)
        verdict = code & 7
        if verdict >= len(t["verdicts"]):
            raise ValueError(f"PD spec range slot {i} has an unknown verdict")
        name = t["verdicts"][verdict]
        measured = name not in ("pending", "skip")
        value = None if not measured else NEVER if raw == s["unseen"] else raw * s["steps"][d["unit"]] if d["unit"] in s["steps"] else raw
        cell = {"key": d["key"], "label": d["label"], "unit": d["unit"], "verdict": name, "fails": fails, "value": value,
                "value_text": "-" if value is None else ("marginal " if d["marginal"] and name == "unverified" else "") + cell_text(d["key"], d["unit"], value)}
        cell.update(_detail_of(s, t, d, measured, struct.pack("<hhHBB", lo, hi, n, a, b), 0))
        cell.pop("b")
        cells.append(cell)
    return {"pos": rec[0], "kind": "avs" if avs else "pps", "tone": _name(s["range_tones"], tone), "word": range_word(tone, group),
            "cells": cells}


def decode_ranges(b):
    """The remote read 0x0B [9, off] whole: the count with the grid's split on its high bits, then each range (decode_range). Empty =
    no range measured. Returns {"split": {"pps", "avs"}, "ranges": [...]}; raises ValueError on a size the count does not name."""
    b = bytes(b)
    if not b:
        return {"split": {"pps": False, "avs": False}, "ranges": []}
    n, per = b[0] & 15, section_tables()["apdo_bytes"]
    if b[0] & 0xC0 or len(b) != 1 + n * per:
        raise ValueError(f"PD spec ranges are {len(b)} bytes for {n} ranges")
    return {"split": {"pps": bool(b[0] >> 4 & 1), "avs": bool(b[0] >> 5 & 1)},
            "ranges": [decode_range(b[1 + k * per: 1 + (k + 1) * per]) for k in range(n)]}


def decode_section(b, detail=None):
    """The charger test's PD spec section (specsec::to_wire: end, why, flags, then code, fails and the quantized worst value per cell)
    as a dict: how the stage ended, the tally and one entry per check in grid order. `detail` is the second form
    (specsec::to_detail_wire: limit lo, hi, count, a, b per cell, the remote read 0x0B [7, off]): each measured cell then carries
    limit_text, count and at_text ("-" / None for a cell the device kept no detail for: a journal from before it). The detail is the
    head ([7], kCellsV2 cells) with the tail ([11]) appended, or the head alone (older firmware). Raises ValueError on a wrong size
    or value."""
    s, t = section_tables(), load_tables()
    b = bytes(b)
    if len(b) not in (s["wire_bytes"], s["wire_bytes_v1"], s["wire_bytes_v2"]):
        raise ValueError(f"PD spec section is {len(b)} bytes, expected {s['wire_bytes']}")
    if detail is not None and len(detail) not in (s["detail_bytes"], s["detail_bytes_v1"], s["detail_head_bytes"]):
        raise ValueError(f"PD spec detail is {len(detail)} bytes, expected {s['detail_bytes']}")
    n_wire = (len(b) - SEC_HEADER) // SEC_CELL
    if detail is not None:   # an older detail record: the cells past it kept none (count 0)
        detail = bytes(detail) + bytes(s["detail_bytes"] - len(detail))
    end, why, flags = b[0], b[1], b[2]
    if end >= len(s["ends"]) or flags & ~1:
        raise ValueError("not a PD spec section (end or flags out of range)")
    end_name = s["ends"][end]
    why_text = (_name(t["stops"], why) if end_name in ("cancelled", "fault") else
                _name(t["starts"], why) if end_name == "refused" else None)
    cells, order_b, order_lo = [], None, 0
    for i, d in enumerate(s["cells"]):
        # a cell past an older record's: not measured (the firmware loads it as Skip, no data)
        code, fails, raw = struct.unpack_from("<BBh", b, SEC_HEADER + SEC_CELL * i) if i < n_wire else (t["verdicts"].index("skip") | t["skips"].index("no data") << 3, 0, 0)
        verdict, skip = code & 7, (code >> 3) & 15
        if verdict >= len(t["verdicts"]) or skip >= len(t["skips"]):
            raise ValueError(f"PD spec section cell {i} has an unknown verdict or skip reason")
        name = t["verdicts"][verdict]
        measured = name not in ("pending", "skip")
        value = None if not measured else NEVER if raw == s["unseen"] else raw * s["steps"][d["unit"]] if d["unit"] in s["steps"] else raw
        text = "-" if value is None else ("marginal " if d["marginal"] and name == "unverified" else "") + cell_text(d["key"], d["unit"], value)
        cell = {"key": d["key"], "label": d["label"], "unit": d["unit"], "verdict": name,
                "skip": t["skips"][skip] if name == "skip" else None, "fails": fails, "value": value, "value_text": text}
        if detail is not None:
            cell.update(_detail_of(s, t, d, measured, detail, i))
            want = cell.pop("b")
            if d["key"] == "pdo_order" and measured and cell["count"]:
                order_b, order_lo = want or 0, cell["limit"][0]
            if (d["key"] in t["caps_keys"] or d["key"] == "cable_limit") and cell["count"]:   # a caps rule's want rides in the detail's b
                cell["value_text"] = cell_text(d["key"], d["unit"], value, want, cell["limit"][0] if cell["limit"] else 0)
        cells.append(cell)
    if detail is not None and order_b is not None:
        rejudge(cells, claim_of(order_b, order_lo, 0, epr_seen(cells)), value="value", count="count")   # the header's claim in lo since the claim
    tally = {v: sum(1 for c in cells if c["verdict"] == v) for v in ("pass", "fail", "skip", "unverified", "pending")}
    return {"end": end_name, "why": why_text, "unconfirmed": bool(flags & 1), "tally": tally, "cells": cells,
            "detailed": detail is not None and any(c["count"] for c in cells)}


ROWS_MAGIC = b"SPT1"
ROW_BYTES = 10
ROW_FAIL, ROW_PROG = 1, 2


def rows_header_bytes():
    """specsec::kRowsHdr: magic, run id, one u16 count and one u8 worst index per cell of the first kCellsV1 (kRowsCells: the cells
    appended later list no rows), one pad byte."""
    return 8 + 3 * section_tables()["cells_v1"] + 1


def decode_rows(b, run_id=None):
    """The per-transition rows of the spec checks (specsec spec_rows.hpp, the remote read 0x0B [8, off]): the journal's rows file byte
    for byte. Returns one list per grid cell, in grid order, keyed by the check's key: each row is a dict with from_mv / to_mv (a fixed
    transition, 5 V to 9 V) or min_mv / max_mv and step_class (a programmable pass), fail, value (in the check's unit, None when the
    event never came), value_text and margin (a fixed row: the signed distance past the nearest limit in the unit, positive =
    outside, None when no value; a pass: the failing steps), plus the worst row's index per check. Raises ValueError when the file is
    not a rows file (magic, size, a count the file does not hold) or names another run."""
    s = section_tables()
    n_cells, hdr = s["cells_v1"], rows_header_bytes()
    b = bytes(b)
    if len(b) < hdr or b[:4] != ROWS_MAGIC:
        raise ValueError("not a PD spec rows file")
    rid = struct.unpack_from("<I", b, 4)[0]
    if run_id is not None and rid != run_id:
        raise ValueError("PD spec rows belong to another run")
    counts = struct.unpack_from(f"<{n_cells}H", b, 8)
    worst = b[8 + 2 * n_cells: 8 + 3 * n_cells]
    if len(b) != hdr + sum(counts) * ROW_BYTES:
        raise ValueError(f"PD spec rows file is {len(b)} bytes, its counts name {hdr + sum(counts) * ROW_BYTES}")
    cells, at = {}, hdr
    for i, d in enumerate(s["cells"]):
        if i >= n_cells:
            cells[d["key"]] = {"worst": None, "rows": []}
            continue
        step = s["steps"].get(d["unit"], 1)
        rows = []
        for _ in range(counts[i]):
            check, flags, a, bb, value, margin = struct.unpack_from("<BBHHhh", b, at)
            at += ROW_BYTES
            prog = bool(flags & ROW_PROG)
            v = None if value == s["unseen"] else value * step
            row = {"fail": bool(flags & ROW_FAIL), "value": v, "value_text": "never" if v is None else fmt_value(d["unit"], v)}
            if prog:
                row.update({"min_mv": a, "max_mv": bb, "step_class": (flags >> 2) & 3, "failing_steps": margin & 0xFF, "margin": None})
            else:
                row.update({"from_mv": a, "to_mv": bb, "margin": None if margin == s["unseen"] else margin * step})
            rows.append(row)
        if counts[i] and worst[i] >= counts[i]:
            raise ValueError(f"PD spec rows cell {i} names worst row {worst[i]} of {counts[i]}")
        cells[d["key"]] = {"worst": worst[i] if counts[i] else None, "rows": rows}
    return {"run_id": rid, "cells": cells}


def row_name(r):
    """A row's transition in volts, as the K2's list names it: 5->9V, 9->9.5V, or a programmable pass's window (3.3-11V, class 1)."""
    v = lambda mv: f"{mv / 1000:g}"
    if "min_mv" in r:
        return f"{v(r['min_mv'])}-{v(r['max_mv'])}V class {r['step_class']}"
    return f"{v(r['from_mv'])}->{v(r['to_mv'])}V"


def _detail_of(s, t, d, measured, detail, i):
    """The limit, count and place of grid cell i from the detail form: the device's own readings, as its detail page shows them.
    A measured cell with count 0 has none kept (a journal from before the detail record); a cell nothing measured has none to show."""
    lo, hi, n, a, b = struct.unpack_from("<hhHBB", detail, SEC_DETAIL_CELL * i)
    none = {"count": n, "limit": None, "limit_text": None, "at_text": None, "b": None}
    if not measured or not n:
        return none
    def side(raw, high):
        if raw == s["unseen"]:
            return OPEN if high else -OPEN
        return raw * s["steps"][d["unit"]] if d["unit"] in s["steps"] else raw
    lim = {"key": d["key"], "kind": d["kind"], "unit": d["unit"], "lo": side(lo, False), "hi": side(hi, True)}
    k = next(j for j, x in enumerate(t["checks"]) if x["key"] == d["key"])
    return {"count": n, "limit": [lim["lo"], lim["hi"]], "limit_text": fmt_limit(lim),
            "at_text": fmt_at(k, {"key": d["key"], "a": a, "b": b}), "b": b}


def _name(lst, i):
    return lst[i] if 0 <= i < len(lst) else f"#{i}"


def fam_mask_text(mask):
    """The u16 family mask in words: every family, or the names of the selected ones."""
    if not mask & FAM_NEW:
        mask |= 0x1F00 | FAM_NEW | (0xC0 if mask & 2 else 0)   # an old unit mask judged every caps family; its PPS bit carried AVS (and EPR AVS)
    if mask & FAM_ALL == FAM_ALL:
        return "all"
    return ", ".join(n for bit, _, n in FAM_BITS if mask & bit) or "none"


def rev_text(rev):
    """The revision the source reported (major << 4 | minor): "3.2", or "not heard"."""
    return f"{rev >> 4}.{rev & 15}" if rev else "not heard"


def cable_text(cid, ma50, mv1000):
    """The cable line: Off and refused with 0 / 0 read no cable on this attach (result.hpp Cable::unread), the rest the limits judged."""
    name = CABLES[cid] if cid < len(CABLES) else f"cable#{cid}"
    if cid in (1, 6) and not ma50:
        return f"{name} (no cable read: cable rules are notes)"
    return name if not cid else f"{name} ({ma50 * 50 / 1000:g} A, {mv1000} V)"


def tool_tables():
    """The PD Spec tool's cell order and groups (include/k2/chargertest/spec_tool.hpp): the checks of its cells in order, the group
    sizes and the group names (the order the card, the QR share and the K2's Results grid use)."""
    if "tool" in _cache:
        return _cache["tool"]
    text = cxx_names.read(ROOT / "include" / "k2" / "chargertest" / "spec_tool.hpp")
    clean = _strip_comments(text)
    order = re.findall(r"C::(\w+)", re.search(r"kToolOrder\{(.*?)\};", clean, re.S).group(1))
    sizes = [int(x) for x in re.search(r"kToolGroupSize\{([^}]*)\}", clean).group(1).split(",")]
    body = re.search(r"tool_group_name\([^)]*\)\s*\{(.*?)\n\}", text, re.S).group(1)
    names = re.findall(r"case ToolGroup::(\w+):\s*return\s*" + _LIT + ";", body)
    by_enum = {d["enum"]: d["key"] for d in load_tables()["checks"]}
    if len(names) != len(HOST_GROUPS):
        raise ValueError("spec_tool.hpp: the tool groups moved: update HOST_GROUPS")
    out = {"order": [by_enum[n] for n in order], "sizes": sizes, "groups": list(HOST_GROUPS), "device_groups": [n for _, n in names],
           "caps": sizes[0], "v1": int(re.search(r"kChecksV41\s*=\s*(\d+)", _read("result.hpp")).group(1))}
    if sum(sizes) != len(order) or len(out["groups"]) != len(sizes):
        raise ValueError("spec_tool.hpp: the tool groups do not cover the order")
    _cache["tool"] = out
    return out


def share_factor(n, fails):
    """The factor on a failing check's weight by the share of its own measurements that failed (result.hpp share_factor)."""
    min_n, mid_pct, high_pct, mid, high = load_tables()["share"]
    if n < min_n or fails * 100 < n * mid_pct:
        return 1
    return mid if fails * 100 < n * high_pct else high


def check_penalty(d, n, fails, marginal=False, saturated=False):
    """One check's points (result.hpp penalty): none for an inferred limit or no fail, else weight x share_factor, the weight of a
    marginal one being marginal_weight. saturated: fails is a u8 count that stopped at 255 (records before version 3); None when the points then
    depend on the true count."""
    if d.get("inferred") or not fails:
        return 0
    f = share_factor(n, fails)
    if saturated and f != share_factor(n, max(n, fails)):
        return None
    return (load_tables()["marginal_weight"] if marginal else d["weight"]) * f


def total_penalty(checks):
    """The checks' points summed, as the engine's score (saturates at 0xFFFF); None when one is not known."""
    pens = [c.get("penalty", 0) for c in checks]
    return None if None in pens else min(0xFFFF, sum(pens))


def penalty_text(p):
    return "n/a" if p is None else str(p)


def rescore_run(run):
    """A stored run's scores under today's rule, in place, from its checks' own counts (a charger file written by the old rule,
    weight x fails): each check's penalty, the score, the groups. Raises ValueError, leaving the run as it is, when it keeps no counts."""
    t = load_tables()
    inferred = {d["key"] for d in t["checks"] if d["inferred"]}
    checks = run.get("checks")
    if not checks:
        raise ValueError("no checks")
    if run.get("lists"):
        raise ValueError("a merged run keeps no counts per list")
    for c in checks:
        if "key" not in c or any(not isinstance(c.get(k), int) for k in ("weight", "n", "fails")):
            raise ValueError(f"check {c.get('key')} keeps no weight, n or fails")
    groups = [(g, _group_keys(g)) for g in run.get("groups") or []]
    for c in checks:
        c["penalty"] = check_penalty({"weight": c["weight"], "inferred": c["key"] in inferred}, c["n"], c["fails"], bool(c.get("marginal")))
    run["score"] = total_penalty(checks)
    by_key = {c["key"]: c for c in checks}
    for g, keys in groups:
        cells = [by_key[k] for k in keys if k in by_key]
        g["penalty"] = total_penalty(cells)
        w = _worst_fail(cells)
        if w is not None and (g.get("worst") or {}).get("key") != w["key"]:
            g["worst"] = _worst_entry(w)


def _group_keys(g):
    """The checks of a stored group: a key family's (group_summary), or a tool group's of an older export (tool_tables, by name)."""
    t = load_tables()
    if g.get("fam"):
        return [d["key"] for d in t["checks"] if d["fam"] == g["fam"]]
    tt = tool_tables()
    if g.get("group") not in tt["groups"]:
        raise ValueError(f"unknown group {g.get('group')}")
    i = tt["groups"].index(g["group"])
    at = sum(tt["sizes"][:i])
    return tt["order"][at:at + tt["sizes"][i]]


def _worst_fail(cells):
    """A group's worst finding: the failing check with the largest penalty, then the most fails."""
    return max((c for c in cells if c["verdict"] == "fail"), key=lambda c: (c["penalty"] or 0, c["fails"]), default=None)


def _worst_entry(c):
    return {"key": c["key"], "label": c["label"], "text": cell_text(c["key"], c["unit"], c["worst"], c.get("b"), cell_lo(c))}


def group_summary(checks):
    """One line per key family (result.hpp kKeyFamilies, KEY_FAMILY_NAMES) of a decoded run's checks, in key order: the counts, the
    penalty and the worst finding (the failing check with the largest penalty, then the first one). A caps rule (family C) that passed
    with a finding is a note, counted apart."""
    t = load_tables()
    by_key = {c["key"]: c for c in checks}
    fam = {d["key"]: d["fam"] for d in t["checks"]}
    out = []
    for f in t["key_families"]:
        cells = [by_key[k] for k in t["by_key"] if fam[k] == f and k in by_key]
        if not cells:
            continue
        notes = [c for c in cells if (f == "C" and c["verdict"] == "pass" and c["worst"]) or c.get("marginal")]
        fails = [c for c in cells if c["verdict"] == "fail"]
        worst = _worst_fail(cells)
        out.append({"group": KEY_FAMILY_NAMES[f], "fam": f, "pass": sum(c["verdict"] == "pass" for c in cells),
                    "fail": len(fails), "skip": sum(c["verdict"] == "skip" for c in cells),
                    "unverified": sum(c["verdict"] == "unverified" for c in cells), "notes": len(notes),
                    "penalty": total_penalty(cells), "fails_total": sum(c["fails"] for c in fails),
                    "worst": None if worst is None else _worst_entry(worst)})
    return out


def parse_defs(rows, col_bits):
    """result.hpp kDefs rows as dicts. A key's number is 1..99, any step (P15 slots between P10 and P20); ref is it as people read it."""
    return [{"key": k, "ref": f"{fam}{int(num):02d}", "fam": fam, "num": int(num), "cols": col_bits[cols], "label": l, "kind": kd.lower(),
             "unit": u.lower(), "weight": int(w), "inferred": inf == "true"}
            for fam, num, cols, k, l, kd, u, w, inf in
            re.findall(r"\{'(\w)',\s*(\d+),\s*(kCol\w+),\s*" + _LIT + r",\s*" + _LIT + r",\s*Kind::(\w+),\s*Unit::(\w+),\s*(\d+)(?:,\s*(true|false))?\}", rows)]


def by_key_of(defs, fam_order):
    """The keys of defs in display order: family (result.hpp kKeyFamilies), then the number (result.hpp key_rank)."""
    return [d["key"] for d in sorted(defs, key=lambda d: (fam_order.index(d["fam"]), d["num"]))]


def key_ref(key):
    """The check's key as people read it ("T10") from its JSON name."""
    return next(d["ref"] for d in load_tables()["checks"] if d["key"] == key)


def by_key_order(checks):
    """The checks in key order (the display order: family, then number)."""
    rank = {k: i for i, k in enumerate(load_tables()["by_key"])}
    return sorted(checks, key=lambda c: rank.get(c["key"], len(rank)))


def caps_rev_index(rev):
    """result.hpp caps_rev_index: the family of a rule word by its first revision (R2.0 .. R3.3 = 0..4; a soft word, rev 0, with R3.2)."""
    return 4 if rev >= 0x33 else 3 if rev in (0x32, 0) else 2 if rev == 0x31 else 1 if rev == 0x30 else 0


def caps_fails(w, heard):
    """result.hpp caps_fails: whether a word's finding fails at the revision heard (0 = no Revision answer: only a hard word fails)."""
    if w["note"] or not w["rev"]:
        return False
    if w["hard"]:
        return True
    return bool(heard) and heard >= w["rev"] and (not w["until"] or heard <= w["until"])


def _caps_judge(key, heard):
    t = load_tables()
    hard = notes = 0
    for w in t["caps_words"]:
        if w["key"] != key:
            continue
        if w["hard"]:
            hard |= w["bit"]
        elif w["bit"] != t["caps_no_sce"] and not caps_fails(w, heard):
            notes |= w["bit"]
    return hard, notes


# result.hpp claim_loose: the caps words a run stored before the claim computed by the strictest rules: a note at a header claim there.
CLAIM_LOOSE = {"pdp_fixed": 1, "pdp_pps": 2 | 128 | 256}


def word_fail_bits(key, bits, heard, legacy=False):
    """result.hpp word_fail_bits: the finding bits of a word check (the PDO order, a caps rule) that fail at the revision claimed; claim 0
    (not known): the R2.0 .. R3.1 order rules still fail; legacy: a header claim on a run from before it (CLAIM_LOOSE stay notes).
    tests/fixtures/pdspec/word_verdicts.tsv locks it to the engine."""
    t = load_tables()
    if key == "pdo_order":
        return bits & sum(b for b, rv in t["order_revs"] if rv <= (heard or 0x31))
    if key not in t["caps_keys"]:
        return 0
    hard, notes = _caps_judge(key, heard)
    nosce = t["caps_no_sce"]
    loose = CLAIM_LOOSE.get(key, 0) if legacy else 0
    return bits & (hard | (0 if bits & nosce else ~(notes | nosce | loose)))


def _order_cell(checks):
    c = next((c for c in checks if c["key"] == "pdo_order"), None)
    measured = c and c.get("verdict") not in ("pending", "skip") and (c.get("n") or c.get("count"))
    return c if measured else None


def heard_of(checks):
    """The revision the source reported (its Revision answer): the PdoOrder cell's b; 0 = none; None = no order cell measured (the
    run's revision is not known: its word cells stay as kept)."""
    c = _order_cell(checks)
    return (c.get("b") or 0) if c else None


def claim_of(b, lo, meta, epr=False):
    """result.hpp claim_of: the revision the source claims, its Revision answer (order cell b), else its header (order cell lo since the
    claim, else the record's revision byte: a run from before it, legacy), raised to R3.1 by an EPR list (epr, or lo's 0x100).
    {code, from: revision | header | epr | none, header, legacy, answer}."""
    h0 = lo & ~0x100 if lo >= 0 else -1
    ok = 0 <= lo < 0x200 and (h0 in (0x20, 0x30) or (h0 == 0 and lo != 0))   # a claim's lo only
    hl = h0 if ok else 0
    epr = bool(epr) or (ok and bool(lo & 0x100))
    if b:
        c = {"code": b, "from": "revision", "header": hl, "legacy": False, "answer": b}
    elif hl:
        c = {"code": hl, "from": "header", "header": hl, "legacy": False, "answer": 0}
    else:
        h = 0 if ok else 0x30 if meta >= 0x30 else 0x20 if meta >= 0x20 else 0   # no answer kept: the byte is the header's claim
        c = ({"code": h, "from": "header", "header": h, "legacy": True, "answer": 0} if h
             else {"code": 0, "from": "none", "header": 0, "legacy": False, "answer": 0})
    if epr and c["code"] < 0x31:
        c["code"], c["from"] = 0x31, "epr"
    return c


def epr_seen(checks):
    """result.hpp epr_check: an EPR check measured (the EPR caps rule, EPR keep-alive, the EPR AVS walk)."""
    return any((c["key"] in ("pdp_epr", "epr_keepalive") or c["key"].startswith("eavs_")) and c["verdict"] not in ("skip", "pending")
               for c in checks)


def claim(checks, revision=0):
    """A run's claim from its order cell, its revision byte (meta revision) and its EPR checks; None = no order cell measured."""
    c = _order_cell(checks)
    if not c:
        return None
    return claim_of(c.get("b") or 0, c.get("lo") or 0, revision or 0, epr_seen(checks))


def rejudge(checks, cl=None, value="worst", count="n"):
    """The word checks judged again from their bits and the revision claimed (result.hpp word_verdict), as the K2 does when it reads a
    stored run: a re-tag of the rule tables needs no re-run. cl: a claim (claim_of), or the record's revision byte (an int; None or 0 =
    none kept). A cell without its detail (count 0) stays as kept. Returns the claim (None: not known, nothing judged again)."""
    if cl is None or isinstance(cl, int):
        cl = claim(checks, cl or 0)
    if cl is None:
        return None
    for c in checks:
        if c["key"] != "pdo_order" and c["key"] not in load_tables()["caps_keys"]:
            continue
        if c["verdict"] not in ("pass", "fail", "unverified") or not c.get(count) or c.get(value) is None or c[value] >= NEVER:
            continue
        bits = int(c[value])
        c["verdict"] = "fail" if word_fail_bits(c["key"], bits, cl["code"], cl["legacy"]) else "unverified" if bits else "pass"
        c["fails"] = 1 if c["verdict"] == "fail" else 0
        if "penalty" in c:
            c["penalty"] = check_penalty({"weight": c["weight"]}, c[count], c["fails"])
    return cl


def _rev_name(code):
    return f"R{code >> 4}.{code & 15}"


def claim_sum(checks, cl, value="worst", count="n"):
    """The revision-claim line (k2proto.js pdSpecClaimSum): the rules of the claimed revision and the ones before it the run missed (the
    fail bits of its word checks), the first named; a run with the PDP rules skipped says they were not judged. None: no claim."""
    if not cl or not cl["code"]:
        return None
    t = load_tables()
    out = {"code": cl["code"], "from": cl["from"], "header": cl["header"], "legacy": bool(cl["legacy"]),
           "disagree": cl["from"] == "revision" and bool(cl["header"]) and (cl["header"] >> 4) != (cl["code"] >> 4),
           "missed": 0, "first": None, "first_key": None, "first_bit": 0, "caps_judged": 0, "caps_skip": None}
    by_key = {c["key"]: c for c in checks}
    for key in ("pdo_order", "pdp_fixed", "pdp_avs", "pdp_pps", "pdp_epr"):   # the K2's Caps cells (kToolOrder)
        c = by_key.get(key)
        if c is None:
            continue
        if c["verdict"] == "skip":
            if key == "pdp_fixed":
                out["caps_skip"] = c.get("skip") or "skipped"
            continue
        v = c.get(value)
        if c["verdict"] not in ("pass", "fail", "unverified") or not c.get(count) or v is None or v >= NEVER:
            continue
        v = int(v)
        if key != "pdo_order":
            out["caps_judged"] += 1
        f = word_fail_bits(key, v, cl["code"], cl["legacy"])
        b = 1
        while b <= f:
            if f & b:
                out["missed"] += 1
                if out["first"] is None:
                    out["first_key"], out["first_bit"] = key, b
                    if key == "pdo_order":
                        txt = order_text(b)
                    elif b == caps_named_bit(key, v, cell_lo(c)):
                        txt = caps_text(key, b, c.get("b"))
                    else:
                        w = next((w for w in t["caps_words"] if w["key"] == key and w["bit"] == b), None)
                        txt = w["text"].replace("#", "?" + w["unit"], 1) if w else "?"   # its value is the named bit's: the unit only
                    out["first"] = f"{c.get('label', key)}: {txt}"
            b <<= 1
    rv = _rev_name(cl["code"])
    out["verdict"] = "fail" if out["missed"] else "pass"
    said = (f"Revision says {_rev_name(cl['answer'])}" if cl.get("answer") else f"header says {_rev_name(cl['header'])}" if cl["header"] else "")
    src = ((f" (Revision; header says {_rev_name(cl['header'])})" if out["disagree"] else " (Revision)") if cl["from"] == "revision"
           else f" (EPR{'; ' + said if said else ''})" if cl["from"] == "epr" else " (header)")
    out["head"] = f"Claims {rv}{src}"
    if out["missed"]:
        out["body"] = f"{out['missed']} of {rv}'s rules missed, first: {out['first']}"
    elif out["caps_judged"] or not out["caps_skip"]:
        out["body"] = f"meets {rv}"
    else:
        out["body"] = f"meets {rv} on PDO order; PDP rules not judged ({out['caps_skip']})"
    out["text"] = f"{out['head']}: {out['body']}"
    return out


def caps_split(key, bits, heard, legacy=False):
    """result.hpp caps_split: the findings a caps check's value names, by family: (fail mask, note mask), bit i = CAPS_FAMS[i].
    heard = the source's PD revision (major << 4 | minor, 0 = none heard). A finding is a fail when its word fails at that revision
    (caps_fails), else a note; a family with both reads fail. The NoSce flag names no finding."""
    t = load_tables()
    if bits & t["caps_no_sce"]:
        return 0, 0
    hard, notes = _caps_judge(key, heard)
    if legacy:
        notes |= CLAIM_LOOSE.get(key, 0)
    fail = note = 0
    for w in t["caps_words"]:
        if w["key"] != key or not bits & w["bit"]:
            continue
        f = 1 << caps_rev_index(w["rev"])
        if hard & w["bit"] or not notes & w["bit"]:
            fail |= f
        else:
            note |= f
    return fail, note & ~fail


def caps_families(checks, meta, cl=None):
    """The caps findings of a decoded run by the PD revision their rule comes from: the PDO order apart ("Caps order"), then one entry per
    revision R2.0 .. R3.3: key, name, fail / notes (the checks with a failing / a note finding in it), selected (the run asked for it),
    worst (the first failing check's finding in it). Derived from the cells' finding bits and the source's revision (meta), as the K2's own
    Detail rows are; tests/fixtures/pdspec/caps_families.tsv locks it to the engine (result.hpp caps_split)."""
    t = load_tables()
    if cl is None:
        cl = claim(checks, (meta or {}).get("revision") or 0)
    heard, legacy = (cl["code"], cl["legacy"]) if cl else (0, False)   # the claim, as the K2 judges
    mask = (meta or {}).get("families") or 0
    out = [{"key": "order", "name": "Caps order", "fail": 0, "notes": 0, "selected": True, "worst": None}]
    out += [{"key": k, "name": n, "fail": 0, "notes": 0, "selected": not mask & FAM_NEW or bool(mask >> (8 + i) & 1), "worst": None}
            for i, (k, n) in enumerate(CAPS_FAMS)]
    by_key = {c["key"]: c for c in checks}
    for key in ["pdo_order"] + t["caps_keys"]:
        c = by_key.get(key)
        if c is None or c["verdict"] not in ("fail", "pass", "unverified") or (c["verdict"] != "fail" and not c["worst"]):
            continue
        bits = int(c["worst"]) if c["worst"] and c["worst"] < NEVER else 0
        if key == "pdo_order":
            f, nt = (1, 0) if c["verdict"] == "fail" else (0, 1)   # a pass or unverified cell with a finding is a note
            fam = [(out[0], f, nt)]
        else:
            f, nt = caps_split(key, bits, heard, legacy)
            if c["verdict"] == "fail" and not f:   # the cell is the authority: a fail the rule words do not explain sits with its first word
                w = next((w for w in t["caps_words"] if w["key"] == key and bits & w["bit"]), None)
                f, nt = 1 << caps_rev_index(w["rev"] if w else 0x32), 0
            elif c["verdict"] != "fail":
                f, nt = 0, f | nt
            fam = [(out[1 + i], f >> i & 1, nt >> i & 1) for i in range(len(CAPS_FAMS))]
        for i, (e, fl, nl) in enumerate(fam):
            if fl:
                e["fail"] += 1
                if e["worst"] is None:
                    own = bits if key == "pdo_order" else sum(w["bit"] for w in t["caps_words"]
                                                              if w["key"] == key and bits & w["bit"] and caps_rev_index(w["rev"]) == i) or bits
                    lo = cell_lo(c)
                    same = own == bits or caps_named_bit(key, own, lo) == caps_named_bit(key, bits, lo)   # the family's first finding is the cell's: its want is known
                    e["worst"] = {"key": key, "label": c["label"], "text": cell_text(key, c["unit"], own, c.get("b") if same else None, lo)}
            elif nl:
                e["notes"] += 1
    return out


def families_text(mask):
    fams = load_tables()["families"]
    picked = [f for i, f in enumerate(fams) if mask >> i & 1]
    return ", ".join(picked) if picked else "none"


def _t16(v):
    return None if v == NOT_SEEN16 else v


def _t32(v):
    return None if v == NOT_SEEN32 else v


def ps_text(bits):
    """The PPS_Status fault bits as words ("clean" for 0)."""
    return ", ".join(n for bit, n in PS_BITS if bits & bit) or "clean"


def step_text(kind, cls):
    t = load_tables()
    return "slams" if cls >= 3 else f"{t['steps'][kind][cls]} mV"


def stall_caution(tm):
    """The run's caution when the K2 itself was slow (timers word 7): its main loop stalled past kStallUs (host traffic reading the
    store, a flash write), or timings read late were left unjudged. None when neither."""
    stall, n = tm.get("k2_stall_ms", 0), tm.get("suspect", 0)
    if stall < load_tables()["stall_ms"] and not n:
        return None
    stage = _name(load_tables()["stages"], tm.get("k2_stall_stage", 0))
    text = f"K2 loop stalled {stall} ms ({stage})" + (": host traffic during the run?" if stage == "remote" else ".")
    return text + (f" {n} timing{'s' if n != 1 else ''} read late, not judged" if n else "")


def decode_blob(b):
    """The whole blob as a dict: header, per-check verdicts with the worst value and its limits, the timer numbers, the transitions
    and the PPS points (PSC1) or sweep passes (PSC2). Raises ValueError on a wrong magic or a blob shorter than its own header says."""
    t = load_tables()
    b = bytes(b)
    if len(b) < HEADER or b[:4] not in MAGICS:
        raise ValueError("not a PD Spec Check blob (magic PSC1 / PSC2 / PSC3)")
    version = int(b[3:4].decode())
    hdr = HEADER3 if version >= 3 else HEADER
    if len(b) < hdr:
        raise ValueError(f"PD Spec Check blob is {len(b)} bytes, its header needs {hdr}")
    meta = None
    if version >= 3:
        fams, cid, ma50, mv1000, rev, notes = struct.unpack_from("<HBBBBB", b, 16)
        meta = {"families": fams, "families_text": fam_mask_text(fams), "cable": cid, "cable_ma": ma50 * 50, "cable_mv": mv1000 * 1000,
                "cable_text": cable_text(cid, ma50, mv1000), "revision": rev, "revision_text": rev_text(rev), "notes": notes}
    state, stop, n_trans, n_pps = b[4], b[5], b[6], b[7]
    score, elapsed_s = struct.unpack_from("<HH", b, 8)
    flags = b[12]
    n_checks = PSC1_CHECKS if version == 1 else b[13]
    if n_checks > len(t["checks"]):
        raise ValueError(f"blob has {n_checks} checks, this tool knows {len(t['checks'])}")
    caps_note = None if version == 1 else _name(t["caps_notes"], b[14])
    opts = 0 if version == 1 else b[15]
    rec = PPS if version == 1 else PASS
    total = hdr + n_checks * AGG + TIMERS + n_trans * TRANS + n_pps * rec
    if len(b) < total:
        raise ValueError(f"PD Spec Check blob is {len(b)} bytes, its header needs {total}")
    checks = []
    for k, d in enumerate(t["checks"][:n_checks]):
        o = hdr + k * AGG
        verdict, skip, a, bb, n, fails, worst, lo, hi = struct.unpack_from("<BBBBHHiii", b, o)
        vname = _name(t["verdicts"], verdict)
        marg = d["marginal"] and vname == "unverified"   # over by no more than the wire allowance: a note of weight kMarginalWeight
        checks.append({"key": d["key"], "label": d["label"], "kind": d["kind"], "unit": d["unit"], "weight": d["weight"],
                       "verdict": vname, "skip": _name(t["skips"], skip) if skip else None,
                       "n": n, "fails": fails,
                       "penalty": check_penalty(d, n, fails, marg),
                       "worst": None if not n else worst, "lo": lo, "hi": hi, "a": a, "b": bb} | ({"marginal": True} if marg else {}))
        if d["key"] == "source_reset" and a:   # for --json: the level and whether the rest ran, in words
            checks[-1]["at_text"] = loss_text(checks[-1])
    o = hdr + n_checks * AGG
    w = struct.unpack_from("<8I", b, o)
    timers = {"pps_ka_ms": _t32(w[0]), "epr_ka_ms": _t32(w[1]),
              "hr_from_mv": w[2] & 0xFFFF, "hr_off_ms": _t16(w[2] >> 16), "hr_dark_ms": _t16(w[3] & 0xFFFF),
              "hr_on_ms": _t16(w[3] >> 16), "hr_caps_ms": _t16(w[4] & 0xFFFF), "det_from_mv": w[4] >> 16,
              "det_off_ms": _t16(w[5] & 0xFFFF), "det_back_ms": _t16(w[5] >> 16), "poll_gap_ms": w[6],
              # word 7 (0 before): the K2's own longest main-loop stage of the run, and the timings left unjudged for a late read
              "k2_stall_ms": w[7] & 0xFFFF, "k2_stall_stage": (w[7] >> 16) & 0xFF, "suspect": w[7] >> 24}
    o += TIMERS
    trans = []
    for i in range(n_trans):
        f, to, fl, _pad, acc, psrdy, start, band, psrdy_mv, peak, final, gap = struct.unpack_from("<BBBBHHHHHHHH", b, o + i * TRANS)
        trans.append({"from": f, "to": to, "flags": [n for bit, n in TR_FLAGS if fl & bit],
                      "accept_ms": None if acc == NOT_SEEN16 else acc / 10.0, "psrdy_ms": _t16(psrdy), "start_ms": _t16(start),
                      "band_ms": _t16(band), "psrdy_mv": psrdy_mv or None, "peak_mv": peak or None, "final_mv": final or None,
                      "gap_ms": gap})
    o += n_trans * TRANS
    pps, passes = [], []
    for i in range(n_pps if version == 1 else 0):
        pos, steps, mono, acc, set_mv, err, dmin, dmax, settle = struct.unpack_from("<BBBBHhhhH", b, o + i * PPS)
        pps.append({"pos": pos, "steps": steps, "mono_fails": mono, "acc_fails": acc, "set_mv": set_mv, "worst_err_mv": err,
                    "min_delta_mv": dmin, "max_delta_mv": dmax, "max_settle_ms": settle / 10.0})
    t01 = lambda v: None if v == NOT_SEEN16 else v / 10.0
    for i in range(n_pps if version >= 2 else 0):
        (pos, cls, steps, lo, hi, band, psrdy, err, dmin, over, out, f_band, f_psrdy, f_mono, f_acc, f_over, f_out, status,
         track) = struct.unpack_from("<BBHHHHHhhhHBBBBBBBB", b, o + i * PASS)
        kind = "avs" if cls & PASS_AVS else "pps"
        c = cls & 0x7F
        passes.append({"pos": pos, "kind": kind, "class": c, "step": step_text(kind, c), "lo_mv": lo, "hi_mv": hi, "steps": steps,
                       "band_ms": t01(band), "psrdy_ms": t01(psrdy), "worst_err_mv": err,
                       "min_delta_mv": None if dmin == 0x7FFF else dmin, "over_mv": None if over == -0x7FFF else over,
                       "out_ms": t01(out), "fails": {"band": f_band, "ps_rdy": f_psrdy, "monotonic": f_mono, "accuracy": f_acc,
                                                     "overshoot": f_over, "transient": f_out},
                       "status": status, "status_text": ps_text(status) if kind == "pps" else None, "track": bool(track)})
    caps_change = None
    if version >= 3 and b[23] == 1:   # the list-change trailer (pdspec::CapsChange, kChangeBytes): only a stop "source list changed"
        if len(b) < total + CHANGE:
            raise ValueError(f"PD Spec Check blob is {len(b)} bytes, its list-change trailer needs {total + CHANGE}")
        why, fault, pos, fl, fam, item, items, cont, at_ms = struct.unpack_from("<8BI", b, total)
        old, new = struct.unpack_from("<7I", b, total + 12), struct.unpack_from("<7I", b, total + 40)
        caps_change = {"why": _name(t["chg_whys"], why), "fault": _name(t["caps_faults"], fault) if fault else None, "pos": pos,
                       "epr": bool(fl & 1), "cont": bool(cont), "family": _name(t["families"], fam), "item": item, "items": items, "at_ms": at_ms,
                       "old": list(old), "new": list(new)}
    # The fingerprint tail (pdspec::kFpBytes, 1.4 on): the charger's report_card fingerprint, the blob's last 4 bytes; older blobs end
    # without it (None), 0 = no fingerprint was taken.
    end = total + (CHANGE if caps_change is not None else 0)
    fp = struct.unpack_from("<I", b, end)[0] if version >= 3 and len(b) >= end + FP_BYTES else None
    # The provenance tail (pdspec::kProvBytes, 1.4.2 on): the build and the cable the charger saw, after the fingerprint; None before.
    prov = None
    if version >= 3 and len(b) >= end + FP_BYTES + PROV_BYTES:
        import report_card
        prov = report_card.decode_prov(b[end + FP_BYTES:end + FP_BYTES + PROV_BYTES])
    # The probe lists tail (pdspec::ProbeLists, 1.4.3 on): the toggle map and the up/down spans, after the provenance; none before.
    # Found by the length like the tails before it: bytes there that are not a whole list read as none, as an older reader takes them.
    lists, seg = None, None
    if version >= 3 and len(b) > end + FP_BYTES + PROV_BYTES:
        try:
            lists, lend = decode_probe_lists(b, end + FP_BYTES + PROV_BYTES)
            if len(b) >= lend + SEG_BYTES:   # the segment tag (pdspec::SegTag): this run is one list's part of a START (a list change split it)
                seg = decode_seg_tag(b, lend, t)
                if not (lists["toggles"] or lists["updown"] or lists["toggles_more"] or lists["updown_more"]):
                    lists = None   # the header-only list that carries the tag
        except (ValueError, IndexError):
            lists, seg = None, None
    if version >= 2:   # the word checks at today's rule tables (rejudge)
        cl = rejudge(checks, (meta or {}).get("revision") or 0)
    # From the checks' counts, not the header's score: a blob saved by older firmware carries weight x fails there.
    score = total_penalty(checks)
    tally = {v: sum(1 for c in checks if c["verdict"] == v) for v in ("pass", "fail", "skip", "unverified")}
    r = {"version": version, "caps_change": caps_change, "fp": fp, "fw": prov["fw"] if prov else None,
            "cable_seen": prov["cable_seen"] if prov else None, "state": _name(STATES, state), "stop_code": stop, "stop": _name(t["stops"], stop), "score": score,
            "elapsed_s": elapsed_s, "release_unconfirmed": bool(flags & 1), "caps_note": caps_note, "full20": bool(opts & 1),
            "tally": tally, "checks": checks, "timers": timers, "transitions": trans, "pps": pps, "passes": passes, "meta": meta,
            "groups": group_summary(checks) if version >= 3 else None,
            "caps_families": caps_families(checks, meta, cl) if version >= 3 else None,
            "claim": claim_sum(checks, cl) if version >= 2 else None}
    if version != 1 and opts & 4:   # the phone preset (pdspec::kOptPhone): written only when set, as the lists
        r["phone"] = True
    if lists is not None:
        r["probe_lists"] = lists
    if seg is not None:
        r["segment"] = seg
    return r


def _leb(b, o):
    v, s = 0, 0
    while True:
        if o >= len(b) or s > 28:
            raise ValueError("PD Spec record is cut short")
        x = b[o]
        o += 1
        v |= (x & 0x7F) << s
        if not x & 0x80:
            return v, o
        s += 7


def limit_tables():
    """The common limits a version 7 record names by index (tools/pdspec_limits.tsv, written and checked by tests/test_spec_record.cpp
    from spec_record.hpp kCommonLimits): {(check key, k): (lo, hi)} in the cell's units."""
    if "lim" in _cache:
        return _cache["lim"]
    lim = {}
    for line in (ROOT / "tools" / "pdspec_limits.tsv").read_text().splitlines():
        if not line or line.startswith("#"):
            continue
        _ref, key, k, lo, hi = line.split("\t")
        lim[(key, int(k))] = (int(lo), int(hi))
    _cache["lim"] = lim
    return lim


MATRIX_COLS = 11
MATRIX_KINDS = ("none", "fixed", "pps", "avs")
MATRIX_CELLS = ("na", "pass", "fail", "skip")


def matrix_cell(d, code):
    """A matrix cell's word: a measured cell of an inferred-limit check (pps_settle) reads unverified, never fail (its verdict is
    Unverified; firmware before 2026-12-11 stored its out-of-limit cells as fail)."""
    w = MATRIX_CELLS[code]
    return "unverified" if d.get("inferred") and w in ("pass", "fail") else w


def matrix_takes(d, kind, col):
    """True when check d (load_tables entry) has a matrix cell in a column of that kind (result.hpp col_bit)."""
    bit = {1: 1, 2: 2, 3: 8 if col >= 7 else 4}.get(kind, 0)
    return bool(d["cols"] & bit)


def _zig(b, o):
    v, o = _leb(b, o)
    return (v >> 1) ^ -(v & 1), o


def _raw_cells_v13(b, ver, n, tt):
    """The raw cells of a version 1-3 record by check key (kToolOrder, n of them) and the end offset."""
    o, cells = 11, {}
    for i, key in enumerate(tt["order"][:n]):
        if o >= len(b):
            raise ValueError("PD Spec record is cut short")
        code, fails, value, lo, hi, cn, a, bb = b[o], 0, 0, 0, 0, 0, 0, 0
        o += 1
        if code & 7 not in (0, 3):   # not pending, not skip: the cell has its numbers
            if o + 2 > len(b):
                raise ValueError("PD Spec record is cut short")
            if ver >= 3:   # ver 3: the true count as LEB128 (ver 1 / 2: a u8 that saturates at 255)
                fails, o = _leb(b, o)
                if o >= len(b):
                    raise ValueError("PD Spec record is cut short")
                f, o = b[o], o + 1
            else:
                fails, f = b[o], b[o + 1]
                o += 2
            if f & 1: value, o = _zig(b, o)
            if f & 2: lo, o = _zig(b, o)
            if f & 4: hi, o = _zig(b, o)
            if f & 8: cn, o = _leb(b, o)
            if f & 16: a, o = b[o], o + 1
            if f & 32: bb, o = b[o], o + 1
        cells[key] = (code, fails, value, lo, hi, cn, a, bb)
    return cells, o


TOGGLE_PHASES = ["not revisited", "toggling", "stuck high", "stuck low", "quiet"]   # pdspec::TogglePhase


def decode_seg_tag(b, o, t=None):
    """The segment tag (result.hpp SegTag, kSegBytes) at b[o]: this run's place in a START a list change split. continues = it ended on the
    change and the next run goes on; list / next = the list ids (list_epoch.hpp) it ran on and ended on."""
    fl, seg, pas, ev, fresh, act, act_pos, act_mv, lid, nid = struct.unpack_from("<7BHII", b, o)
    return {"continues": bool(fl & 1), "next_pass": bool(fl & 2), "same": bool(fl & 4), "pass": pas, "index": seg, "events": ev, "fresh": fresh,
            "act": SEG_ACTS[act] if act < len(SEG_ACTS) else act, "act_pos": act_pos, "act_mv": act_mv, "list_id": lid, "next_id": nid}


def decode_probe_lists(b, o=0):
    """The probe lists (toggle.hpp ProbeLists: the record's lists section, the blob's tail after the provenance) at b[o]: (a dict, the
    offset past it). toggles: the toggle map's windows; updown: P55's up/down spans; *_more: the ones past the caps (4 an APDO, 8 a run)."""
    if o >= len(b) or o + 1 + b[o] > len(b) or b[o] < 3:
        raise ValueError("PD Spec probe lists are cut short")
    end = o + 1 + b[o]
    nt, ns = b[o + 1] & 15, b[o + 1] >> 4
    if 3 + 11 * nt + 7 * ns > b[o]:
        raise ValueError("PD Spec probe lists are cut short")
    out = {"toggles": [], "toggles_more": b[o + 2], "updown": [], "updown_more": b[o + 3]}
    p = o + 4
    for _ in range(nt):
        lo = b[p + 2] | b[p + 3] << 8
        ph = b[p] >> 4 & 7
        out["toggles"].append({"apdo": b[p] & 15, "avs": bool(b[p + 1] & 8), "lo_mv": lo, "hi_mv": b[p + 4] | b[p + 5] << 8,
                               "at_mv": b[p + 6] | b[p + 7] << 8, "size_mv": 10 * b[p + 8], "trend_mv": 10 * struct.unpack_from("<b", b, p + 9)[0],
                               "phase": TOGGLE_PHASES[ph] if ph < len(TOGGLE_PHASES) else ph, "fine": bool(b[p + 1] & 1),
                               "zoomed": bool(b[p + 1] & 2), "revisited": bool(b[p + 1] & 4), "looks": b[p + 10] & 15, "seen": b[p + 10] >> 4})
        p += 11
    for _ in range(ns):
        out["updown"].append({"apdo": b[p] & 15, "avs": bool(b[p] & 16), "lo_mv": b[p + 1] | b[p + 2] << 8, "hi_mv": b[p + 3] | b[p + 4] << 8,
                              "worst_mv": 10 * struct.unpack_from("<b", b, p + 5)[0], "n": b[p + 6]})
        p += 7
    return out, end


def _raw_cells_v7(b, t):
    """A version 7 record (spec_record.hpp): (seq, flags, the raw cells by check key, the matrix or None, the end offset, the probe lists
    or None). A cell or id this reader does not know is read past; a matrix row past them is not."""
    lim = limit_tables()
    if len(b) < 14:
        raise ValueError("PD Spec record is cut short")
    flags, seq, nid = b[10], b[11] | b[12] << 8, b[13]
    if flags & ~7:
        raise ValueError("PD Spec record has unknown flags")
    o = 14
    if o + nid + 3 > len(b):
        raise ValueError("PD Spec record is cut short")
    present = int.from_bytes(b[o:o + nid], "little")
    o += nid
    kinds = int.from_bytes(b[o:o + 3], "little")
    o += 3
    if flags & 1:
        o += 30   # the run's provenance (the card's section; a link record has none)
    checks = t["checks"]
    cells, rows, unknown = {}, [], False
    for i in range(8 * nid):
        if not present >> i & 1:
            continue
        if o >= len(b):
            raise ValueError("PD Spec record is cut short")
        code, fails, value, lo, hi, cn, a, bb = b[o], 0, 0, 0, 0, 0, 0, 0
        o += 1
        if code & 7 not in (0, 3):
            fails, o = _leb(b, o)
            if o >= len(b):
                raise ValueError("PD Spec record is cut short")
            f, o = b[o], o + 1
            if f & 1: value, o = _zig(b, o)
            if f & 2: lo, o = _zig(b, o)
            if f & 4: hi, o = _zig(b, o)
            if f & 8: cn, o = _leb(b, o)
            if f & 16: a, o = b[o], o + 1
            if f & 32: bb, o = b[o], o + 1
            if f >> 6 and i < len(checks):
                lh = lim.get((checks[i]["key"], f >> 6))
                if lh is None:
                    raise ValueError(f"PD Spec record cell {i} names a limit this reader does not have")
                lo, hi = lh
        if o > len(b):
            raise ValueError("PD Spec record is cut short")
        if i >= len(checks):
            unknown = True
            continue
        key = checks[i]["key"]
        cells[key] = (code, fails, value, lo, hi, cn, a, bb)
        if code & 7 in (1, 2, 4) and checks[i]["cols"]:
            rows.append(checks[i])
    lists = None
    if flags & 4:   # the probe lists, after the cells
        lists, o = decode_probe_lists(b, o)
    matrix = None
    if flags & 2:
        col_kinds = [kinds >> (2 * c) & 3 for c in range(MATRIX_COLS)]
        bit, mrows = 0, {}
        for d in rows:
            row = []
            for c in range(MATRIX_COLS):
                if not matrix_takes(d, col_kinds[c], c):
                    row.append(None)
                    continue
                at = o + bit // 8
                if at >= len(b):
                    raise ValueError("PD Spec record matrix is cut short")
                row.append(matrix_cell(d, b[at] >> (bit % 8) & 3))
                bit += 2
            mrows[d["key"]] = row
        o += (bit + 7) // 8
        matrix = {"kinds": [MATRIX_KINDS[k] for k in col_kinds], "rows": mrows}
        if unknown:
            o = len(b)   # a newer writer's rows follow: not read
    return seq, flags, cells, matrix, o, lists


def decode_tool_record(rec):
    """The PD Spec QR record (type PDS: version 1-3, qrshare_records.hpp pdspec(), the compact form of specsec::ToolResult; version 7,
    spec_record.hpp, cells by id and the result matrix) as a dict of the shape decode_blob gives for a PSC3 blob (meta, checks, tally,
    groups, the per-family summary), plus end / why / unconfirmed and, from version 7, matrix (kinds: the column kinds of PDO 1..11; rows:
    per check key a cell per column, na / pass / fail / skip, None where the check takes no cell). A cell the record has no entry for reads
    pending. The penalty is check_penalty, as the engine's (None: unknown, a saturated count). Raises ValueError on a record that is not whole."""
    b = bytes(rec)
    if len(b) < 11:
        raise ValueError(f"PD Spec record is {len(b)} bytes")
    ver, endb, why, fams, cid, ma50, mv1000, rev, notes, n = struct.unpack_from("<BBBHBBBBBB", b, 0)
    s, t, tt = section_tables(), load_tables(), tool_tables()
    end = endb & 0x7F
    if ver not in (1, 2, 3, 7) or end >= len(s["ends"]) or (ver != 7 and n > len(tt["order"])):
        raise ValueError("not a PD Spec record (version, end or cell count out of range)")
    end_name = s["ends"][end]
    why_text = (_name(t["stops"], why) if end_name in ("cancelled", "fault") else
                _name(t["starts"], why) if end_name == "refused" else None)
    by_key = {d["key"]: d for d in t["checks"]}
    kidx = {d["key"]: j for j, d in enumerate(t["checks"])}
    seq, matrix, lists = 0, None, None
    if ver == 7:
        try:
            seq, _flags, raw, matrix, o, lists = _raw_cells_v7(b, t)
        except IndexError:   # cut inside a cell's fields
            raise ValueError("PD Spec record is cut short") from None
    else:
        raw, o = _raw_cells_v13(b, ver, n, tt)
    checks = []
    for i, key in enumerate(tt["order"]):
        d = by_key[key]
        code, fails, value, lo, hi, cn, a, bb = raw.get(key, (0, 0, 0, 0, 0, 0, 0, 0))
        verdict, skip = code & 7, (code >> 3) & 15
        if verdict >= len(t["verdicts"]) or skip >= len(t["skips"]):
            raise ValueError(f"PD Spec record cell {i} has an unknown verdict or skip reason")
        vname = t["verdicts"][verdict]
        measured = vname not in ("pending", "skip")
        step = s["steps"].get(d["unit"])
        deq = lambda r: NEVER if r == s["unseen"] else r * step if step else r
        side = lambda r, high: (OPEN if high else -OPEN) if r == s["unseen"] else r * step if step else r
        marg = d["marginal"] and vname == "unverified"   # over by no more than the wire allowance (result.hpp marginal)
        c = {"key": key, "label": d["label"], "kind": d["kind"], "unit": d["unit"], "weight": d["weight"], "verdict": vname,
             "skip": t["skips"][skip] if vname == "skip" else None, "n": cn, "fails": fails,
             "penalty": check_penalty(d, cn, fails, marg, ver < 3 and fails >= 255) if measured else 0,
             "worst": deq(value) if measured and cn else None, "lo": side(lo, False), "hi": side(hi, True), "a": a, "b": bb}
        if marg:   # the key only when set (goldens)
            c["marginal"] = True
        c["text"] = ("marginal " if marg else "") + cell_text(key, d["unit"], c["worst"], bb, lo) if measured and cn else "-"
        c["limit_text"] = fmt_limit(c) if measured and cn else None
        c["at_text"] = fmt_at(kidx[key], c) if measured and cn else None
        checks.append(c)
    if o != len(b):
        raise ValueError(f"PD Spec record has {len(b) - o} bytes past its cells")
    meta = {"families": fams, "families_text": fam_mask_text(fams), "cable": cid, "cable_ma": ma50 * 50, "cable_mv": mv1000 * 1000,
            "cable_text": cable_text(cid, ma50, mv1000), "revision": rev, "revision_text": rev_text(rev), "notes": notes}
    cl = rejudge(checks, rev)
    tally = {v: sum(1 for c in checks if c["verdict"] == v) for v in ("pass", "fail", "skip", "unverified", "pending")}
    d = {"version": ver, "end": end_name, "why": why_text, "unconfirmed": bool(endb & 0x80), "tally": tally, "checks": checks,
         "meta": meta, "groups": group_summary(checks), "caps_families": caps_families(checks, meta, cl), "claim": claim_sum(checks, cl)}
    if matrix is not None:
        d["matrix"] = matrix
    if lists is not None:
        d["probe_lists"] = lists
    if ver == 7:
        d["seq"] = seq
    d["text"] = render_record_text(d)
    return d


def fmt_value(unit, v):
    """A check's value in the K2's own words: us as ms with one decimal, ms, mV as V, a count."""
    if v is None:
        return "-"
    if v >= NEVER:
        return "not seen"
    if unit == "us":
        return f"{v / 1000:.1f} ms"
    if unit == "ms":
        return f"{v} ms"
    if unit == "mv":
        return f"{v / 1000:.3f} V"
    if unit == "mv1":   # a step's move, whole mV in a cell
        return f"{v / 1000:.3f} V"
    if unit == "pct":   # hundredths of a percent (a gain error)
        return ("+" if v > 0 else "") + f"{v / 100:.2f} %"   # a plus sign only for a positive error, as the web reader
    return str(v)


GAIN_KEYS = ("pps_gain", "avs_gain", "eavs_gain")
RANGE_KEYS = ("pps_range", "avs_range", "eavs_range")


def gain_offset_mv(b):
    """A gain cell's b: the line's offset at 0 V in 10 mV, signed (prog_shape.hpp offset_byte)."""
    return ((b or 0) - 256 if (b or 0) > 127 else (b or 0)) * 10


def units_bug(e4):
    """prog_shape.hpp units_bug: an AVS line near 0.80 or 1.25 (20 mV and 25 mV units mixed up)."""
    return abs(e4 + 2000) <= 300 or abs(e4 - 2500) <= 300


def range_text(c):
    """A range cell as the K2 words it: adv 5.0-21.0 V, eff 5.0-20.9 V; a fold or a plateau named when the top fell short. The advertised
    top is the limit (lo) plus the pass's step, its bottom in hi, the effective bottom in b (100 mV), a bit 7 = a fold, bit 6 = the
    window cut at the K2's monitor ceiling."""
    kind = "pps" if c["key"] == "pps_range" else "avs"
    top = c["lo"] + load_tables()["steps"][kind][(c["a"] >> 4) & 3]
    t = f"adv {c['hi'] / 1000:.1f}-{top / 1000:.1f} V, eff {c['b'] / 10:.1f}-{c['worst'] / 1000:.1f} V"
    if c["worst"] < c["lo"]:
        t += " (fold)" if c["a"] & 0x80 else " (plateau)"
    if c["a"] & 0x40:   # the window cut at the K2's monitor ceiling: the APDO goes higher
        t += ", K2 max"
    return t


def order_text(bits):
    """The PDO order finding in the K2's words (pdspec::order_name): the worst rule the list broke, or "in order"."""
    t = load_tables()
    return next((w for bit, w in t["order_words"] if bits & bit), t["order_ok"])


CAPS_NAMED_SHIFT = 10   # result.hpp kCapsNamedShift: lo bits 10..13 = the named bit's index + 1


def cell_lo(c):
    """A decoded cell's lo (the record's "lo", or the section form's limit), 0 when not kept."""
    if c.get("lo") is not None:
        return c["lo"]
    lim = c.get("limit")
    return lim[0] if lim else 0


def caps_named_bit(key, bits, lo=0):
    """result.hpp caps_named_bit: the bit a caps cell names and its a / b belong to, kept in lo bits 10..13 (index + 1) by the tool's runs;
    0 (an older run, the charger test's Deep stage) or a bit not in the value: the lowest bit."""
    i = (int(lo or 0) >> CAPS_NAMED_SHIFT) & 15
    named = 1 << (i - 1) if i else 0
    return named if named & bits else bits & -bits


def caps_text(key, bits, b=None, lo=0):
    """A caps power rule's finding in the K2's words (spectext::put_word): the named bit's text (caps_named_bit) with b in place of '#'
    (V whole volts, A 50 mA steps, W whole watts; '?' when the detail is not known), "fits PDP" when no bit is set."""
    t = load_tables()
    named = caps_named_bit(key, bits, lo)
    w = next((w for w in t["caps_words"] if w["key"] == key and named & w["bit"]), None)
    if w is None:
        return t["caps_pass"]
    if b is None:
        want = "?"
    elif w["unit"] == "A":
        want = f"{b // 20}" + (f".{(b % 20) * 5:02d}".rstrip("0") if b % 20 else "")
    else:
        want = str(b)
    return w["text"].replace("#", want + w["unit"])


UNASKED_WORD = "cable never asked"   # result.hpp kCapsUnasked's word (pdp_fixed, or pdp_epr when the fixed set fails)
UNASKED_TEXT = "the charger did not read the cable"


def cable_caution(checks):
    """The caution of a charger that never asked the presented cable though it needs its rating (EPR capable, over 60 W, or an offer above
    3 A), whichever caps cell carries it and whatever that cell names; None when no cell does."""
    bits = {(w["key"], w["bit"]) for w in load_tables()["caps_words"] if w["text"] == UNASKED_WORD}
    hit = any(c["key"] == k and c["verdict"] != "skip" and (c["worst"] or 0) & b for c in checks for k, b in bits)
    return UNASKED_TEXT[0].upper() + UNASKED_TEXT[1:] if hit else None


def note_text(key, bits, lo=0):
    """Why a word check's finding is a note (spectext::put_note): the PD revision the named finding fails from (the caps word's own;
    the PDO order's AVS after PPS is R3.2), or a soft finding that is a note at every revision."""
    t = load_tables()
    named = caps_named_bit(key, bits or 0, lo) if key in t["caps_keys"] else (bits or 0)
    w = next((w for w in t["caps_words"] if w["key"] == key and named & w["bit"]), None)
    if key in t["caps_keys"] and (bits or 0) & t["caps_no_sce"]:
        return "no SCE answer: the PDP of the PDOs is a bound"
    if w is not None and w["text"] == UNASKED_WORD:
        return UNASKED_TEXT + ", no penalty"
    if w is not None and (not w["rev"] or w["note"]):
        return "a note at every revision"
    if w is not None and w["until"]:   # a rule a later revision replaced
        return f"a fail on PD R{w['rev'] >> 4}.{w['rev'] & 15}-{w['until'] >> 4}.{w['until'] & 15}"
    rev = w["rev"] if w is not None else next((rv for b, rv in t["order_revs"] if (bits or 0) & b), 0x32)
    return f"a fail from PD R{rev >> 4}.{rev & 15} on"


EPR_REFUSED = {1: "cable not EPR capable", 2: "source failed to become VCONN source", 3: "sink RDO flag clear", 4: "source cannot enter now",
               5: "PDO flag clear"}   # EPR_Mode Enter Failed's data byte (pd_trace.EPR_ENTER_FAILED)


def limit_word(v, b=None):
    """The cable limit's finding (spectext::put_limit_word): value = result.hpp kLimOffer 1 / kLimEpr 2; b = the offer's current in 50 mA,
    on a pass the EPR refusal's reason (0 = no EPR offered, 0xFF = no reply)."""
    out = []
    if v & 1:
        out.append(("an offer" if b is None else f"{b / 20:g} A") + " over the cable's limit")
    if v & 2:
        out.append("EPR entered")
    if out or b is None:
        return ", ".join(out) or "limit kept"
    return "limit kept" + ("" if b == 0 else ", EPR refused: " + ("no reply" if b == 0xFF else EPR_REFUSED.get(b, f"reason {b}")))


def cell_text(key, unit, v, b=None, lo=0):
    """A cell's worst value as the K2 words it: PPS_Status bits, the PDO order and the caps rule findings as words, the rest by unit.
    b: a caps rule's want (the detail's b); lo: the detail's lo (caps_named_bit)."""
    if v is not None and v < NEVER:
        if key == "pps_status":
            return ps_text(v)
        if key == "pdo_order":
            return order_text(v)
        if key == "cable_limit":
            return limit_word(v, b)
        if key in load_tables()["caps_keys"]:
            return caps_text(key, v, b, lo)
        if key in GAIN_KEYS:   # the gain error and the line's offset; an AVS line near 0.80 / 1.25 is a units bug
            off = gain_offset_mv(b)
            return fmt_value("pct", v) + ", offset " + ("+" if off > 0 else "") + f"{off / 1000:.2f} V" + (", units bug" if key != "pps_gain" and units_bug(v) else "")
    return fmt_value(unit, v)


def fmt_limit(c):
    if c.get("key") == "cable_limit":
        return "the cable's rating, no EPR"
    if c.get("key") == "pdo_order":   # the limit is the rule set (spectext::detail_value): AVS after PPS fails from PD R3.2 on
        return "later rules: note" if c["hi"] else "spec order"   # hi: findings above the claim, notes
    if c.get("key") in load_tables()["caps_keys"]:   # the PDP the rules used and its source (caps_meas lo: watts, 0x100 = the SCEDB, 0x200 = none heard)
        return f"PDP {int(c['lo']) & 0xFF}W, " + ("no SCE" if int(c["lo"]) & 0x200 else "ext" if int(c["lo"]) & 0x100 else "PDOs")
    u, lo, hi = c["unit"], c["lo"], c["hi"]
    if c["kind"] == "max" or (c["kind"] == "range" and lo <= -OPEN):
        return "<= " + fmt_value(u, hi)
    if c["kind"] == "min" or (c["kind"] == "range" and hi >= OPEN):
        return ">= " + fmt_value(u, lo)
    return f"{fmt_value(u, lo)} .. {fmt_value(u, hi)}"


def loss_text(c):
    """source_reset's where (result.hpp kLossPos in a / b): the PDO and the level the source dropped the link at, how, how often (the
    value, when the reader has it) and whether what was left there was not run."""
    a, n = c["a"], c.get("worst")
    mv = (c["b"] + (256 if a & 0x10 else 0)) * 100
    return (f"PDO {a & 15} {mv / 1000:.1f} V, {'VBUS cut' if a & 0x20 else 'Hard Reset'}" + (f", {n} times" if n and n > 1 else "")
            + (", rest not run" if a & 0x80 else ""))


def fmt_at(k, c, version=2, passes=None):
    """Where the worst value came from: a PDO pair (transition checks), an APDO move (PSC2: position, step class, direction and the
    level asked for; PSC1: an APDO point), a PDO or the source (timers). accept_time is shared by both kinds of move: a programmable
    one carries the level in 100 mV in b (33 and up), a fixed one a PDO index (under 16); passes name the APDO's kind."""
    fam = next(d["fam"] for d in load_tables()["checks"] if d["key"] == c["key"])   # the key's family (k: the wire index, unused)
    if c["key"] == "source_reset" and c["a"]:
        return loss_text(c)
    if c["key"] == "pdo_order":   # the object that broke the order, with the source's PD revision (major << 4 | minor, 0 = none)
        return (f"PDO {c['a']}" if c["a"] else "the source") + (f", rev {c['b'] >> 4}.{c['b'] & 15}" if c["b"] else "")
    if c["key"] in load_tables()["caps_keys"] or c["key"] == "cable_limit":   # the PDO the finding names (b is the want, shown in the finding)
        return f"PDO {c['a']}" if c["a"] else "the source"
    if c["key"] in GAIN_KEYS or c["key"] in RANGE_KEYS:   # a whole pass: its APDO and step (b is the offset / the effective bottom)
        kind = "pps" if c["key"].startswith("pps_") else "avs"
        at = f"APDO {c['a'] & 15} {step_text(kind, (c['a'] >> 4) & 3)} pass"
        return at + (": " + range_text(c) if c["key"] in RANGE_KEYS and c.get("worst") is not None else "")
    if c["key"] == "pps_keepalive" and c["b"] & 1:   # pdspec::kKaPpsWithdrawn: the list came back without its PPS until a re-attach
        return (f"PDO {c['a']}" if c["a"] else "the source") + ", PPS withdrawn after timeout until re-attach"
    walk = fam in "TF"   # the fixed transitions' checks
    shared_prog = version >= 2 and walk and c["b"] >= 16
    if walk and not shared_prog:
        return f"PDO {c['a']} to {c['b']}"
    prog = shared_prog or fam in "PAEX"
    if prog and version == 1:
        return f"APDO {c['a']}, point {c['b']}"
    if prog:
        a = c["a"]
        if shared_prog:
            kind = next((p["kind"] for p in passes or [] if p["pos"] == a & 15), "pps")
        else:
            kind = "avs" if c["key"].startswith(("avs_", "eavs_")) else "pps"
        return f"APDO {a & 15} {step_text(kind, (a >> 4) & 7)} {'down' if a & 0x80 else 'up'} to {c['b'] / 10:.1f} V"
    return f"PDO {c['a']}" if c["a"] else "the source"


def caps_family_lines(fams):
    """The per-revision caps rows of a decoded run (caps_families): the revision's fails and notes, the first failing finding."""
    out = []
    for f in fams or []:
        w = f["worst"]
        out.append(f"  {f['name']:<12} " + (f"fail {f['fail']}  note {f['notes']}" if f["selected"] else "not run") + (f"  worst {w['label']}: {w['text']}" if w else ""))
    return out


def render_record_text(d):
    """The readable form of a decode_tool_record dict: header, the per-family summary, one line per measured check."""
    tl, m = d["tally"], d["meta"]
    pen = penalty_text(total_penalty(d["checks"]))
    lines = [f"PD Spec run {d['end']}" + (f" ({d['why']})" if d["why"] else "") + (", return to 5 V not confirmed" if d["unconfirmed"] else ""),
             f"score {pen} (0 = ideal)  pass {tl['pass']}  fail {tl['fail']}  skip {tl['skip']}  unverified {tl['unverified']}",
             f"families: {m['families_text']}; cable: {m['cable_text']}; source revision: {m['revision_text']}; notes {m['notes']}"]
    if d.get("claim"):
        lines.append(d["claim"]["text"])
    for g in d["groups"]:
        w = g["worst"]
        lines.append(f"  {g['group']:<12} pass {g['pass']:<2} fail {g['fail']:<2} skip {g['skip']:<2} note {g['notes']:<2} penalty {penalty_text(g['penalty']):<4}"
                     + (f" worst {w['label']}: {w['text']}" if w else ""))
    lines += caps_family_lines(d.get("caps_families"))
    for c in by_key_order(d["checks"]):
        if c["verdict"] in ("pending", "skip"):
            continue
        lines.append(f"  {key_ref(c['key'])} {c['key']:<15} {'marginal' if c.get('marginal') else c['verdict']:<10} worst {c['text']:<11} limit {c['limit_text'] or '-':<22} n {c['n']:<3} "
                     f"fails {c['fails']:<3}" + (f"  penalty {penalty_text(c['penalty'])}" if c["penalty"] != 0 else "")
                     + (f"  at {c['at_text']}" if c["key"] == "source_reset" and c["a"] else ""))
    lines += matrix_lines(d.get("matrix"))
    lines += probe_lines(d.get("probe_lists"))
    return "\n".join(lines)


def probe_lines(pl):
    """The probe lists as text: the toggle map's windows and P55's up/down spans, each with the count past the caps."""
    if not pl:
        return []
    v = lambda mv: f"{mv / 1000:.2f}"
    out = []
    if pl["toggles"] or pl["toggles_more"]:
        out.append("toggles:")
        for x in pl["toggles"]:
            out.append(f"  APDO {x['apdo']} {v(x['lo_mv'])}-{v(x['hi_mv'])} V at {v(x['at_mv'])} V: {x['size_mv']} mV, trend {x['trend_mv']} mV, "
                       f"{x['phase']}, off in {x['seen']} of {x['looks']} looks")
        if pl["toggles_more"]:
            out.append(f"  +{pl['toggles_more']} more")
    if pl["updown"] or pl["updown_more"]:
        out.append("up/down (the leg that landed high):")
        for x in pl["updown"]:
            leg = "up" if x["worst_mv"] < 0 else "down"
            out.append(f"  APDO {x['apdo']} {v(x['lo_mv'])}-{v(x['hi_mv'])} V: {leg} leg {abs(x['worst_mv'])} mV high, {x['n']} level" + ("" if x["n"] == 1 else "s"))
        if pl["updown_more"]:
            out.append(f"  +{pl['updown_more']} more")
    return out


MATRIX_MARK = {"na": ".", "pass": "P", "fail": "F", "skip": "S", "unverified": "U", None: " "}


def matrix_lines(mx):
    """The result matrix of a version 7 record as text: the columns with a PDO kind, one row per check (key order)."""
    if not mx:
        return []
    cols = [i for i, k in enumerate(mx["kinds"]) if k != "none"]
    abbr = {"fixed": "F", "pps": "P", "avs": "A"}
    head = "  matrix " + " ".join(f"{i + 1}{abbr[mx['kinds'][i]]}".rjust(3) for i in cols) + "   (P pass, F fail, S skip, U unverified, . n/a)"
    rank = {k: i for i, k in enumerate(load_tables()["by_key"])}
    out = [head]
    for key in sorted(mx["rows"], key=lambda k: rank.get(k, len(rank))):
        row = mx["rows"][key]
        out.append(f"  {key_ref(key):<6}" + " ".join(MATRIX_MARK[row[i]].rjust(3) for i in cols))
    return out


def _list_text(words, epr):
    """A PDO list as 'n: text' pairs; the EPR list's words are its positions 8-11."""
    from report_card import pdo_text
    out = [f"{i + (8 if epr else 1)}: {pdo_text(w)}" for i, w in enumerate(words) if w]
    return "; ".join(out) or "empty"


def caps_change_lines(c, seg=None):
    """The 'source list changed' stop: why, when, where in the run, the run's list and the list that replaced it. A change the run went on
    from (cont) says so, and what the K2 did right before it."""
    if not c:
        return []
    where = f"{c['family']} {c['item'] + 1}/{c['items']}" if c["items"] else c["family"]
    why = c["why"] + (f" ({c['fault']})" if c["fault"] else "") + (f" at PDO {c['pos']}" if c["pos"] else "")
    if c.get("cont"):
        act = (seg or {}).get("act", "none")
        by = f"after the K2's {act}" + (f" of PDO {seg['act_pos']}" if seg and seg.get("act_pos") else "") if act != "none" else "by itself"
        head = f"source list changed {by}: {why}; {c['at_ms']} ms into the run, {where}; the run goes on in the next record"
    else:
        head = f"source list changed: {why}; {c['at_ms']} ms into the run, {where}"
    return [head,
            f"  run list: {_list_text(c['old'], False)}",
            f"  new list{' (EPR)' if c['epr'] else ''}: {_list_text(c['new'], c['epr'])}"]


def segment_lines(r):
    """The place of a run in a START a list change split (segment tag), or the merged view's lists."""
    if r.get("lists"):   # a merged view: one line per list
        out = [f"{len(r['lists'])} source lists judged (the checks below are merged: worst cell, counts added):"]
        for l in r["lists"]:
            ch = f"; {l['why']} at PDO {l['pos']} after {l['at_s']} s" + (f", after the K2's {l['act']}" if l["act"] != "none" else ", by itself") if l.get("why") else ""
            pres = f" [presentation {l['pass'] + 1}: {l['cable']}]" if any(x.get("pass") for x in r["lists"]) else ""
            out.append(f"  list {l['n']}{pres}: {l['text']}; score {l['score']}, fail {l['fail']}, run {l['stop']}{ch}")
        return out
    s = r.get("segment")
    if not s:
        return []
    what = "presentation " + str(s["pass"] + 1) + " of a START that shows each unlock" if s.get("pass") or s.get("next_pass") else "a START a list change split"
    return [f"run {s['index'] + 1} of {what}" + ("; the next list goes on in the next record" if s["continues"] else "; a presentation follows" if s.get("next_pass") else "; the last one")
            + ("; the list is the one an earlier presentation judged, nothing measured" if s.get("same") else "")]


def run_line(card, r):
    """One line for a saved run: its card, place in the START (presentation and run), list signature, score, failed checks, stop, time, cable."""
    seg = r.get("segment") or {}
    m = r.get("meta") or {}
    sig = f"{r['fp']:08X}" if r.get("fp") is not None else "n/a"
    return (f"card {card}: presentation {seg.get('pass', 0) + 1}, run {seg.get('index', 0) + 1}, sig {sig}, score {r['score']}, "
            f"{r['tally']['fail']} fails, {r['stop']}, {r['elapsed_s']} s" + (f", cable {m['cable_text']}" if m.get("cable_text") else ""))


def _seg_list_words(results):
    """Each result's list words: its own change trailer's old list, else the list the one before ended on."""
    words, prev_new, pas = [], None, 0
    for r in results:
        p = (r.get("segment") or {}).get("pass", 0)
        if p != pas:   # a presentation's first list is not what the one before ended on
            prev_new, pas = None, p
        c = r.get("caps_change")
        words.append(c["old"] if c and c.get("old") else prev_new)
        prev_new = c["new"] if c and not c.get("epr") else prev_new
    return words


def merge_segments(results):
    """One result from the runs of one START a list change split (decoded blobs, any order; each carries its segment tag): every check is
    its worst cell across the lists (fail, else pass, else a note, else the last list's skip), counts added, with the lists it was measured
    on and failed on; the score is the merged cells'. lists = one entry per list: its words as text, score, fails, stop, and the change that
    ended it. The last list's result carries the rest (revision, cable, timers). A plain result merges to itself."""
    rs = sorted(results, key=lambda r: (r.get("segment") or {}).get("index", 0))
    if len(rs) < 2:
        return rs[0] if rs else None
    words = _seg_list_words(rs)
    base = dict(rs[-1])
    rank = {"fail": 3, "pass": 2, "unverified": 1, "skip": 0}
    checks = []
    for i, c0 in enumerate(rs[-1]["checks"]):
        cands = [(k, r["checks"][i]) for k, r in enumerate(rs) if i < len(r["checks"])]
        best = max(cands, key=lambda kc: (rank.get(kc[1]["verdict"], 0), kc[1].get("penalty") or 0, kc[1].get("n", 0), kc[0]))[1]
        c = dict(best)
        c["n"] = sum(x.get("n", 0) for _, x in cands)
        c["fails"] = sum(x.get("fails", 0) for _, x in cands)
        c["on_lists"] = [k + 1 for k, x in cands if x.get("n", 0) > 0]
        c["fail_lists"] = [k + 1 for k, x in cands if x["verdict"] == "fail"]
        checks.append(c)
    base["checks"] = checks
    base["tally"] = {v: sum(1 for c in checks if c["verdict"] == v) for v in ("pass", "fail", "skip", "unverified")}
    base["score"] = total_penalty(checks)
    base["elapsed_s"] = sum(r["elapsed_s"] for r in rs)
    base["caps_change"] = rs[-1].get("caps_change")
    base["groups"] = group_summary(checks)
    lists = []
    for k, r in enumerate(rs):
        c = r.get("caps_change") or {}
        seg = r.get("segment") or {}
        same = seg.get("same")
        lists.append({"n": k + 1, "pass": seg.get("pass", 0), "cable": (r.get("meta") or {}).get("cable_text"), "same": bool(same),
                      "text": "same list as an earlier presentation's" if same else _list_text(words[k], False) if words[k] else "list not recorded", "score": r["score"],
                      "fail": r["tally"]["fail"], "stop": r["stop"], "id": seg.get("list_id"),
                      "why": c.get("why") if c.get("cont") else None, "pos": c.get("pos"), "at_s": round(c.get("at_ms", 0) / 1000, 1),
                      "act": seg.get("act", "none")})
    base["lists"] = lists
    base["merged"] = True
    return base


def render_text(r):
    """A readable report: header, one line per check, then the timers, transitions and PPS points."""
    tl = r["tally"]
    lines = [f"PD Spec Check {r['state']}: {r['stop']}; {r['elapsed_s']} s",
             f"score {r['score']} (penalty, 0 = ideal; weights provisional, see docs/features/PD_SPEC_CHECK.md)  "
             f"pass {tl['pass']}  fail {tl['fail']}  skip {tl['skip']}  unverified {tl['unverified']}"]
    m = r.get("meta")
    if m:
        lines.append(f"families: {m['families_text']}; cable: {m['cable_text']}; source revision: {m['revision_text']}; notes {m['notes']}")
    if r.get("claim"):
        lines.append(r["claim"]["text"])
    for g in r.get("groups") or []:
        w = g["worst"]
        lines.append(f"  {g['group']:<12} pass {g['pass']:<2} fail {g['fail']:<2} skip {g['skip']:<2} note {g['notes']:<2} penalty {penalty_text(g['penalty']):<4}"
                     + (f" worst {w['label']}: {w['text']}" if w else ""))
    lines += caps_family_lines(r.get("caps_families"))
    lines += caps_change_lines(r.get("caps_change"), r.get("segment"))
    lines += segment_lines(r)
    if r.get("caps_note"):
        lines.append(f"caps note (advisory, no verdict): {r['caps_note']}")
    if r["release_unconfirmed"]:
        lines.append("WARNING: the end-of-run return to 5 V was not confirmed: unplug the charger")
    lines.append("checks:")
    for k, c in enumerate(r["checks"]):
        if c["verdict"] == "skip":
            lines.append(f"  {c['key']:<15} skip       {c['skip'] or '-'}")
            continue
        worst = cell_text(c["key"], c["unit"], c["worst"], c.get("b"), cell_lo(c))
        lines.append(f"  {c['key']:<15} {'marginal' if c.get('marginal') else c['verdict']:<10} worst {worst:<11} limit {fmt_limit(c):<22} "
                     f"n {c['n']:<3} fails {c['fails']:<3} at {fmt_at(k, c, r.get('version', 2), r.get('passes'))}"
                     + (f"  penalty {penalty_text(c['penalty'])}" if c["penalty"] != 0 else ""))
    lines += probe_lines(r.get("probe_lists"))
    tm = r["timers"]
    ms = lambda v: "-" if v is None else f"{v} ms"
    lines.append(f"timers: PPS timeout {ms(tm['pps_ka_ms'])}, EPR timeout {ms(tm['epr_ka_ms'])}; Hard Reset from "
                 f"{tm['hr_from_mv']} mV: off {ms(tm['hr_off_ms'])}, dark {ms(tm['hr_dark_ms'])}, on {ms(tm['hr_on_ms'])}, "
                 f"caps {ms(tm['hr_caps_ms'])}; detach from {tm['det_from_mv']} mV: off {ms(tm['det_off_ms'])}, "
                 f"back {ms(tm['det_back_ms'])}; poll gap {tm['poll_gap_ms']} ms")
    if cable_caution(r["checks"]):
        lines.append(f"CAUTION: {cable_caution(r['checks'])}")
    if stall_caution(tm):
        lines.append(f"CAUTION: {stall_caution(tm)}")
    if r["transitions"]:
        lines.append("transitions (ms from Accept; mV):")
        lines.append("  from to  accept psrdy start  band  psrdy_mv peak_mv final_mv gap  flags")
        for x in r["transitions"]:
            f = lambda v: "-" if v is None else str(v)
            lines.append(f"  {x['from']:>4} {x['to']:>2}  {f(x['accept_ms']):>6} {f(x['psrdy_ms']):>5} {f(x['start_ms']):>5} "
                         f"{f(x['band_ms']):>5} {f(x['psrdy_mv']):>8} {f(x['peak_mv']):>7} {f(x['final_mv']):>8} {x['gap_ms']:>4}  "
                         + ",".join(x["flags"]))
    if r["pps"]:
        lines.append("PPS points (20 mV steps):")
        for p in r["pps"]:
            lines.append(f"  APDO {p['pos']} at {p['set_mv']} mV: {p['steps']} steps, worst error {p['worst_err_mv']} mV, step "
                         f"{p['min_delta_mv']}..{p['max_delta_mv']} mV, settle <= {p['max_settle_ms']:.1f} ms, "
                         f"fails monotonic {p['mono_fails']} accuracy {p['acc_fails']}")
    if r.get("passes"):
        f1 = lambda v: "-" if v is None else f"{v:.1f}"
        lines.append("programmable passes (ms from Accept; band = in vPpsNew/vAvsNew, settle on the final level for 20 mV; "
                     + ("20 mV over the whole window" if r.get("full20") else "20 mV over the fine zones or the phone bands") + "):")
        lines.append("  APDO kind step     window          moves band  ps_rdy err  dmin over out   fails band/rdy/mono/acc/ovs/out  status")
        for p in r["passes"]:
            fl = p["fails"]
            lines.append(f"  {p['pos']:>4} {p['kind']:<4} {p['step']:<8} {p['lo_mv']:>5}..{p['hi_mv']:<5} mV {p['steps']:>5} "
                         f"{f1(p['band_ms']):>5} {f1(p['psrdy_ms']):>6} {p['worst_err_mv']:>4} "
                         f"{'-' if p['min_delta_mv'] is None else p['min_delta_mv']:>5} {'-' if p['over_mv'] is None else p['over_mv']:>4} "
                         f"{f1(p['out_ms']):>5}   {fl['band']}/{fl['ps_rdy']}/{fl['monotonic']}/{fl['accuracy']}/{fl['overshoot']}/"
                         f"{fl['transient']}" + (f"  {p['status_text']}" if p["status_text"] else ""))
    return "\n".join(lines)
