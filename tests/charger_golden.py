
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""tools/charger_export.py's export and merge outputs on the fake K2 of tests/test_charger_export.py: the pin of tools/web/chargerfile.js
(tests/test_chargerfile.mjs deep-equals them; tests/test_charger_export.py fails when the Python tool drifts from the fixture).
Rewrite the fixture after a deliberate change: python3 tests/charger_golden.py"""
import json
import os
import struct
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
FIXTURE = os.path.join(HERE, "fixtures", "charger_export_golden.json")
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "..", "tools"))
import charger_export as ce  # noqa: E402
import pdspec_blob  # noqa: E402


def golden():
    import test_charger_export as t
    import test_pd_spec as tps
    return _golden(t, tps)


def _golden(t, tps):
    V3 = bytes.fromhex(tps.build_and_run(tps.DUMP_CPP, "dump").split()[0])   # a real v3 blob from the host build
    SPEC_FP = V3[:-pdspec_blob.FP_BYTES] + struct.pack("<I", t.FP3)          # ... with this list's fingerprint tail
    assert pdspec_blob.decode_blob(SPEC_FP)["fp"] == t.FP3
    def cards_wire(link):
        out = {}
        for no, c in link.cards.items():
            out[str(no)] = {"payload": c["payload"].hex(), "tag": (c.get("tag") or b"").hex(), "steps": (c.get("steps") or b"").hex(),
                            "deep": bool(c.get("deep")), "prov": {str(k): v.hex() for k, v in (c.get("prov") or {}).items()},
                            "ident": (c.get("ident") or b"").hex()}
        return out
    cases = []
    def ex(name, link, no, mode):
        try:
            e, note = ce.export(link, no, mode, t.DAY)
            cases.append({"name": name, "spec": link.spec.hex(), "cards": sorted(link.cards), "no": no, "pdspec": mode, "entry": e, "note": note})
        except Exception as x:
            cases.append({"name": name, "no": no, "pdspec": mode, "error": str(x)})
    ex("yes", t.k2(), 3, "yes")
    ex("no", t.k2(), 3, "no")
    ex("auto other", t.k2(), 3, "auto")
    ex("auto none", t.k2(spec=b""), 3, "auto")
    ex("auto own", t.k2(spec=SPEC_FP), 3, "auto")
    ex("auto sibling", t.k2(spec=SPEC_FP), 9, "auto")
    ex("sibling card", t.k2(), 9, "no")
    ex("other charger", t.k2(), 11, "no")
    ex("epr list", t.k2(), 13, "no")   # a deep run that entered EPR: the whole EPR list, 9 words
    ex("listed epr list", t.k2(), 15, "no")
    ex("no pd", t.k2(), 17, "no")   # a charger with no USB PD (pdos 0, no list): refused by publish_errors   # a Light run that heard it in SPR mode: the same, "listed": true
    bare = t.K2({5: {"payload": t.payload_no(5, 0x55, 0)}})   # a Medium run: refused by level_errors
    e5, n5 = ce.export(bare, 5, "no", t.DAY)
    cases.append({"name": "bare", "bare": True, "no": 5, "pdspec": "no", "entry": e5, "note": n5})
    # merge sequences on the yes/no entries
    seq = []
    with tempfile.TemporaryDirectory() as td:
        p = os.path.join(td, "x", "charger.json")
        def put(no, mode="no", spec=t.SPEC, force=False):
            e, _ = ce.export(t.k2(spec=spec), no, mode, t.DAY)
            try:
                d, note = ce.merge(e, p, force)
            except ce.Refused as r:
                seq.append({"no": no, "pdspec": mode, "spec": spec.hex(), "force": force, "refused": True}); return
            ce.write(d, "x", td)
            seq.append({"no": no, "pdspec": mode, "spec": spec.hex(), "force": force, "note": note, "lists": [{"no": e["card"]["no"], "pdspec_fp": (e["pdspec"] or {}).get("fp", None) if e["pdspec"] else None, "has_pdspec": bool(e["pdspec"])} for e in json.load(open(p))["lists"]], "format": json.load(open(p))["format"]})
        put(3); put(9); put(3); put(11); put(11, force=True); put(3, force=True)
        put(3, "auto", SPEC_FP); put(3, "auto", b""); put(3, "no")
    wire = {"cards": cards_wire(t.k2()), "bare": cards_wire(bare), "spec": t.SPEC.hex(), "spec_fp": SPEC_FP.hex(), "day": t.DAY.isoformat()}
    # the user's facts (chargerfile.js applyMeta / metaErrors / baseOf): the same outputs and messages
    e0 = cases[0]["entry"]
    f0 = {"format": 2, "lists": [e0]}
    fp0 = ce.fp_hex(e0["card"]["fp"])
    real = {"brand": "Baseus", "model": "EnerFill FH22 2C1A 140W", "model_no": "E01255", "ports": "2C1A", "photo": "label.png"}
    lm0 = {"port": "C1", "other_ports": True, "other_ports_what": "A1 phone", "cable_used": "Anker 240W", "notes": "two\nlines"}
    meta = []
    def mc(name, f, m, lm, whole, fps):
        out = ce.apply_meta(f, m, lm, whole, fps)
        meta.append({"name": name, "file": f, "meta": m, "list_meta": lm, "whole": whole, "fps": fps, "out": out,
                     "errors": ce.meta_errors(out), "base": ce.base_of(out)})
        return out
    a = mc("flags on a bare file", f0, real, lm0, False, [fp0])
    b = mc("flags replace their own field", a, {"model": "FH22", "link": "https://example.com/fh22?x=1"}, {"other_ports": False}, False, None)
    mc("the form replaces, the photo stays", b, {"brand": "Baseus", "model": "FH22 140W"}, {"port": "A1", "other_ports": False}, True, None)
    mc("other fingerprints untouched", f0, None, {"port": "C2"}, False, ["0BADF00D"])
    bad = {"format": 2, "meta": {"brand": "x" * 41, "model": "M\x07", "link": "https://user:pw@example.com", "photo": "../x.png", "ports": "2A1C", "extra": 1},
           "lists": [dict(e0, meta={"port": "C1\nA1", "other_ports": "yes", "other_ports_what": "", "notes": "a\tb", "cable_used": 5, "x": 1})]}
    meta.append({"name": "hostile", "file": bad, "errors": ce.meta_errors(bad)})
    nobrand = {"format": 2, "meta": {"model": "M"}, "lists": [dict(e0, meta={"other_ports": False, "other_ports_what": "A1"})]}
    meta.append({"name": "no brand", "file": nobrand, "errors": ce.meta_errors(nobrand), "submit": ce.submit_errors(nobrand)})
    for v in ("3", "16", "17", "2C1A", "1A", "4C", "9C9A", "2A1C", "0", "2c1a", "C", "", 3):   # the ports on the charger
        pf = {"format": 2, "meta": {"brand": "B", "model": "M", "ports": v}, "lists": [e0]}
        meta.append({"name": f"ports {v!r}", "file": pf, "errors": ce.meta_errors(pf), "submit": ce.submit_errors(pf)})
    two = {"format": 2, "lists": [dict(e0, meta={"port": "C1"}), dict(cases[6]["entry"], meta={"port": "C1"}),
                                  dict(cases[7]["entry"], meta={"port": "C2"})]}
    keys = []   # the list key (Q1 b): PDOs + identity + setup; no setup on either side matches by PDOs + identity
    for ma, mb in ((None, None), (None, {"port": "C1"}), ({"port": "C1"}, {"port": "C1"}), ({"port": "C1"}, {"port": "C2"}),
                   ({"port": "C1", "variant": {"version": "V2"}}, {"port": "C1"}), ({"port": "C1", "variant": {"version": "V2", "link": "https://a.b"}},
                    {"port": "C1", "variant": {"link": "https://a.b", "version": "V2"}}), ({"notes": "x"}, {"notes": "y"})):
        a2, b2 = dict(e0), dict(e0)
        if ma is not None:
            a2["meta"] = ma
        if mb is not None:
            b2["meta"] = mb
        keys.append({"a": a2, "b": b2, "same": ce.same_entry(a2, b2)})
    clash = []
    for fps in ([], [fp0], [ce.fp_hex(cases[7]["entry"]["card"]["fp"])]):
        clash.append({"file": two, "fps": fps, "errors": ce.setup_clashes(two, set(fps))})
    for v in ({"version": "V2"}, {"version": "V2", "model_no": "E2", "link": "https://a.example/x"}, {}, "V2", {"version": ""},
              {"link": "http://a.b"}, {"photo": "label.png"}, {"version": "x" * 61}):
        vf = {"format": 2, "meta": {"brand": "B", "model": "M", "ports": "1C"}, "lists": [dict(e0, meta={"port": "C1", "variant": v})]}
        meta.append({"name": f"variant {v!r}"[:60], "file": vf, "errors": ce.meta_errors(vf)})
    meta.append({"name": "no meta: nothing to submit", "file": f0, "errors": ce.meta_errors(f0), "submit": ce.submit_errors(f0)})
    with tempfile.TemporaryDirectory() as td:   # a refresh keeps the charger's and the list's facts
        p = os.path.join(td, "x", "charger.json")
        ce.write(a, "x", td)
        e, _ = ce.export(t.k2(spec=t.SPEC), 3, "no", t.DAY)
        kept, _ = ce.merge(e, p)
        meta.append({"name": "refresh keeps the facts", "old": a, "entry": e, "out": kept})
    slugs = [[c, ce.slug_of(c)] for c in ({"name": "Desk 65W", "no": 3}, {"vid": 0x2717, "brand": "Xiaomi", "pdp_w": 140, "no": 4}, {"no": 4}, cases[0]["entry"]["card"])]
    # the charger's identity (CARDS op 9): records decoded, and the validator's verdict on good and hostile objects
    import report_card
    recs = [t.IDENT_ACK, t.IDENT_NAK, bytes([1, 1, 1, 0]) + struct.pack("<I", 0x18000000 | 0x05AC) + bytes(20),
            bytes([1, 9, 0, 0]) + bytes(24), bytes([1, 12, 0, 0]) + bytes(24), bytes([1, 1, 6, 0]) + bytes(range(24)),
            bytes([2, 1, 0, 0]) + bytes(24), bytes([1, 13, 0, 0]) + bytes(24), bytes([1, 2, 1, 0]) + bytes(24), bytes([1, 0, 0, 0]) + bytes(24)]
    ident = [{"hex": r.hex(), "decoded": report_card.decode_ident(r)} for r in recs]
    good = report_card.decode_ident(t.IDENT_ACK)
    objs = [good, report_card.decode_ident(t.IDENT_NAK), None, "x", dict(good, vid=1), dict(good, extra=1), dict(good, outcome="none"),
            dict(good, outcome="nak"), dict(good, vdos=[1] * 7), dict(good, vdos=[-1]), dict(good, certified=1), {"outcome": "ack"}]
    checks = [{"in": o, "errors": report_card.ident_errors(o, "identity")} for o in objs]
    # list sidecars (CARDS op 6) as k2_remote reads them: up to 11 words (a whole EPR list), more is refused
    import k2_remote as kr
    tag_raw = [t.tag(7, 65), t.tag_words(9, 140, t.BASEUS_EPR, t.FP13), t.tag_words(9, 140, t.BASEUS_EPR + (0, 0), t.FP13),
               t.tag_words(9, 140, t.BASEUS_EPR + (0, 0, 0), t.FP13), t.tag_words(9, 140, t.BASEUS_EPR, t.FP13)[:-1],
               t.tag_words(9, 140, t.BASEUS_EPR, t.FP13, cls=0, flags=1), t.tag(7, 65)[:3] + b"\x01" + t.tag(7, 65)[4:]]   # listed only; the flag on an SPR list means nothing
    tags = [{"hex": r.hex(), "decoded": kr._card_tag(t.K2({1: {"payload": t.PAYLOAD, "tag": r}}), 1)} for r in tag_raw]
    # Deep runs only (user 2026-12-08): every exported list, and the level spellings and gaps
    levels = [{"name": c["name"], "file": {"format": 2, "lists": [c["entry"]]}} for c in cases if "entry" in c]
    for lvl in ("Deep", "Light", "old", None, ""):
        card = {k: v for k, v in e0["card"].items() if k != "level"}
        card["fp"] = "0BADF00D"   # another list: the file stays valid but for the level
        if lvl is not None:
            card["level"] = lvl
        levels.append({"name": f"level {lvl!r}", "file": {"format": 2, "lists": [e0, dict(e0, card=card)]}})
    for pdos in (0, None):   # no USB PD (user 2026-12-08: PD chargers only for now), on a Deep and on a Light run
        for lvl in ("deep", "light"):
            card = {k: v for k, v in e0["card"].items() if k != "pdos"}
            card.update(fp="0BADF00D", level=lvl)
            if pdos is not None:
                card["pdos"] = pdos
            levels.append({"name": f"pdos {pdos!r} {lvl}", "file": {"format": 2, "lists": [e0, dict(e0, card=card)]}})
    for x in levels:
        x["errors"] = ce.publish_errors(x["file"])
    # imported lists (user 2026-12-08, tools/charger_import.py): the provenance's shape, and every submission path refuses one
    import charger_rules as cr
    ok = {"from": "K2 backup 2026-11-18 + run logs", "fw": "1.0.2-128-14b7b3c7", "date": "2026-11-16", "note": "rebuilt from logs"}
    shapes = [ok, None, "x", [], {}, dict(ok, extra=1), dict(ok, date="2026-13-01"), dict(ok, date=5), dict(ok, note=""), dict(ok, note="a\nb"),
              dict(ok, fw="x" * 41), dict(ok, **{"from": " "}), {k: v for k, v in ok.items() if k != "note"}]
    imp_file = {"format": 2, "lists": [e0, dict(e0, card=dict(e0["card"], fp="0BADF00D"), imported=ok)]}
    imported = {"shapes": [{"in": o, "errors": cr.imported_shape(o, "lists[1].imported")} for o in shapes],
                "file": imp_file, "hand_only": cr.imported_errors(imp_file), "message": cr.HAND_ONLY}
    return {"about": "tools/charger_export.py (k2/charger-site) outputs, frozen for tools/web/chargerfile.js", "wire": wire, "export": cases, "merge": seq, "slugs": slugs, "meta": meta,
            "ident": ident, "ident_checks": checks, "clash": clash, "keys": keys, "tags": tags, "publish": levels, "imported": imported}


if __name__ == "__main__":
    with open(FIXTURE, "w") as f:
        json.dump(golden(), f, sort_keys=True, separators=(",", ":"))
    print("wrote", os.path.relpath(FIXTURE))
