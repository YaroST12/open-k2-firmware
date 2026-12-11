#!/usr/bin/env python3
"""Capture PPS slams / steps with the transcap ring and print the samples around PS_RDY.
usage: tools/slamcap.py OUTDIR POS seq_mv... (first value is the setup level, each later one is a captured move)"""
import json, sys, time
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO / "tools"))
import k2_remote as kr  # noqa: E402
import transcap as tc   # noqa: E402

if len(sys.argv) < 4:
    sys.exit(__doc__)
out = Path(sys.argv[1]); out.mkdir(parents=True, exist_ok=True)
pos = int(sys.argv[2])
seq = [int(x) for x in sys.argv[3:]]
TAG = out.name

def req(link, mv):
    flags = 1
    link.call(kr.CMD_PD_REQUEST, bytes([pos, flags]) + mv.to_bytes(2, "little") + (0).to_bytes(2, "little"))

def tcall(link, op):
    return link.call(kr.CMD_TRANS_CAP, bytes([op])).payload

def analyze(cap, from_mv, to_mv):
    acc = [m for m in cap.markers if m[1] == 3]
    rdy = [m for m in cap.markers if m[1] == 4]
    reqm = [m for m in cap.markers if m[1] == 2]
    if not acc:
        return {"error": "no accept", "markers": cap.markers}
    a = acc[-1][0]
    r = next((m[0] for m in rdy if (m[0] - a) & 0xFFFFFFFF < 0x80000000), None)
    s = [(((t - a + 0x80000000) & 0xFFFFFFFF) - 0x80000000, v) for (t, v, _, _) in cap.samples]
    lo, hi = to_mv * 95 // 100, to_mv * 105 // 100
    band = None
    for i, (t, v) in enumerate(s):
        if t < 0:
            continue
        if lo <= v <= hi:
            if band is None:
                band = t
        else:
            band = None
    tail = [v for (t, v) in s if t >= s[-1][0] - 50000 and t >= 0]
    res = {"from": from_mv, "to": to_mv, "req_us": (reqm[-1][0] - a) if reqm else None, "psrdy_us": None if r is None else r - a,
           "band_us": band, "final": sum(tail) // len(tail) if tail else None, "spread_tail": (max(tail) - min(tail)) if tail else None,
           "n": len(s), "first_us": s[0][0], "last_us": s[-1][0], "markers": [(m[0] - a, tc.MARKS.get(m[1], m[1]), m[3]) for m in cap.markers]}
    if r is not None:
        rr = r - a
        idx = next((i for i, (t, v) in enumerate(s) if t >= rr), None)
        res["vbus_first_at_or_after_psrdy"] = None if idx is None else s[idx]
        res["around"] = s[max(0, (idx or len(s)) - 8):(idx or len(s)) + 8]
    gaps = [(s[i][0] - s[i - 1][0], s[i - 1][0]) for i in range(1, len(s))]
    res["maxgap"] = max(gaps) if gaps else None
    return res

transport = kr.open_transport(None)
link = kr.RemoteLink(transport, 3.0)
results = []
try:
    req(link, seq[0])
    time.sleep(1.5)
    prev = seq[0]
    for mv in seq[1:]:
        p = tcall(link, kr.TC_ARM)
        if p[0] != 0:
            raise SystemExit(f"arm failed {p[0]}")
        time.sleep(0.05)
        req(link, mv)
        time.sleep(0.25)
        tcall(link, kr.TC_TRIGGER)
        time.sleep(0.7)
        st = kr.transcap_status(link)
        data = kr.transcap_read(link)
        cap = tc.decode_stream(data)
        (out / f"cap-{len(results):02d}-{prev}-{mv}.json").write_text(json.dumps({"samples": cap.samples, "markers": cap.markers}))
        r = analyze(cap, prev, mv)
        r["status_state"] = st.get("state")
        results.append(r)
        print(json.dumps({k: v for k, v in r.items() if k not in ("around", "markers")}))
        print("  markers", r.get("markers"))
        print("  around", r.get("around"))
        tcall(link, kr.TC_DISARM)
        prev = mv
        time.sleep(1.2)
finally:
    try:
        tcall(link, kr.TC_DISARM)
    except Exception:
        pass
    transport.close()
(out / "results.json").write_text(json.dumps(results, indent=1))
