# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""The gate's performance step: the on-device `selftest` (docs/dev/MATH_SELFTEST.md) against tools/perf_baseline.json.

The gate runs before any flash, so this step never flashes. It looks at the build that is on the K2 right now:

  - no K2 on the CDC port                       -> SKIPPED (no device)
  - the baseline file is unseeded               -> SKIPPED (unseeded; `make perf-baseline` seeds it)
  - the device runs another build than the one just built (version in the selftest header, `fw=`) -> SKIPPED
  - otherwise: `selftest` x3 under the device lock, per-check minimum cycles against the baseline.

Every check fails on a FAIL line, an unfinished run, a SKIP or a missing row. Beyond that each check is judged by its class
(`class` in tools/perf_baseline.json, from the zero-wait profile; docs/dev/MATH_SELFTEST.md):

  deadline  code pinned for its timing (PD, UFCS): zw (in-window count of the functions it names) must be n/n, cycles
            within a tight tolerance (DEADLINE_PCT %, DEADLINE_MIN_CYCLES)
  hot       code with a real profile share, or pinned for speed: zw must not drop below the baseline, cycles within the
            normal tolerance (PCT %, MIN_CYCLES)
  canary    the flash-timing probes (ws_*, rd_*): judged as hot
  io        a hardware read (I2C, flash): the bus sets the cycles, so they are info only (a notice past COLD_NOTICE_X
            times the baseline); zw must not drop below the baseline (a placement guard)
  cold      no real profile share: cycles and zw are info only, never a failure; a change past COLD_NOTICE_X times the
            baseline (either way) prints a notice
A deadline check's `zw_gaps` (tools/perf_baseline.json) are names it carries on purpose that run past the window (accepted
gaps, docs/dev/MATH_SELFTEST.md): its zw must reach n minus their count.
A check without a class is judged as hot, with a notice. Faster than baseline - tolerance only prints a notice (refresh the
baseline). A skip is never a failure, but gate.py repeats it after "GATE PASSED" so nobody reads a skipped step as a passed
one.

With IRQs masked the cycle counts are deterministic to a few cycles, so the tolerance is small: per check the larger of its
class's percentage of the baseline value and cycle floor, and at `make perf-baseline` also twice the spread seen over its
5 runs.

Intended flow: `make gate` -> flash build-selftest/open_k2.k2 (the K2_SELFTEST=1 image the gate builds; its version is build/'s)
-> `make perf-check` (= `python3 tools/gate.py --perf-only`) -> flash build/open_k2.k2 back.

  python3 tools/perf_gate.py            check (what `make perf-check` runs)
  python3 tools/perf_gate.py --baseline re-take the baseline (5 runs, minimum) from the device"""
import contextlib
import datetime
import json
import math
import os
import re
import select
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BASELINE = ROOT / "tools/perf_baseline.json"
IMAGE_BIN = ROOT / "build/open_k2.bin"
# Written by the gate's selftest step (tools/gate.py): per check, the functions it reaches that the shipping image inlines and
# that still run with wait states in the selftest image, so the check reads slower than that code runs in shipping.
WS_NOTES = ROOT / "build-selftest/selftest_ws.json"
FWID_OFFSET = 3076        # "K2FW" + version text, app offset (src/core/version.cpp; 0x08004404 - 0x08003800)
FWID_SIZE = 48
PORT = os.environ.get("K2_PORT")   # None: the selected K2's (device_port)
GATE_RUNS = 3
BASELINE_RUNS = 5
PCT = 2.0                 # default tolerance: PCT % of the baseline value ...
MIN_CYCLES = 50           # ... or this many cycles, whichever is larger
DEADLINE_PCT = 1.0        # deadline checks: half of it (the code under test runs zero-wait, so its cycles barely move) ...
DEADLINE_MIN_CYCLES = 25  # ... with half the floor
COLD_NOTICE_X = 2.0       # cold checks: a notice when the cycles change by more than this factor
CLASSES = ("deadline", "hot", "canary", "io", "cold")
DEFAULT_CLASS = "hot"     # a check without a class: never the lenient cold
SERIAL_TIMEOUT_S = 15.0
# The shell's answer from an image built without K2_SELFTEST=1 (shell.hpp Backend::selftest default).
NOT_AVAILABLE = "selftest not available"
NOT_BUILT = ("the selftest is not built into this image (K2_SELFTEST=0): flash build-selftest/open_k2.k2 (make gate or "
             "make docker-build K2_SELFTEST=1 builds it), then make perf-check")

HEADER_RE = re.compile(r"^math selftest \((?P<kv>[^)]*)\):\s*$", re.M)
CHECK_RE = re.compile(r"^\s*\[(?P<st>PASS|FAIL|SKIP)\]\s+(?P<name>\w+)"
                      r"(?:\s+sum=0x(?P<sum>[0-9A-Fa-f]+)\s+cyc=(?P<cyc>\d+)\s+zw=(?P<zw>\d+)(?:/(?P<zwn>\d+))?)?\s*$", re.M)
SUMMARY_RE = re.compile(r"^(?P<st>PASS|FAIL) (?P<p>\d+)/(?P<t>\d+) checks(?: \((?P<s>\d+) skipped\))?, "
                        r"total_cyc=(?P<cyc>\d+)\s*$", re.M)


class PerfError(Exception):
    pass


# ---- pure parts (unit-tested in tests/test_gate.py) ---------------------------------------------

def parse_selftest(text):
    """One `selftest` output -> {"fw", "hot", "arch", "checks": {name: {...}}, "order": [...], "summary": {...}|None}.
    Lines other than the header, the [PASS]/[FAIL]/[SKIP] rows and the summary (shell echo, `err:` lines, the
    `want=` row under a FAIL) are ignored."""
    text = text.replace("\r", "")
    res = {"fw": None, "hot": None, "arch": None, "checks": {}, "order": [], "summary": None}
    h = HEADER_RE.search(text)
    if h:
        kv = dict(p.split("=", 1) for p in h.group("kv").split() if "=" in p)
        res["fw"], res["arch"] = kv.get("fw"), kv.get("arch")
        res["hot"] = int(kv["hot"]) if kv.get("hot", "").isdigit() else None
    for m in CHECK_RE.finditer(text):
        c = {"status": m.group("st"), "sum": m.group("sum"),
             "cyc": int(m.group("cyc")) if m.group("cyc") else None,
             "zw": int(m.group("zw")) if m.group("zw") else None,
             "zw_n": int(m.group("zwn")) if m.group("zwn") else None}
        res["checks"][m.group("name")] = c
        res["order"].append(m.group("name"))
    s = SUMMARY_RE.search(text)
    if s:
        res["summary"] = {"status": s.group("st"), "passed": int(s.group("p")), "total": int(s.group("t")),
                          "skipped": int(s.group("s") or 0), "total_cyc": int(s.group("cyc"))}
    return res


def finished(text):
    """A `selftest` reply is complete at its summary line, or at the shell's refusal."""
    text = text.replace("\r", "")
    return bool(SUMMARY_RE.search(text)) or NOT_AVAILABLE in text


def merge_runs(runs):
    """Per check over several parsed runs: minimum cycles, maximum cycles (the spread), worst status
    (FAIL > SKIP > PASS), minimum zw."""
    out = {}
    for r in runs:
        for name in r["order"]:
            c = r["checks"][name]
            m = out.setdefault(name, {"status": "PASS", "cyc": None, "cyc_max": None, "zw": None, "zw_n": None, "n": 0})
            m["n"] += 1
            for worse in ("FAIL", "SKIP"):
                if c["status"] == worse or m["status"] == worse:
                    m["status"] = worse
                    break
            if c["cyc"] is not None:
                m["cyc"] = c["cyc"] if m["cyc"] is None else min(m["cyc"], c["cyc"])
                m["cyc_max"] = c["cyc"] if m["cyc_max"] is None else max(m["cyc_max"], c["cyc"])
            if c["zw"] is not None:
                m["zw"] = c["zw"] if m["zw"] is None else min(m["zw"], c["zw"])
                m["zw_n"] = c.get("zw_n")
    return out


def check_class(baseline, name):
    """The class of a check (the baseline's `classes` map); DEFAULT_CLASS when it has none or an unknown one."""
    c = baseline.get("classes", {}).get(name)
    return c if c in CLASSES else DEFAULT_CLASS


def tolerance(entry, cls=DEFAULT_CLASS):
    """Allowed slowdown in cycles for one baseline entry: its own `tol`, else its class's max(percentage, cycle floor)."""
    if entry.get("tol") is not None:
        return int(entry["tol"])
    pct, floor = (DEADLINE_PCT, DEADLINE_MIN_CYCLES) if cls == "deadline" else (PCT, MIN_CYCLES)
    return max(int(math.ceil(entry["cyc"] * pct / 100.0)), floor)


def compare(baseline, runs):
    """(errors, notices, info) for the parsed runs against a seeded baseline dict."""
    errs, notes, info = [], [], []
    for i, r in enumerate(runs, 1):
        s = r["summary"]
        if s is None:
            errs.append(f"run {i}: the selftest did not finish (no summary line); the K2 may have reset or the "
                        f"shell was busy")
        elif s["status"] != "PASS":
            errs.append(f"run {i}: selftest reports {s['status']} {s['passed']}/{s['total']}")
    merged = merge_runs(runs)
    for name, m in merged.items():
        if m["status"] == "FAIL":
            errs.append(f"{name}: FAIL line (a real host/target difference, or a broken production function)")
    base = baseline.get("checks", {})
    for name, b in base.items():
        m = merged.get(name)
        if m is None:
            errs.append(f"{name}: missing from the selftest output (in the baseline)")
            continue
        if m["status"] == "SKIP":
            errs.append(f"{name}: SKIP on the device, the baseline has numbers for it")
            continue
        if m["status"] == "FAIL" or m["cyc"] is None:
            continue
        cls = check_class(baseline, name)
        if baseline.get("classes", {}).get(name) not in CLASSES:
            notes.append(f"{name}: no class in the baseline, judged as {DEFAULT_CLASS} (set `class` in tools/perf_baseline.json)")
        d = m["cyc"] - b["cyc"]
        pct = 100.0 * d / b["cyc"] if b["cyc"] else 0.0
        zw = f"zw {m['zw']}/{m['zw_n']}" if m["zw"] is not None and m["zw_n"] is not None else "zw ?"
        if cls in ("cold", "io"):
            line = f"  {name:13} {m['cyc']:8} cyc (baseline {b['cyc']:8}, {d:+d}, {pct:+.1f} %, {cls}: info) {zw}"
            if b["cyc"] and (m["cyc"] > COLD_NOTICE_X * b["cyc"] or COLD_NOTICE_X * m["cyc"] < b["cyc"]):
                notes.append(f"{name}: {cls} check moved past {COLD_NOTICE_X:g}x: {m['cyc']} cyc vs {b['cyc']} (info only)")
                line += "  MOVED"
            if cls == "io" and b.get("zw_n") is not None and m["zw"] is not None and m["zw_n"] == b["zw_n"] and m["zw"] < b["zw"]:
                errs.append(f"{name}: zw {b['zw']}/{b['zw_n']} -> {m['zw']}/{m['zw_n']}, a function slipped out of the "
                            f"zero-wait flash window")
                line += "  ZW"
            info.append(line)
            continue
        # zw = how many of the zw_n functions the check names sit in the zero-wait window. A baseline without zw_n holds
        # the old 0/1 flag (the highest address of the check and its callees), which is not comparable: not checked.
        gaps = len(baseline.get("zw_gaps", {}).get(name, ()))
        if cls == "deadline" and m["zw"] is not None and m["zw_n"] is not None and m["zw"] < m["zw_n"] - gaps:
            errs.append(f"{name}: deadline check at zw {m['zw']}/{m['zw_n']}: every function it names must run zero-wait"
                        + (f" but its {gaps} accepted gap(s) ({', '.join(baseline['zw_gaps'][name])})" if gaps else ""))
        if b.get("zw_n") is not None and m["zw"] is not None:
            if m["zw_n"] != b["zw_n"]:
                notes.append(f"{name}: names {m['zw_n']} functions, the baseline {b['zw_n']}: refresh with `make perf-baseline`")
            elif m["zw"] < b["zw"]:
                errs.append(f"{name}: zw {b['zw']}/{b['zw_n']} -> {m['zw']}/{m['zw_n']}, a function slipped out of the "
                            f"zero-wait flash window")
        tol = tolerance(b, cls)
        line = f"  {name:13} {m['cyc']:8} cyc (baseline {b['cyc']:8}, {d:+d}, {pct:+.1f} %, tol {tol}, {cls}) {zw}"
        if d > tol:
            errs.append(f"{name}: slower than the baseline: {m['cyc']} cyc vs {b['cyc']} (+{d}, {pct:+.1f} %, tolerance {tol}, "
                        f"{cls})")
            line += "  SLOWER"
        elif -d > tol:
            notes.append(f"{name}: faster than the baseline by {-d} cyc ({pct:+.1f} %): refresh with `make perf-baseline`")
            line += "  faster"
        info.append(line)
    for name in merged:
        if name not in base and merged[name]["status"] != "SKIP":
            notes.append(f"{name}: not in the baseline (a new check; `make perf-baseline` adds it)")
    return errs, notes, info


def make_baseline(runs, version, today=None, prev=None, only=None):
    """A seeded baseline dict from parsed runs (per-check minimum, tolerance from the observed spread). The `classes` map
    is carried over from `prev` (the baseline it replaces): it is set by hand, from the profile. `only` (names): re-take just
    those checks; every other entry, and the header, stay as `prev` has them (each re-taken entry says which build and day)."""
    if only:
        unknown = sorted(n for n in only if n not in merge_runs(runs))
        if unknown:
            raise PerfError(f"not in the selftest output: {', '.join(unknown)}")
        if not (prev or {}).get("checks"):
            raise PerfError("a subset needs a seeded baseline to keep the other checks from")
        part = make_baseline(runs, version, today, prev)
        b = json.loads(json.dumps(prev))
        stamp = (today or datetime.date.today()).isoformat()
        for n in only:
            if n not in part["checks"]:
                raise PerfError(f"{n}: no passing numbers in these runs")
            b["checks"][n] = dict(part["checks"][n], fw=version, taken=stamp)
        return b
    merged = merge_runs(runs)
    classes = dict((prev or {}).get("classes", {}))
    gaps = dict((prev or {}).get("zw_gaps", {}))
    accepted = list((prev or {}).get("accepted", []))
    checks = {}
    for name, m in merged.items():
        if m["status"] != "PASS" or m["cyc"] is None:
            continue
        spread = (m["cyc_max"] or m["cyc"]) - m["cyc"]
        e = {"cyc": m["cyc"], "zw": m["zw"], "zw_n": m["zw_n"]}
        floor = tolerance({"cyc": m["cyc"]}, classes.get(name, DEFAULT_CLASS))
        if 2 * spread > floor:
            e["tol"] = 2 * spread
        checks[name] = e
    first = runs[0]
    return {"status": "seeded", "version": version, "hot": first["hot"], "runs": len(runs),
            "taken": (today or datetime.date.today()).isoformat(),
            "tolerance_default": {"pct": PCT, "min_cycles": MIN_CYCLES},
            "tolerance_deadline": {"pct": DEADLINE_PCT, "min_cycles": DEADLINE_MIN_CYCLES},
            "note": "per-check minimum cycles of the default build; `classes` (deadline, hot, canary, io, cold) sets how each "
                    "check is judged and `zw_gaps` names a deadline check's accepted out-of-window functions (tools/perf_gate.py, "
                    "docs/dev/MATH_SELFTEST.md), `accepted` the slowdowns taken on purpose; all three are set by hand and survive a refresh; "
                    "entries with `tol` override the class tolerance (twice the spread seen over the runs). Refresh: make "
                    "perf-baseline (needs the K2 on this build).",
            "accepted": accepted, "classes": classes, "zw_gaps": gaps, "checks": checks}


UNSEEDED = {"status": "unseeded", "version": None, "hot": None, "checks": {},
            "tolerance_default": {"pct": PCT, "min_cycles": MIN_CYCLES},
            "note": "No numbers yet: the perf step reports SKIPPED (unseeded). Flash the build, then `make perf-baseline`."}


def decide(baseline, built_version, device_version):
    """The reason to skip the perf step, or None to run it. `device_version` None = no device answered."""
    if baseline.get("status") != "seeded" or not baseline.get("checks"):
        return "unseeded: tools/perf_baseline.json has no numbers, run `make perf-baseline` on a flashed build"
    if device_version is None:
        return "no device: no K2 answered on the CDC port"
    if built_version is not None and device_version != built_version:
        return f"the K2 runs {device_version}, the image just built is {built_version}; flash it, then `make perf-check`"
    return None


def image_version(path=IMAGE_BIN):
    """The version text inside a built image (the 48-byte "K2FW" record at app offset 3076), or None."""
    try:
        with open(path, "rb") as f:
            f.seek(FWID_OFFSET)
            rec = f.read(FWID_SIZE)
    except OSError:
        return None
    if len(rec) != FWID_SIZE or rec[:4] != b"K2FW":
        return None
    return rec[4:].split(b"\0", 1)[0].decode("ascii", "replace") or None


# ---- the device ---------------------------------------------------------------------------------

def device_port():
    """The selected K2's shell port (K2_DEVICE), or the only K2's. PerfError without one, or with several and none selected."""
    sys.path.insert(0, str(ROOT / "tools"))
    import k2_select
    try:
        return k2_select.shell_port()
    except k2_select.K2SelectError as e:
        raise PerfError(str(e))


def run_selftest(port=PORT, timeout=SERIAL_TIMEOUT_S):
    """Send `selftest` over the CDC shell and return the text; ends at the summary line. Raises PerfError when
    the port cannot be opened."""
    import termios
    port = port or device_port()
    try:
        fd = os.open(port, os.O_RDWR | os.O_NOCTTY)
    except OSError as e:
        raise PerfError(f"cannot open {port}: {e}")
    try:
        a = termios.tcgetattr(fd)
        a[0], a[1], a[3] = 0, 0, 0
        a[2] |= termios.CLOCAL | termios.CREAD
        termios.tcsetattr(fd, termios.TCSANOW, a)
        time.sleep(0.3)

        def read():
            # A port whose device left stays readable and reads nothing (or fails): an error, or the drain never ends.
            data = os.read(fd, 4096)
            if not data:
                raise PerfError(f"{port} vanished (hung up)")
            return data

        drain_end = time.monotonic() + timeout
        while select.select([fd], [], [], 0.1)[0]:
            read()
            if time.monotonic() >= drain_end:
                raise PerfError(f"{port} never stops talking")
        os.write(fd, b"\r\nselftest\r\n")
        out, t0 = b"", time.monotonic()
        while time.monotonic() - t0 < timeout:
            if select.select([fd], [], [], 0.2)[0]:
                out += read()
                if finished(out.decode(errors="replace")):
                    break
        return out.decode(errors="replace")
    except (OSError, termios.error) as e:
        raise PerfError(f"{port} failed mid-run: {e}")
    finally:
        os.close(fd)


def probe_device(port=PORT, runner=None):
    """(first parsed run, raw text) when a K2 answers `selftest`, else (None, reason). Never raises."""
    if runner is None:
        try:
            port = port or device_port()
        except PerfError as e:
            return None, str(e)
        if not os.path.exists(port):
            return None, f"{port} not present"
        def runner():
            return run_selftest(port)
    try:
        text = runner()
    except PerfError as e:
        return None, str(e)
    r = parse_selftest(text)
    if r["fw"] is None and NOT_AVAILABLE in text:
        return None, NOT_BUILT
    if r["fw"] is None:
        return None, "the shell answered without a selftest header (an older firmware, or no K2)"
    return r, text


def load_baseline(path=BASELINE):
    try:
        return json.loads(Path(path).read_text())
    except (OSError, ValueError):
        return dict(UNSEEDED)


def collect(n, first=None, runner=None):
    """n parsed runs (the already taken `first` counts as one)."""
    runner = runner or run_selftest
    runs = [first] if first else []
    while len(runs) < n:
        runs.append(parse_selftest(runner()))
    return runs


class DeviceBusy(Exception):
    pass


LOCK_WAIT_S = 10.0       # a gate should not sit for minutes behind another device tool: give up and skip


@contextlib.contextmanager
def hold_device():
    """The exclusive K2 lock (tools/k2_lock.py). DeviceBusy when another tool still holds it after LOCK_WAIT_S."""
    sys.path.insert(0, str(ROOT / "tools"))
    import k2_lock
    try:
        cm = k2_lock.hold(wait_s=LOCK_WAIT_S)
        cm.__enter__()
    except k2_lock.DeviceLockTimeout as e:
        raise DeviceBusy(str(e))
    try:
        yield
    finally:
        cm.__exit__(None, None, None)


def slow_checks(fw, path=WS_NOTES):
    """{check: [function, ...]} from the gate's selftest_ws.json when it describes the image `fw`, else {}."""
    try:
        d = json.loads(Path(path).read_text())
    except (OSError, ValueError):
        return {}
    return d.get("checks", {}) if d.get("version") == fw else {}


def mark_slow(lines, slow):
    """The compare() lines, each check that reaches wait-state copies of code the shipping image inlines marked."""
    out = []
    for line in lines:
        name = line.split()[0] if line.strip() else ""
        fns = slow.get(name)
        out.append(line + (f"  [may read slow: {len(fns)} function{'s' * (len(fns) > 1)} inlined in shipping run "
                           f"with wait states here]" if fns else ""))
    return out


def perf_check(built_version=None, baseline_path=BASELINE, say=print, runner=None, lock=hold_device):
    """The gate step. Returns the skip reason, or None when the numbers were checked. Raises PerfError on a
    regression. Prints its findings. `runner` (a function returning selftest text) and `lock` are test seams."""
    baseline = load_baseline(baseline_path)
    if baseline.get("status") != "seeded" or not baseline.get("checks"):
        reason = decide(baseline, built_version, None)
        say(f"  SKIPPED ({reason})")
        return reason
    try:
        with lock():
            first, info = probe_device(runner=runner)
            if first is None:
                reason = info if info == NOT_BUILT else f"no device: {info}"
                say(f"  SKIPPED ({reason})")
                return reason
            reason = decide(baseline, built_version, first["fw"])
            if reason:
                say(f"  SKIPPED ({reason})")
                return reason
            runs = collect(GATE_RUNS, first, runner)
    except DeviceBusy as e:
        say(f"  SKIPPED (device busy: {e})")
        return f"device busy: {e}"
    errs, notes, lines = compare(baseline, runs)
    say(f"  device {first['fw']}, {len(runs)} runs, per-check minimum vs baseline {baseline.get('version')}")
    say("\n".join(mark_slow(lines, slow_checks(first["fw"]))))
    for n in notes:
        say(f"  NOTICE {n}")
    if errs:
        raise PerfError("selftest performance:\n  " + "\n  ".join(errs))
    return None


def perf_baseline(built_version=None, baseline_path=BASELINE, say=print, runner=None, lock=hold_device, only=None):
    """`make perf-baseline`: take the numbers from the K2, which must run the built image. Raises PerfError. `only`: re-take
    just those checks (`make perf-baseline CHECKS=a,b`), the rest of the file stays."""
    try:
        with lock():
            first, info = probe_device(runner=runner)
            if first is None:
                raise PerfError(f"no device to take the baseline from: {info}")
            if built_version is not None and first["fw"] != built_version:
                raise PerfError(f"the K2 runs {first['fw']}, the built image is {built_version}: flash it first")
            runs = collect(BASELINE_RUNS, first, runner)
    except DeviceBusy as e:
        raise PerfError(f"device busy: {e}")
    bad = [i for i, r in enumerate(runs, 1) if r["summary"] is None or r["summary"]["status"] != "PASS"]
    if bad:
        raise PerfError(f"runs {bad} did not PASS: not taking a baseline from a failing selftest")
    if any(r["fw"] != first["fw"] for r in runs):
        raise PerfError("the version changed between runs (the K2 rebooted or was reflashed)")
    b = make_baseline(runs, first["fw"], prev=load_baseline(baseline_path), only=only)
    Path(baseline_path).write_text(json.dumps(b, indent=2) + "\n")
    say(f"  baseline written: " + (f"{len(only)} of {len(b['checks'])} checks ({', '.join(only)})" if only else
                                   f"{len(b['checks'])} checks") + f" from {first['fw']} ({len(runs)} runs, minimum)")
    unclassed = sorted(n for n in b["checks"] if b["classes"].get(n) not in CLASSES)
    if unclassed:
        say(f"  NOTICE no class (judged as {DEFAULT_CLASS}): {', '.join(unclassed)}; set `class` in {baseline_path}")
    return b


def checks_arg(argv):
    """The names of `--checks=a,b` (None when absent)."""
    names = [n for a in argv if a.startswith("--checks=") for n in a[len("--checks="):].split(",") if n]
    return names or None


def main(argv):
    ver = image_version()
    try:
        if "--baseline" in argv:
            perf_baseline(ver, only=checks_arg(argv))
        else:
            reason = perf_check(ver)
            if reason:
                print(f"PERF SKIPPED ({reason})")
    except PerfError as e:
        print(f"PERF FAILED: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
