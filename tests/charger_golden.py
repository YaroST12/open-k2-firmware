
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
                            "deep": bool(c.get("deep")), "prov": {str(k): v.hex() for k, v in (c.get("prov") or {}).items()}}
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
    bare = t.K2({5: {"payload": t.payload_no(5, 0x55)}})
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
    slugs = [[c, ce.slug_of(c)] for c in ({"name": "Desk 65W", "no": 3}, {"vid": 0x2717, "brand": "Xiaomi", "pdp_w": 140, "no": 4}, {"no": 4}, cases[0]["entry"]["card"])]
    return {"about": "tools/charger_export.py (k2/charger-site) outputs, frozen for tools/web/chargerfile.js", "wire": wire, "export": cases, "merge": seq, "slugs": slugs}


if __name__ == "__main__":
    with open(FIXTURE, "w") as f:
        json.dump(golden(), f, sort_keys=True, separators=(",", ":"))
    print("wrote", os.path.relpath(FIXTURE))
