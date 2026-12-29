#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Compact, human-readable summary of a charger-test result export.

Usage: charger_summary.py RESULTS.json   (the file written by `k2_remote.py charger-test results --out`)
Also used by `k2_remote.py charger-test summary`. summarize_card() renders one report card (the dict of
tools/report_card.py) in the same style, for `k2_remote.py cards show`.
"""
import json
import sys

import oem_watts
import pd_version
import report_card
import step_label

PROTO_NAMES = {"pd2-fixed": "PD2 fixed", "pd3x-fixed": "PD fixed", "epr-fixed": "EPR fixed", "spr-avs": "SPR AVS",
               "epr-avs": "EPR AVS", "pps": "PPS", "qc2": "QC2", "qc3": "QC3", "qc3+": "QC3+", "afc": "AFC",
               "fcp": "FCP", "scp": "SCP", "vooc-5v-handshake": "VOOC", "svooc-5v-handshake": "VOOC",
               "svooc65-5v-handshake": "VOOC", "ufcs": "UFCS", "vivo": "VIVO",
               "qc2b": "QC2 Class B", "qc3b": "QC3 Class B"}


NO_QC3PLUS = "no QC3+ response"   # the skip reason of a QC3+ group the charger does not do (Reason::NoQc3Plus)
# A Light run's rows above 5 V: a level the source lists (Reason::Advertised) or one nothing lists (Reason::LightLevel). A PD
# offer listed without asking is named apart ("advertised"); every other level nobody asked is a skip.
ADVERTISED, NOT_ASKED = "advertised", "light run: not asked"
NOTED = (ADVERTISED, NOT_ASKED)
PORT_CUTS = "port cuts without load"   # Reason::PortCuts: the step lost VBUS to the port's own cut twice, so it is no verdict
FOLDED = "output folds back"   # Reason::Folded: a pass on the folded side of a voltage fold; a caution, neither pass nor fail
STEP_RESOLUTION, PROG_CHECK = "step resolution", "transition check"   # Reason::StepResolution / ProgCheck: more cautions on a pass
ONE_WIRE_GUARD = 5   # report_card.hpp kCableGuardOneWire: the run guard after the identity was dropped on a one-wire cable
DIPS = "output dips"   # Reason::Dips: a sweep whose output dipped at one point and climbed back; a caution on its pass
QC_FLOOR = "floor above QC3 min"   # Reason::QcFloor: a QC3 sweep moved up to the charger's floor (its raw_pdo lo); a caution on its pass
SCP_FLOOR = "floor above SCP min"   # Reason::ScpFloor: the SCP sweep's first point taken lay above the listed min (its raw_pdo lo)
MAX_REFUSED = "max current failed"   # Reason::MaxRefused: the row passed at 1 A after its maximum (detail * 50 mA) was refused or reset on
CAPPED = "capped below target"   # Reason::Capped on a pass: a QC3 sweep that stopped below its top (a fail keeps its capped words)
CAUTIONS = (FOLDED, DIPS, STEP_RESOLUTION, PROG_CHECK, QC_FLOOR, SCP_FLOOR, MAX_REFUSED, CAPPED)
WALK_STEP_MV = {"pps": 20, "qc3+": 20}   # charger_test::walk_step_mv: PPS and QC3+ in 20 mV, an AVS walk in 100 mV
# The VOOC family's units: one shared detection, so the summary reads them as one "VOOC" line and the family's levels in watts
# (oem_watts.LEVELS), never as three protocol versions. The card names its groups VOOC / SVOOC / SVOOC65 (report_card.GROUPS).
VOOC_FAMILY = ("vooc-5v-handshake", "svooc-5v-handshake", "svooc65-5v-handshake")
# The finished results' display order (result_layout display_rank, user 2026-12-10): USB PD, QC2, QC2B, QC3, QC3B, QC3+, UFCS, then the
# vendor modes FCP, SCP, AFC, Xiaomi, the VOOC family, VIVO. The plan runs the D+/D- vendor modes before PD; only the listing reorders.
DISPLAY_RANK = {"qc2": 1, "qc2b": 2, "qc3": 3, "qc3b": 4, "qc3+": 5, "ufcs": 6, "fcp": 7, "scp": 8, "afc": 9, "xiaomi": 10,
                **{p: 11 for p in VOOC_FAMILY}, "vivo": 12}
CARD_RANK = {"QC2": 1, "QC3": 3, "QC3+": 5, "UFCS": 6, "FCP": 7, "SCP": 8, "AFC": 9, "VOOC": 11, "SVOOC": 11, "SVOOC65": 11, "VIVO": 12}
VOOC_CARD_GROUPS = ("VOOC", "SVOOC", "SVOOC65")


def _v(mv):
    return f"{mv / 1000:g}"


def _group_key(s):
    # PPS/AVS rows are one sequence per APDO position; the Xiaomi unit (its chain row and the modes the chain unlocked, or an
    # older firmware's 6 A probe rows) is one group; others group by protocol.
    if step_label.is_hunt(s):
        return ("xiaomi", 0, True)
    pos = s["pos"] if s["protocol"] in ("pps", "spr-avs", "epr-avs") and s["pos"] else 0
    return (s["protocol"], pos, step_label.is_hunt(s))


DARK = "Charger went dark. Unplug it from the wall for 3 min"   # HandoverOutcome::Dark (report_card_json.cpp says the same)


def _run_level(r):
    """The level the run ran at: ct_start's "level", else the page's selection.run_level (run_selected bits 28..29)."""
    return r.get("level") or (r.get("selection") or {}).get("run_level") or "medium"


CLASS_A = "Class A only (no 20 V)"   # a QC Class B level a Class A charger does not offer (Reason::ClassAOnly)


def _never_offered(s):
    """A PD kind the source never offered or a Class A charger's QC Class B level (result_layout::never_offered): no skip on the device."""
    if s["result"] == "skip" and s["reason"] == CLASS_A:
        return True
    return (s["result"] == "skip" and s["reason"] == "not advertised" and not s["pos"] and not step_label.is_hunt(s)
            and s.get("group") == "pd")


def _class_a_ramp(rows):
    """A finished QC Class B row of a Class A charger (result_layout is_class_a_ramp): any 5 / 12 V passes are plain QC2 / QC3."""
    return (rows[0]["protocol"] in ("qc2b", "qc3b") and any(s["result"] == "skip" and s["reason"] == CLASS_A for s in rows)
            and all(s["result"] in ("pass", "skip") for s in rows))


def qc3_top_mv(steps):
    """QC3's measured maximum (result_layout.cpp qc3_top_mv): where the run's 20 V climb (QC3 Class B's 20 V row) ended.
    0 = a QC3 level did not pass, nothing climbed (the 12 V row's stop is the K2's, not the charger's), or the reading
    was lost below 12 V."""
    top = held = 0
    for s in steps:
        if s["protocol"] == "qc3b" and s["target_mv"] == 20000:
            if s["result"] == "pass" or (s["result"] == "skip" and s["reason"] == CLASS_A):
                top = s["measured_mv"]
        elif s["protocol"] == "qc3":
            if s["result"] == "pass":
                held = max(held, s["measured_mv"])
            elif not step_label.is_fc_sweep(s):
                return 0
    return max(top, held) if top >= 11400 else 0


def _caution(s):
    """True for a step the run marked a caution: a pass whose reason is a fold, a dip, a step walk off its quantum or a transition flag."""
    return s["result"] == "pass" and s["reason"] in CAUTIONS


def _caution_words(s):
    """What the caution says, as charger_test::caution_text does on the device ("steps 100mV, not 20mV", "overshoot, slow rise")."""
    if s["reason"] == STEP_RESOLUTION:
        mv = s["detail"]
        mv = (mv + 5) // 10 * 10 if mv >= 50 else mv
        return f"steps {mv}mV, not {WALK_STEP_MV.get(s['protocol'], 100)}mV" if mv else "steps ignored"
    if s["reason"] == DIPS:
        return "dips"   # charger_test detail_name
    if s["reason"] == MAX_REFUSED:
        return f"{step_label.milli(s['detail'] * 50)}A failed, 1A ok"
    if s["reason"] == QC_FLOOR:   # the sweep's range starts at the floor
        return f"floor {(s.get('raw_pdo', 0) & 0xFFFF) / 1000:.1f}V (QC3 allows 3.6V)"
    if s["reason"] == CAPPED:   # measured_mv = the level reached; QC3 allows 20 V (Class B) or 12 V, by the sweep's top
        return f"top {s.get('measured_mv', 0) / 1000:.1f}V (QC3 allows {20 if s.get('raw_pdo', 0) >> 16 > 12000 else 12}V)"
    if s["reason"] == SCP_FLOOR:
        return f"floor {(s.get('raw_pdo', 0) & 0xFFFF) / 1000:.1f}V, min {s.get('target_mv', 0) / 1000:.1f}V"   # target_mv = the listed min
    return s["detail_reason"] if s["detail_reason"] != "none" else s["reason"]


def _pd_row(s):
    """A PD row (fixed, PPS, AVS, EPR): its raw_pdo is a PDO. A legacy row's is a range word or 0."""
    return s["protocol"].startswith(("pd", "epr", "pps", "spr"))


def _retry(s):
    """'passed on retry N' for a PD row that took more than one attempt (the firmware counts the first attempt too), else ''."""
    n = s.get("attempts", 0) - 1
    pd_row = s["protocol"].startswith(("pd", "epr", "pps", "spr"))
    return f"passed on retry {n}" if s["result"] == "pass" and pd_row and n > 0 else ""


def _listed(s):
    """A PD offer a Light run listed without asking (result_layout::advertised): named apart, and no skip."""
    return s["result"] == "skip" and s["reason"] == ADVERTISED and _pd_row(s)


def _step_text(s, prev, amps=True, label=None):
    """One row of a group line: its step_label numbers ("5V 3A", "11→8V") and the verdict. `prev` = the plan row before it."""
    # A Xiaomi mode row carries its protocol word and watts ("Mi 55W"): the group has no heading of its own.
    if label is None:
        label = step_label.label(s, prev) if step_label.is_hunt(s) else _params(s, prev, amps)
    if _caution(s) and s["reason"] != FOLDED:
        return f"{label} ⚠ {_caution_words(s)}"
    if _caution(s):   # a fixed row measured the folded level; a sweep row has no single level of its own
        at = "" if s.get("sweep") else f" to {report_card.dv_text(s['measured_mv'])}"
        return f"{label} ⚠ folds{at}" if at else f"{label} ⚠ folds back"
    if s["result"] == "pass":
        return (f"{label} ✓ handshake ok" if s["detail_reason"] == "handshake ok" else
                f"{label} ✓ detected" if s["detail_reason"].startswith("detected") else
                f"{label} ✓ {_retry(s)}".rstrip())
    if s["result"] == "fail":
        why = s["detail_reason"] if s["detail_reason"] != "none" else s["reason"]
        at = f" at {s['measured_mv'] / 1000:.2f} V" if s["measured_mv"] else ""
        # An older firmware's refused 6 A row: its classifier names the cause (k2_remote.attach_hunt_evidence).
        hunt = f" [{s['hunt']['cause']}: {s['hunt']['explanation']}]" if "hunt" in s else ""
        return f"{label} ✗ {why}{at}{hunt}"
    if _listed(s):
        return f"{label} advertised"
    # An older firmware's 6 A row the source did not offer: its "not unlocked" skip says which link of the OEM chain was missing.
    # A Xiaomi mode skips for a reason worth naming (the cable limit, a light run).
    if s.get("detail_reason") == "set not taken":   # an SCP set the adapter's readback never showed: ran, proved nothing
        return f"{label} skipped: set not taken"
    return f"{label} skipped: {_not_unlocked(s)}" if s["reason"] == "not unlocked" else \
        f"{label} skipped: {s['reason']}" if s["reason"] == PORT_CUTS or (step_label.is_hunt(s) and s["reason"] != "none") \
        else f"{label} skipped"


def _xiaomi_line(rows, prev_of):
    """The Xiaomi unit in one line, as the grid shows it: the modes the auth chain unlocked with their verdicts ("- Xiaomi: Mi 55W ✓");
    none unlocked: "- Xiaomi: auth ✓"; the chain did not run or failed: "- Xiaomi: auth skipped (no answer)"."""
    chain = next((s for s in rows if not s.get("target_mv")), None)
    modes = ", ".join(_step_text(s, prev_of[id(s)]) for s in rows if s.get("target_mv"))
    if chain is None:   # an older firmware: its 6 A probe rows, no chain row
        return f"- Xiaomi: {modes}"
    code = chain.get("detail", 0)
    if modes:
        return f"- Xiaomi: {modes}"
    if step_label.mi_chain_done(code):
        return "- Xiaomi: auth ✓"
    return f"- Xiaomi: auth skipped ({step_label.mi_chain_text(code)})"


def _params(s, prev=None, amps=True):
    """A row's numbers: SCP / UFCS the level's volts and claimed watts ("10V 22.5W", oem_watts.chip), else step_label's.
    The SCP sweep names its range ("sweep 4.5-12V"), never its last point's watts."""
    if step_label.is_fc_sweep(s):
        return "sweep " + step_label.label(s).split(" ", 1)[1] if s.get("raw_pdo", 0) >> 16 else "sweep"
    return oem_watts.chip(s) or step_label.params(s, prev, amps=amps)


def _vooc_levels_line(sv):
    """The VOOC family's levels by their watts, each claimed / not reached / not tested by the Deep ceiling stage (sv: the
    k2_remote.charger_svooc_cap readout or a card's Deep block; None = every level not tested)."""
    return ("- VOOC levels: " + ", ".join(f"{lbl} {state}" for lbl, state in oem_watts.vooc_levels(sv))
            + " (claimed = the protocol's ask, no load)")


def _vooc_family_lines(rows, sv, skipped, not_adv):
    """The VOOC family's step rows as one "VOOC" line plus its levels line when it answered; a family that never answered
    folds into the skip / not-advertised lists as one word."""
    if not any(s["result"] == "pass" for s in rows):
        if all(s["result"] == "skip" for s in rows):
            why = _skip_why(rows[0])
            if why.startswith("no answer"):   # the engine's detail, not the bare reason (device words: report_card group_why)
                why = "no answer to either wake, unloaded"
            (not_adv if why == "not advertised" else skipped.setdefault(why, [])).append("VOOC")
            return []
        # no level: the K2 asks the family for no voltage (detection only), so the line never names "5V"
        return ["- VOOC: " + _step_text(next(s for s in rows if s["result"] != "skip"), None, label="").lstrip()]
    hit = next(s for s in rows if s["result"] == "pass")
    word = "handshake ok" if hit["detail_reason"] == "handshake ok" else "detected"
    return [f"- VOOC: ✓ {word}", _vooc_levels_line(sv)]


def _skip_why(s):
    """Why a skipped row did not run: the engine's words when the bare reason is "request failed" (a sibling skipped after
    its unit's first row failed carries that row's detail), else the reason."""
    if s["reason"] == "request failed" and s.get("detail_reason", "none") != "none":
        if (PROTO_NAMES.get(_group_key(s)[0]), s["detail_reason"]) in report_card.SILENT_SKIPS:
            return "no reply"   # the protocol never answered: not offered (the firmware card says the same)
        return s["detail_reason"]
    return s["reason"]


def _not_unlocked(s):
    return s["detail_reason"] if s["detail_reason"] != "none" else s["reason"]


def summarize(r):
    steps = r["steps"]
    ev = r.get("evidence", {})
    n = {k: sum(s["result"] == k for s in steps) for k in ("pass", "fail", "skip")}
    caution = sum(_caution(s) for s in steps)   # a voltage fold: neither a pass nor a failure (the device counts it with "capped")
    n["pass"] -= caution
    noted = sum(_listed(s) for s in steps)
    n["skip"] -= noted + sum(_never_offered(s) for s in steps)   # the device's Results header counts neither as a skip
    cable = ev.get("physical_cable", {})
    # PD rows only: a legacy sweep's raw_pdo is its range word (hi << 16 | lo mV), which reads as a fixed PDO of lo & 0x3FF x 10 mA
    # (the QC3 floor row 5.0-12 V read "source offers 9.04 A", OnePlus 120W 2026-12-15)
    offered_ma = max((step_label.pdo_ma(s.get("raw_pdo", 0)) for s in steps if _pd_row(s)), default=0)
    limits = f"{_v(cable.get('max_mv', 0))} V/{cable.get('max_ma', 0) / 1000:g} A"
    # pattern ra-on-the-cable-cc: the run dropped its identity on a one-wire cable (the view's run guard = report_card kCableGuardOneWire)
    one_wire = ((r.get("run_guard") or 0) & 0x7F) == ONE_WIRE_GUARD
    if cable.get("observed"):
        cable_txt = limits
    elif one_wire:
        cable_txt = "one-wire, not readable"
    elif cable.get("max_ma", 0) > 3000 and cable.get("max_mv", 0) <= 20000 and offered_ma > 3000:
        # The firmware assumed a 5 A cable because the source offers more than 3 A; the header names the real
        # highest offer (the steps' PDOs), never the assumed limit.
        cable_txt = f"not read; source offers {offered_ma / 1000:g} A"
    else:
        cable_txt = f"not read, default limit {limits}"
    # `cable_identity` = k2_remote.charger_cable() read after the run: the identity the START dialog's Ra mode presented.
    ident = r.get("cable_identity") or {}
    spoof = " · SPOOF off: one-wire cable" if one_wire else \
        f" · SPOOF: {ident.get('run_name') or ident['run']}" if ident.get("run") not in (None, "off") else \
        " · SPOOF ON" if ev.get("spoof_on") else ""
    ver = pd_version.from_evidence(ev)   # the offer's version, or the Revision answer when it is as high (see pd_version.py)
    ver_txt = pd_version.label(ver) + (f" ({pd_version.conflict_text(ver)})" if ver and ver[3] else "")
    out = [f"Run {r['run_id']} · " + (f"{ver_txt} · " if ver else "") + f"{ev.get('pdo_count', '?')} PDOs · cable {cable_txt}" + spoof,
           f"{n['pass']} pass" + (f", {caution} caution" if caution else "") + f", {n['fail']} fail, {n['skip']} skip"
           + (f", {noted} advertised, not asked (Light run)" if noted else "")
           + f" · {r['state']}"
           + (f" ({r['reason']})" if r.get("reason") not in (None, "none") else ""),
           "Scope: Light run, nothing asked above 5 V, no load" if _run_level(r) == "light" else
           "Scope: negotiation and measured voltage only, no load", ""]
    if (r.get("selection") or {}).get("dark"):
        out.insert(-1, DARK)

    prev_of = {id(s): steps[i - 1] if i else None for i, s in enumerate(steps)}
    groups, order = {}, []
    for s in steps:
        k = _group_key(s)
        if k not in groups:
            groups[k] = []
            order.append(k)
        groups[k].append(s)

    order.sort(key=lambda k: DISPLAY_RANK.get(k[0], 0))   # stable: plan order within a rank (the PD kinds, the APDOs)
    not_adv, skipped = [], {}
    vooc_keys = [k for k in order if k[0] in VOOC_FAMILY]
    for k in order:
        rows = groups[k]
        if k[0] in VOOC_FAMILY:   # the family's block stands where the plan first runs one of its units
            if k == vooc_keys[0]:
                out += _vooc_family_lines([s for fk in vooc_keys for s in groups[fk]], r.get("svooc"), skipped, not_adv)
            continue
        name = PROTO_NAMES.get(k[0], k[0])
        if k[2]:
            out.append(_xiaomi_line(rows, prev_of))
            continue
        if any(s["result"] == "skip" and s["reason"] == NO_QC3PLUS for s in rows):
            # The charger does not do QC3+ (no movement, or QC3-sized steps): one neutral line; the 5 V baseline that
            # passed is not partial support, so it is a parenthesis and no ✓ row. The totals above still count it.
            base = " (5V baseline ✓)" if rows[0]["result"] == "pass" else ""
            out.append(f"- {name}: no QC3+{base}")
            continue
        if _class_a_ramp(rows):
            out.append(f"- {step_label.protocol(rows[0])}: Class A")   # one neutral word, as the K2 grid; never partial chips
            continue
        top = qc3_top_mv(steps) if k[0] == "qc3" else 0
        if top:   # every level passed and the run climbed: the maximum in place of the levels; the sweep keeps its words
            more = [f"; {_params(s, prev_of[id(s)])} {_retry(s)}" for s in rows if _retry(s) and not step_label.is_fc_sweep(s)]
            more += [f", {_step_text(s, prev_of[id(s)])}" for s in rows if step_label.is_fc_sweep(s)]
            out.append(f"- {name}: max {(top + 50) // 100 / 10:g}V ✓" + "".join(more))
            continue
        if all(s["result"] == "skip" for s in rows):
            why = _skip_why(rows[0])
            if all(_listed(s) for s in rows):   # a Light run's listing, not a skip
                rng = step_label.pdo_range(rows[0]["raw_pdo"]) if k[1] else ""
                head = step_label.protocol(rows[0]) + (f" {rng}" if rng else "")
                out.append(f"- {head}: advertised, not asked")
                continue
            if why in NOTED:   # a Light run asked nothing above 5 V, an adapter-listed level (SCP, UFCS) included
                why = NOT_ASKED
            if why == "not advertised":
                not_adv.append(name)
            else:
                skipped.setdefault(why, []).append(name)
            continue
        # The heading is the step_label protocol word; a PPS / AVS offer adds its range and current, so its rows drop the amps.
        if k[0] == "qc3b" and rows[0]["target_mv"] > rows[-1]["target_mv"]:
            rows = sorted(rows, key=lambda s: s["target_mv"])   # the plan climbs 20 V first; the levels read low to high, as the K2 grid
        name = step_label.protocol(rows[0])
        rng = step_label.pdo_range(rows[0]["raw_pdo"]) if k[1] else ""
        if rng:
            name += f" {rng}"
        amps = not rng
        head = f"{name}: "
        text = (lambda s, prev=None, amps=True: _params(s, prev, amps))
        if all(s["result"] == "pass" for s in rows) and not any(s["continuous"] or _caution(s) for s in rows):
            lo, hi = min(s["measured_mv"] for s in rows), max(s["measured_mv"] for s in rows)
            retried = "".join(f"; {text(s, amps=amps)} {_retry(s)}" for s in rows if _retry(s))
            out.append(f"- {head}{', '.join(text(s, prev_of[id(s)], amps) for s in rows)}, all pass "
                       f"({lo / 1000:.2f}–{hi / 1000:.2f} V measured{retried})")
            continue
        out.append(f"- {head}" + ", ".join(_step_text(s, prev_of[id(s)], amps) for s in rows))
    out += _svooc_lines(r.get("svooc"))
    out += _spec_lines(r.get("spec"))
    for why, names in skipped.items():
        units = ', '.join(dict.fromkeys(names))
        if why == report_card.LINES_OPEN:   # one cause for the whole D+/D- family: a one-sided plug (flip) or a charge-only cable (data cable)
            out.append(f"- D+/D- open, flip the plug or use a data cable: {units} not run")
        else:
            out.append(f"- {units}: skipped, {why}")
    if not_adv:
        out.append(f"- Not advertised: {', '.join(dict.fromkeys(not_adv))}")
    cuts = ev.get("cut_retries", 0)
    if cuts:   # the source dropped VBUS for a moment at 5 V with no load; a step lost to a cut is asked again, up to 3 times (Reason::PortCuts)
        out.append(f"- Port cut at 5 V: {cuts} retr{'ies' if cuts != 1 else 'y'} of steps lost to a cut")
    return "\n".join(out)


def _spec_lines(sp):
    """The Deep run's PD spec section (pdspec_blob.decode_section): the tally and how the stage ended, then each failed or
    unverified check with its worst value, then the skips grouped by reason. Nothing when the run had no section."""
    if not sp:
        return []
    tl = sp["tally"]
    head = f"- PD spec: {tl['pass']} pass, {tl['fail']} fail, {tl['skip']} skip" + (f", {tl['unverified']} unverified" if tl["unverified"] else "")
    if tl["pending"]:
        head += f", {tl['pending']} not judged"
    if sp["end"] != "done":
        head += f" · {sp['end']}" + (f" ({sp['why']})" if sp.get("why") else "")
    out = [head]
    import pdspec_blob
    hidden = pdspec_blob.split_keys(sp.get("split") or {})   # the merged blocks the K2 grid gave to the range lines (layout B)
    for c in sp["cells"]:
        if c["key"] not in hidden:
            out += _spec_cell_lines(c, "  ")
    for g in sp.get("ranges", []):   # each PPS / AVS range's own word, then its failed or unverified checks
        out.append(f"  - {g['kind'].upper()} range, PDO #{g['pos']}: {g['word']}")
        for c in g["cells"]:
            out += _spec_cell_lines(c, "    ")
    skips = {}
    for c in sp["cells"]:
        if c["verdict"] == "skip":
            skips.setdefault(c["skip"], []).append(c["label"])
    out += [f"  - skipped, {why}: {', '.join(names)}" for why, names in skips.items()]
    if sp.get("unconfirmed"):
        out.append("  - WARNING: the end-of-run return to 5 V was not confirmed: unplug the charger")
    return out


def _spec_cell_lines(c, indent):
    """One failed or unverified check with its worst value (and the limit and count when the device kept them); nothing otherwise."""
    kept = f" (limit {c['limit_text']}, {c['count']} measured)" if c.get("limit_text") else ""   # the detail form, when the device kept it
    import pdspec_blob
    # a finding in words (the PDO order, the caps power rules): the rule broken and where; a note from a source before PD R3.2
    if c["key"] == "pdo_order" or c["key"] in pdspec_blob.load_tables()["caps_keys"]:
        at = f" at {c['at_text']}" if c.get("at_text") else ""
        if c["verdict"] == "fail":
            return [f"{indent}- {c['label']}: FAIL, {c['value_text']}{at}"]
        if c["verdict"] == "unverified":
            return [f"{indent}- {c['label']}: note, {c['value_text']}{at} ({pdspec_blob.note_text(c['key'], c.get('value'), pdspec_blob.cell_lo(c))})"]
        return []
    if c["verdict"] == "fail":
        return [f"{indent}- {c['label']}: FAIL, worst {c['value_text']}, {c['fails']} over{kept}"] + _spec_row_lines(c)
    if c["verdict"] == "unverified":
        return [f"{indent}- {c['label']}: unverified (a K2 figure, no spec limit), worst {c['value_text']}{kept}"]
    return []


def _spec_row_lines(c):
    """The failing transitions of a failed check (the K2's per-transition list, pdspec_blob.decode_rows), one line each: the transition
    in volts, the value and how far past the limit. Nothing for a check the device kept no rows for."""
    import pdspec_blob
    out = []
    for r in c.get("rows", []):
        if not r["fail"]:
            continue
        over = f", {r['failing_steps']} steps over" if "failing_steps" in r else (f", {r['margin'] / 1000:+.3f} V past" if c["unit"] == "mv" and r["margin"] is not None
                                                                                    else f", {r['margin']:+g} past" if r["margin"] is not None else "")
        out.append(f"      {pdspec_blob.row_name(r)}: {r['value_text']}{over}")
    return out


def _svooc_lines(sv):
    """ct_start's VOOC-family readout (k2_remote.charger_svooc_cap): the ident the detection heard (every level), and the
    ceiling stage's words when it ran (Medium, Deep; with the OPPO test's cable and challenge count, "- OPPO test: ..." instead). Nothing for a run without either, or firmware without the readout."""
    if not sv:
        return []
    out = [f"- VOOC family ident 0x{sv['ident']:02X}"] if sv.get("ident") else []
    oppo = sv.get("oppo")   # the OPPO test: shown when the family spoke (an ident, a challenge, or the stage ran)
    if oppo and oppo.get("cable") and (sv.get("ident") or oppo.get("auth") or sv.get("end") not in (None, "not run")):
        out.append(f"- OPPO test: {oppo['text']} (protocol read, no load)")
    elif sv.get("end") not in (None, "not run"):
        out.append(f"- SVOOC ceiling: {sv['text']} (protocol read, no load)")
    return out


HANDSHAKE_MV = 5500   # a group whose highest passing voltage is 5 V got a handshake, not a charge level


def _group_text(e):
    """One group of a card: the ceiling that passed, then the first failing target and its cause."""
    mx, fail = e.get("max_mv", 0), e.get("fail_mv", 0)
    ok = (f"5 V only" if 0 < mx <= HANDSHAKE_MV else f"✓ up to {_v(mx)} V" if mx else "✓" if e["verdict"] == "pass" else "")
    if e["verdict"] == "pass" and e.get("why") in ("detected", "handshake ok"):
        return "✓ " + e["why"]
    if e["verdict"] == "pass":
        if ok.startswith("✓ up to") and e.get("max_ma"):
            ok += f", {_v(e['max_ma'])} A"
        return f"✓ {ok}" if ok == "5 V only" else ok
    why = e.get("why") or e.get("reason", "")
    bad = f"✗ {_v(fail)} V" + (f" ({why})" if why else "") if fail else f"✗ {why}".rstrip()
    return f"{ok}, {bad}" if ok else bad


# A card's cable kind: a built-in cable's id (k2::emrec::builtin_info labels), 0 = a saved clone, 0xFF = a real cable.
# The dialog lists ids 1, 2, 4 and 8..11; id 0 (generic 20 V 5 A) is remote-only. Id 3 (the retired "OnePlus 100W (mag)")
# is the same identity as 4, so an older card with kind 3 reads as OnePlus 100W.
CARD_BUILTIN_LABELS = {1: "EPR 50V 5A", 2: "Xiaomi 6A", 3: "OnePlus 100W", 4: "OnePlus 100W",
                       8: "Lenovo 135W", 9: "Lenovo 140W", 10: "Lenovo 150W", 11: "Lenovo 170W"}


def _card_spoof(cable):
    """The header suffix of a card whose run presented a spoofed e-marker (the card keeps kind and VID:PID, not the name)."""
    if not cable:
        return ""
    own = " · self-powered" if cable.get("self_powered") else ""   # the charger under test powered the K2 for the whole run
    if cable.get("guard") == "one-wire":   # the run dropped its identity on a one-wire cable (pattern ra-on-the-cable-cc)
        return " · SPOOF off: one-wire cable" + own
    if not cable.get("spoofed"):
        return own
    if cable.get("kind") in CARD_BUILTIN_LABELS:
        return f" · SPOOF: {CARD_BUILTIN_LABELS[cable['kind']]}" + own
    return f" · SPOOF: clone {cable['vid']:04X}:{cable['pid']:04X}" + own


def summarize_card(c):
    """One report card in the run-summary format: a header, a verdict line, then one line per group."""
    g = c["groups"]
    n = {k: sum(e["verdict"] == k for e in g.values()) for k in ("pass", "fail", "skip")}
    light = c.get("level") == "light"   # a Light run measured 5 V only: PD is "✓ advertised", a legacy group "detected"
    out = [f"Card {c['no']} · {report_card.title(c)} · {c['pdos']} PDOs · {c['runs']} runs · "
           f"{c.get('brand', '')} {c['vid']:04X}:{c['pid']:04X}".strip()
           + (f" · {c['pdp_w']} W" if c.get("pdp_w") else "") + f" · fw {c.get('fw') or c.get('fw_hash')}" + _card_spoof(c.get("cable")),
           f"{n['pass']} {'detected' if light else 'pass'}, {n['fail']} fail, {n['skip']} skip of {len(g)} groups · {c['state']}"
           + (f" ({c['reason']})" if c["reason"] else ""),
           f"Identity {c['fp']} · boot {c['boots']} · uptime {c['uptime_s']} s"
           + (f" · same result x{c['times']}, last boot {c['last_boots']} uptime {c['last_uptime_s']} s" if c.get("times", 1) > 1 else "")
           + (f" · source rebalanced x{c['rebalanced']}" if c.get("rebalanced") else "")   # v8 card field (report_card_json.cpp puts the same suffix here)
           + (f" · {c['level'].capitalize()} run" if c.get("level") else "")]   # the run's level, Light / Deep only (Medium has no key)
    if c["handover"] == "dark":
        out.append(DARK)
    elif c["handover"] != "not tried":
        out.append(f"Handover: {c['handover']} after {c['handover_ms'] / 1000:g} s")
    out.append("")
    ranges = []   # the PD ranges stand under the PD line (the display order: USB PD first)
    for r in c["ranges"]:
        rng = f"- {step_label.range_protocol(r['alg'])} {step_label.range_text(r['lo_mv'], r['hi_mv'], r.get('max_ma', 0))}: "
        spread = _spread_text(r)   # v9 card: the setpoint error per passed level, e.g. ", err +10 / +20 / +8 / -12 mV"
        # v10 card: the deep-sweep summary of the APDO, same words as the results page ("sweep peak 21.0 V at 21.0 V, ...").
        note = report_card.fold_text(r.get("sweep")) if not r["fail_mv"] else ""   # a fold on a range that failed nothing: a caution
        sweep = f", sweep {report_card.sweep_text(r['sweep'], with_fold=not note)}" if r.get("sweep") else ""
        if note:
            ranges.append(rng + f"⚠ {note}" + spread + sweep)
        elif r["fail_mv"]:
            ranges.append(rng + f"✗ at {_v(r['fail_mv'])} V" + (f", reached {_v(r['max_mv'])} V" if r["max_mv"] else "") + spread + sweep)
        elif r["max_mv"] >= r["hi_mv"]:
            ranges.append(rng + "✓ whole range" + spread + sweep)
        else:
            ranges.append(rng + (f"reached {_v(r['max_mv'])} V" if r["max_mv"] else "✓ advertised" if light else "no step measured")
                       + spread + sweep)
    skipped = {}
    fam = [n for n in VOOC_CARD_GROUPS if n in g]
    for name, e in sorted(g.items(), key=lambda it: CARD_RANK.get(it[0], 0)):   # the display order, as summarize()
        if name in VOOC_CARD_GROUPS:   # one line for the family (one shared detection), then its levels in watts
            if name != fam[0]:
                continue
            hit = next((g[n] for n in fam if g[n]["verdict"] == "pass"), None)
            if hit:
                out.append("- VOOC: " + ("detected" if light else _group_text(dict(hit, max_mv=0))))   # no level asked: never "5 V only"
                out.append(_vooc_levels_line((c.get("deep") or {}).get("svooc")))
                continue
            e = dict(next((g[n] for n in fam if g[n]["verdict"] == "fail"), e), fail_mv=0)   # no level asked: never "✗ 5 V"
            name = "VOOC"
        if light and e["verdict"] == "pass":
            out.append(f"- {name}: " + ("✓ advertised" if name == "PD" else "detected"))   # PD is listed by the source (green); a legacy group only answered
        elif e["verdict"] in ("pass", "fail"):
            out.append(f"- {name}: " + _group_text(e))
        elif e.get("reason") == NO_QC3PLUS:
            out.append(f"- {name}: no QC3+")   # not folded into the "skipped" list; same words as the firmware's card text
        else:
            no_answer = e.get("why", "").startswith(("no answer", "no reply"))   # a silent unit: the engine's words, not "request failed"
            skipped.setdefault(e["why"] if no_answer else e.get("reason", ""), []).append(name)
        if name == "PD":
            out += ranges
    if "PD" not in g:
        out += ranges
    out += _scp_sweep_card_lines((c.get("deep") or {}).get("graphs"))
    out += _xiaomi_card_lines((c.get("deep") or {}).get("xiaomi"))
    for why, names in skipped.items():   # the folded units last, as the Results grid's "Skipped" row
        out.append(f"- {', '.join(names)}: skipped" + (f", {why}" if why else ""))
    return "\n".join(out)


def _scp_sweep_card_lines(graphs):
    """The SCP deep sweep (format 17 block): its setpoints and how many the adapter held at its floor ("set not taken", never a fail)."""
    g = next((g for g in graphs or [] if g.get("alg") == "Scp"), None)
    if not g:
        return []
    hi = g["lo_mv"] + (g["n"] - 1) * g["step_mv"]
    return [f"- SCP sweep {_v(g['lo_mv'])}-{_v(hi)} V" + (f", {g['untaken']} set not taken" if g.get("untaken") else "")]


def _xiaomi_card_lines(x):
    """The card's Xiaomi section (format 12 block): the chain outcome, then one line per mode it unlocked, named by its watts with the
    offer before and after the chain and its verdict ("  - Mi 55W: PPS 5-11V 3A → PPS 5-11V 5A ✓")."""
    if not x:
        return []
    if not x["done"]:
        return [f"- Xiaomi: {x['chain_text']}" if x["chain"] == 1 else f"- Xiaomi auth: {x['chain_text']}"]
    if not x["modes"]:
        return ["- Xiaomi auth: done, no new modes"]
    out = [f"- Xiaomi: auth {x['chain_text']}"]
    for m in x["modes"]:
        v = ("✓" if m["verdict"] == "pass" else f"✗ {m['reason']}" if m["verdict"] == "fail" else
             f"skipped: {m['reason']}" if m["verdict"] == "skip" and m["reason"] != "none" else m["verdict"])
        out.append(f"  - {m['label']}: {m['before']} → {m['after']} {v}")
    return out


def _spread_text(r):
    """The v9 spread block of a card range as ', err +10 / +20 / +8 / -12 mV' (ranges[i].err_mv in report_card.py /
    k2proto.js; absent on older cards and when no level was measured)."""
    errs = r.get("err_mv")
    if not errs:
        return ""
    return ", err " + " / ".join(f"{e:+d}" for e in errs) + " mV"


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    print(summarize(json.load(open(sys.argv[1]))))
