#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Zero-wait placement workload: timed phases on a connected K2 with paint, loop and LCD readouts (docs/agents/HANDOFF.md).

    python3 tools/zw_workload.py --out RUN/work [--phases idle,pages,ct,ctm,pdspec] [--charger NAME]

Phases: idle (Home), pages (--rounds rounds of 11 pages), ct / ctm (light / medium charger test), pdspec (PD Spec caps),
pdfull (the full PD Spec, --families all --cable off). Writes phases.json (host wall times, for tools/zw_plan.py --phases)
and result.json. A K2 command that fails stops the run.
"""
import json, subprocess, sys, time, argparse, pathlib
W = pathlib.Path(__file__).resolve().parents[1]
def k2(*args, timeout=60):
    r = _k2(*args, timeout=timeout)
    return r.get(args[1], r) if len(args) > 1 and args[0] == "debug" and isinstance(r, dict) else r
def _k2(*args, timeout=60):
    r = subprocess.run([sys.executable, str(W / "tools/k2_remote.py"), "--json", *args], capture_output=True, text=True, timeout=timeout)
    try:
        return json.loads(r.stdout)
    except ValueError:
        sys.exit(f"k2_remote {' '.join(args)} failed (rc {r.returncode}): {r.stderr.strip()[-400:] or r.stdout.strip()[-400:]}")
def sh(cmd, timeout=600):
    r = subprocess.run(cmd, shell=True, capture_output=True, text=True, timeout=timeout)
    return {"rc": r.returncode, "out": r.stdout[-4000:], "err": r.stderr[-1500:]}
PAGES = ["home", "detail", "lines", "graphs", "connection", "diag", "memory", "settings", "tools", "cards", "pdspec"]
ap = argparse.ArgumentParser()
ap.add_argument("--out", required=True)
ap.add_argument("--phases", default="idle,pages,ct,pdspec")
ap.add_argument("--rounds", type=int, default=3)
ap.add_argument("--idle-s", type=int, default=30)
ap.add_argument("--charger", default="ugreen65", help="pdfull: the pd_spec.py charger name")
a = ap.parse_args()
out = pathlib.Path(a.out); out.mkdir(parents=True, exist_ok=True)
phases, res = [], {}
def phase(name, fn):
    k2("debug", "loop", "--reset")
    lcd0 = k2("debug", "lcd")
    t0 = time.time()
    r = fn()
    t1 = time.time()
    phases.append({"name": name, "t0": t0, "t1": t1})
    res[name] = {"t0": t0, "t1": t1, "lcd0": lcd0, "lcd1": k2("debug", "lcd"), "loop": k2("debug", "loop"), "r": r}
    (out / "phases.json").write_text(json.dumps(phases, indent=1))
    (out / "result.json").write_text(json.dumps(res, indent=1))
    time.sleep(2)
def idle():
    k2("page", "home"); time.sleep(a.idle_s); return None
def pages():
    rows = []
    for rnd in range(a.rounds):
        for p in PAGES:
            l0 = k2("debug", "lcd"); t = time.time()
            r = k2("page", p); time.sleep(2.0)
            l1 = k2("debug", "lcd")
            rows.append({"round": rnd, "page": p, "t": t, "ok": r, "paint_ms": (l1.get("paint_ms", 0) - l0.get("paint_ms", 0)) if isinstance(l1, dict) else None,
                         "paint_px": (l1.get("paint_px", 0) - l0.get("paint_px", 0)) if isinstance(l1, dict) else None})
    k2("page", "home")
    return rows
def ct():
    return sh(f"cd {W} && {sys.executable} tools/ct_start.py --level light", timeout=900)
def ctm():
    return sh(f"cd {W} && {sys.executable} tools/ct_start.py --level medium", timeout=1500)
def pdspec():
    s = k2("pd-spec", "start", "--confirm", "--families", "caps")
    t0 = time.time(); st = None
    while time.time() - t0 < 600:
        time.sleep(3); st = k2("pd-spec", "status")
        st = st.get("pdspec", st) if isinstance(st, dict) else st
        if isinstance(st, dict) and st.get("state") in ("idle", "finished", "stopped") and time.time() - t0 > 6: break
    return {"start": s, "status": st}
def pdfull():
    r = sh(f"cd {W} && {sys.executable} tools/pd_spec.py run --charger {a.charger} --confirm --families all --cable off --out {out}/pdspec", timeout=1800)
    return r
FN = {"pdfull": pdfull, "ctm": ctm, "idle": idle, "pages": pages, "ct": ct, "pdspec": pdspec}
k2("pd", "attach")
time.sleep(3)
for p in a.phases.split(","):
    phase(p, FN[p])
print(json.dumps({p: {k: v for k, v in res[p].items() if k in ("t0", "t1", "loop")} for p in res}, indent=1)[:3000])
