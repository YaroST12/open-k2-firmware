#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Mixed soak: different K2 tests in a seeded random order on the charger on the top plug, each followed by a baseline check.

Proves the tests are independent: every test must leave the K2 idle (the baseline after it), and a test's verdict must not
depend on what ran before it (compared item by item with the first run of the same item, the reference).

    python3 tools/k2_mixsoak.py --out /abs/runs/mixsoak-1 --hours 0.5 --seed 7
    python3 tools/k2_mixsoak.py --out /abs/runs/mixsoak-2 --count 40 --long        # Deep charger test and full PD Spec too
    python3 tools/k2_mixsoak.py --out /abs/runs/mixsoak-1 --plan-only               # print the plan, run nothing
    python3 tools/k2_mixsoak.py report /abs/runs/mixsoak-1                          # rebuild summary.md from mixsoak.jsonl

The pool: the charger test (Light / Medium with a random unit subset; Deep with --long), PD Spec (family subsets; the full
run with --long), PD attach + caps, PD rescan, pd-reread with a random step mask, a fixed request to each offered SPR PDO,
PPS/AVS requests at random in-range voltages (each then released), FC triggers (QC2/QC3 up to 12 V, AFC, FCP, SCP) and the
FC scan, the cable read, and the readouts (diagnose, memory, debug loop, Black Box, transition capture, identity).
The parameterised kinds draw from a few fixed variants per session (--variants N, default 3: N unit subsets per charger-test
level, N PD Spec family subsets, N+1 voltages per APDO), drawn from the seed, so each variant runs several times and can be
compared. pd-attach releases the hold `pd attach` makes (the wake command holds by design) as its own last step.
Never in the pool: anything that needs a sink on the bottom port, wipes, store erase, reboot, DFU, PD Stress, and any
request the charger does not advertise.

The start: a clean re-attach (run ended, a spoof or Ra mode left by an earlier session taken off, the K2's attach released,
`pd attach`), so the caps reference is the source's own look at the plain cable.
The baseline (before the first test and after every test): no reboot (uptime against the host clock), not inline, no run
active, no Busy answer, VBUS 4.5..5.5 V (a cold charger is woken with `pd attach` first, and the wake is recorded; without a
contract the VBUS is watched for LET_GO_S, a charger let go by an FC release goes dark a second or two later), no
contract above 5 V, no fast-charge trigger or lease or spoof held. States that clear on their own (the hold after an attach,
the FC release, a request ending, VBUS back to 5 V) are polled every 0.5 s for up to a few seconds each (SETTLE_S); the
settle time is recorded and only a state that never settles fails. The caps are compared with the reference of the same
cable presentation (Ra mode, e-marker spoof: recorded per baseline), taken at a clean re-attach; a presentation change
("test X left the cable spoof armed") or a caps change between two baselines is a finding against the test between them.
Stack and main-loop stall figures (with the worst stage) are recorded (`debug loop --reset` per test). A failed baseline is
a finding against the test before it; the tool then recovers (pd-spec stop, stop, release) and checks once more.
Independence: each run is compared with the first run of the same kind and outcome parameters (charger test: level and
units; PD Spec: families and cable), on the checks both ran; a refusal is its own verdict ("refused: <reason>").

Stops at the first reboot (--keep-going overrides). Ctrl-C / SIGTERM: pd-spec stop, stop, pd release, then exit.
Output under --out (an absolute path): plan.txt, mixsoak.jsonl (one line per test), summary.md, tests/NNN-kind/ (tool
logs, PD Spec result, Black Box dump), stream/ (the session's k2_stream record unless --no-record). A k2_stream recorder
already running on this K2 is not duplicated; only a Python process running `k2_stream.py record` counts, not a shell that quotes it.
Needs a charger on the K2's top plug and nothing on the bottom port; never part of make gate.
"""
import argparse
import json
import os
import random
import re
import signal
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import ct_soak  # noqa: E402
import ct_start  # noqa: E402
import k2_remote as kr  # noqa: E402
import k2_select  # noqa: E402
from k2_caps import VBUS_HI, VBUS_LO, caps_diff, caps_of, caps_text  # noqa: E402

PY = sys.executable
QC_MAX_V = 12          # QC2/QC3 top out at 12 V: never ask more
CEILING_MV = 36000     # the unit's request ceiling, never request above it: 36 V until main() reads the monitor chip (48 V INA228/237)
CT_RUNNING = {"baseline", "requesting", "holding", "releasing", "detach charger", "initializing...", "svooc ceiling", "pd spec"}
SPEC_RUNNING = {"running", "waiting", "listwarn"}
BAD_WORDS = ct_soak.BAD_WORDS + ("[BOOT]",)

# ---- the device seam: every K2 exchange goes through Device (the tests swap in a fake) ----


class Reply:
    """One k2_remote --json call: exit code, decoded JSON (None when absent) and stderr."""

    def __init__(self, rc, data=None, err=""):
        self.rc, self.data, self.err = rc, data, err or ""

    @property
    def ok(self):
        return self.rc == 0 and self.data is not None

    @property
    def lock(self):
        """The host could not reach the K2: the device lock is held by another tool, or the port did not open."""
        return self.rc == 2 and ("K2 busy:" in self.err or "cannot open K2" in self.err)

    @property
    def busy(self):
        """A firmware Busy answer (a finding in a baseline), not the host lock."""
        return not self.lock and "busy" in self.err.lower()

    def get(self, key, default=None):
        return self.data.get(key, default) if isinstance(self.data, dict) else default

    def __repr__(self):
        return f"Reply(rc={self.rc}, err={self.err[:60]!r})"


class DeviceAway(Exception):
    """The K2 stopped answering the host (lock held elsewhere, or unplugged): the session ends, it is not a finding."""


class Device:
    """k2_remote --json calls and the host tools (ct_start, pd_spec, pd_trace) as subprocesses, from the main checkout."""

    def __init__(self, root=ROOT):
        self.root = root
        self.busy_seen = []   # (args, err) of every firmware Busy answer, read and cleared by the baseline

    def k2(self, *args, timeout=30, retry_s=30):
        """One call; a host-side failure (lock held, port not open: a K2 re-enumerating after a reboot) is retried for retry_s."""
        end = time.monotonic() + retry_s
        while True:
            rep = self._k2(args, timeout)
            if not rep.lock or time.monotonic() >= end:
                return rep
            time.sleep(2)

    def _k2(self, args, timeout):
        cmd = [PY, os.path.join(self.root, "tools", "k2_remote.py"), "--json", *k2_select.child_args(), *map(str, args)]
        try:
            r = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout, cwd=self.root)
        except subprocess.TimeoutExpired:
            return Reply(124, None, "host timeout")
        data = None
        if r.stdout.strip():
            try:
                data = json.loads(r.stdout)
            except json.JSONDecodeError:
                data = None
        rep = Reply(r.returncode, data, r.stderr.strip())
        if rep.busy:
            self.busy_seen.append((" ".join(map(str, args)), rep.err[:160]))
        return rep

    def tool(self, script, args, timeout, log_path):
        """Runs tools/<script> with args, its output into log_path; the exit code (124 on a host timeout)."""
        cmd = [PY, os.path.join(self.root, "tools", script), *k2_select.child_args(), *map(str, args)]
        with open(log_path, "w") as f:
            try:
                return subprocess.run(cmd, stdout=f, stderr=subprocess.STDOUT, timeout=timeout, cwd=self.root).returncode
            except subprocess.TimeoutExpired:
                return 124

    sleep = staticmethod(time.sleep)
    clock = staticmethod(time.monotonic)


def poll(dev, args, done, timeout_s, step_s=0.5):
    """Calls k2(args) until done(reply) or timeout; the last reply."""
    end = dev.clock() + timeout_s
    while True:
        r = dev.k2(*args)
        if r.lock:
            raise DeviceAway(r.err)
        if (r.ok and done(r)) or dev.clock() >= end:
            return r
        dev.sleep(step_s)


# ---- the charger, as first seen ----

# ---- the pool ----
# Each kind: est (s, for the budget), weight (the random draws after the coverage passes), long (only with --long).
KINDS = {
    "ct-light": dict(est=70, weight=3),
    "ct-medium": dict(est=95, weight=3),
    "ct-deep": dict(est=480, weight=0.5, long=True),
    "pdspec-subset": dict(est=200, weight=2),
    "pdspec-full": dict(est=1000, weight=0.4, long=True),
    "pd-attach": dict(est=8, weight=2),
    "pd-rescan": dict(est=10, weight=1),
    "pd-reread": dict(est=20, weight=2),
    "pd-fixed": dict(est=15, weight=3),
    "pd-apdo": dict(est=15, weight=3),
    "fc-trigger": dict(est=25, weight=3),
    "fc-scan": dict(est=60, weight=1),
    "cable-read": dict(est=8, weight=1),
    "read-diagnose": dict(est=4, weight=1),
    "read-memory": dict(est=3, weight=1),
    "read-loop": dict(est=3, weight=1),
    "read-blackbox": dict(est=12, weight=1),
    "transcap": dict(est=8, weight=1),
    "read-identity": dict(est=4, weight=1),
}
BASELINE_EST_S = 10
CT_UNITS = [u for u in kr.TEST_UNITS]
SPEC_FAMILIES = ["fixed", "pps", "avs", "pps-timeout", "reset", "detach", "caps"]
REREAD_MASKS = [15, 1, 2, 4, 8, 9, 6, 31]
FC_CHOICES = {"qc2": [9, 12], "qc3": None, "afc": [9, 12], "fcp": [9, 12], "scp": [5, 9]}   # qc3: a random 0.2 V step


def set_ceiling(monitor):
    """The request ceiling of the connected K2 from its monitor chip name; 36 V when unknown."""
    global CEILING_MV
    CEILING_MV = kr.request_ceiling_mv(monitor)


def kinds_for(caps, long=False, only=None, exclude=()):
    """The kinds that apply to this charger, and {kind: reason} for those that do not."""
    use, skip = [], {}
    fixed = [i for i, c in enumerate(caps, 1) if c[0] == "fixed" and (c[2] or 0) <= CEILING_MV]
    apdo = [i for i, c in enumerate(caps, 1) if c[0] in ("pps", "avs")]
    for k, d in KINDS.items():
        if only and k not in only:
            continue
        if k in exclude:
            skip[k] = "excluded (--exclude)"
        elif d.get("long") and not long:
            skip[k] = "long (needs --long)"
        elif k in ("pd-fixed", "pd-attach", "pd-rescan", "pd-reread", "pdspec-subset", "pdspec-full") and not caps:
            skip[k] = "no PD caps"
        elif k == "pd-fixed" and not fixed:
            skip[k] = "no fixed PDO"
        elif k == "pd-apdo" and not apdo:
            skip[k] = "no PPS or AVS PDO"
        else:
            use.append(k)
    return use, skip


def draw_params(kind, rng, caps):
    """Every random choice of one test, drawn at plan time."""
    if kind in ("ct-light", "ct-medium", "ct-deep"):
        n = len(CT_UNITS)
        return {"level": kind[3:], "units": ct_soak.pick_units(rng, CT_UNITS, min(2, n), n)}
    if kind == "pdspec-subset":
        return {"families": sorted(rng.sample(SPEC_FAMILIES, rng.randint(1, 3)), key=SPEC_FAMILIES.index), "cable": "off"}
    if kind == "pdspec-full":
        return {"families": ["all"], "cable": "off"}
    if kind == "pd-reread":
        return {"mask": rng.choice(REREAD_MASKS)}
    if kind == "pd-fixed":
        pos = rng.choice([i for i, c in enumerate(caps, 1) if c[0] == "fixed" and (c[2] or 0) <= CEILING_MV])
        return {"pos": pos, "mv": caps[pos - 1][2]}
    if kind == "pd-apdo":
        return draw_apdo(rng, caps, rng.choice([i for i, c in enumerate(caps, 1) if c[0] in ("pps", "avs")]))
    if kind == "fc-trigger":
        proto = rng.choice(sorted(FC_CHOICES))
        volts = FC_CHOICES[proto]
        v = rng.choice(volts) if volts else round(5.0 + 0.2 * rng.randint(0, int((QC_MAX_V - 5.0) / 0.2)), 1)
        return {"proto": proto, "volts": v}
    return {}


def draw_apdo(rng, caps, pos):
    """A random in-range voltage on APDO pos (PPS 20 mV, AVS 100 mV steps), at most 1 A."""
    t, lo, hi, ma = caps[pos - 1]
    step = 20 if t == "pps" else 100
    hi = min(hi, CEILING_MV)
    lo = max(lo, 3300 if t == "pps" else 15000 if hi > 20000 and lo >= 15000 else lo)
    mv = lo + step * rng.randint(0, max(0, (hi - lo) // step))
    return {"pos": pos, "type": t, "mv": mv, "ma": min(ma, 1000)}


VARIANT_KINDS = ("ct-light", "ct-medium", "ct-deep", "pdspec-subset")


def variant_pools(rng, caps, n, use):
    """The session's fixed variants, drawn from the seed: n parameter sets per charger-test level and for the PD Spec subset,
    n + 1 voltages per APDO. Every draw of these kinds picks from its pool, so each variant runs several times and the
    independence table can compare it. {kind: [params]} (pd-apdo: {pos: [params]})."""
    pools = {}
    for kind in VARIANT_KINDS:
        if kind not in use:
            continue
        seen = []
        for _ in range(20 * n):
            if len(seen) >= n:
                break
            p = draw_params(kind, rng, caps)
            if p not in seen:
                seen.append(p)
        pools[kind] = seen
    if "pd-apdo" in use:
        per = {}
        for pos in [i for i, c in enumerate(caps, 1) if c[0] in ("pps", "avs")]:
            seen = []
            for _ in range(20 * (n + 1)):
                if len(seen) >= n + 1:
                    break
                p = draw_apdo(rng, caps, pos)
                if p not in seen:
                    seen.append(p)
            per[pos] = seen
        pools["pd-apdo"] = per
    return pools


def draw_from(kind, rng, caps, pools):
    """One test's parameters: from the session's variants when the kind has a pool, else a fresh draw."""
    pool = (pools or {}).get(kind)
    if not pool:
        return draw_params(kind, rng, caps)
    if kind == "pd-apdo":
        return dict(rng.choice(pool[rng.choice(sorted(pool))]))
    return json.loads(json.dumps(rng.choice(pool)))


def make_plan(seed, caps, count=None, hours=None, long=False, only=None, exclude=(), variants=3):
    """The seeded plan: two coverage passes (every kind once, shuffled, so each kind meets two predecessors), then weighted
    draws, until count tests or the estimated hours are reached. variants > 0: the parameterised kinds draw from that many
    fixed variants (variant_pools); 0: every draw fresh. Returns (plan, skipped kinds)."""
    rng = random.Random(seed)
    use, skip = kinds_for(caps, long, only, exclude)
    if not use:
        return [], skip
    pools = variant_pools(rng, caps, variants, use) if variants > 0 else {}
    budget = hours * 3600 if hours else None
    plan, spent = [], 0.0

    def full():
        return (count is not None and len(plan) >= count) or (budget is not None and spent >= budget)

    def add(kind):
        nonlocal spent
        cost = KINDS[kind]["est"] + BASELINE_EST_S
        if budget is not None and spent + cost > budget and KINDS[kind]["est"] > 60:
            return False   # a long test that would overrun the budget is left out; short ones fill the rest
        plan.append({"i": len(plan) + 1, "kind": kind, "params": draw_from(kind, rng, caps, pools)})
        spent += cost
        return True

    for _ in range(2):
        order = use[:]
        rng.shuffle(order)
        for k in order:
            if full():
                break
            add(k)
    weights = [KINDS[k]["weight"] for k in use]
    tries = 0
    while not full() and tries < 10000:
        tries += 1
        if not add(rng.choices(use, weights)[0]) and budget is not None:
            if all(KINDS[k]["est"] > 60 or spent + KINDS[k]["est"] + BASELINE_EST_S > budget for k in use):
                break
    return plan, skip


def params_text(p):
    out = []
    for k, v in p.items():
        out.append(f"{k}={','.join(map(str, v)) if isinstance(v, list) else v}")
    return " ".join(out)


def plan_text(plan, seed, caps, skip):
    lines = [f"seed {seed}", f"caps {caps_text(caps)}", f"tests {len(plan)}, estimated "
             f"{sum(KINDS[t['kind']]['est'] + BASELINE_EST_S for t in plan) / 60:.0f} min"]
    lines += [f"not in the pool: {k} ({why})" for k, why in sorted(skip.items())]
    lines += [f"{t['i']:4d} {t['kind']:<14} {params_text(t['params'])}" for t in plan]
    return "\n".join(lines)


# ---- the baseline ----

# k2_remote reads of one baseline, by name. "cable" is the PD re-read status: its ra flag says the Ra mode presents a cable.
READS = {"ping": ("ping",), "state": ("state",), "pd": ("pd", "status"), "pdos": ("pdos",), "ct": ("charger-test", "status"),
         "spec": ("pd-spec", "status"), "fc": ("fc", "status"), "lease": ("lease",), "spoof": ("emarker", "spoof", "status"),
         "cable": ("pd-reread", "--status"), "transcap": ("transcap", "status"), "blackbox": ("blackbox", "status"),
         "memory": ("memory",), "loop": ("debug", "loop", "--reset")}
# States a test's end leaves for a moment and that clear on their own (the hold after an attach, the FC release, a request
# ending, VBUS falling back to 5 V): seconds each may take before it is a finding, and the read that shows it.
SETTLE_S = {"session_idle": 5, "vbus": 8, "contract_5v": 8, "sink_idle": 5, "fc_idle": 5, "survey_idle": 15, "ct_idle": 5,
            "spec_idle": 5, "transcap_idle": 3}
SETTLE_SRC = {"session_idle": "state", "vbus": "state", "survey_idle": "state", "contract_5v": "pd", "sink_idle": "pd",
              "fc_idle": "fc", "ct_idle": "ct", "spec_idle": "spec", "transcap_idle": "transcap"}
SETTLE_STEP_S = 0.5
# With no contract the K2 may hold nothing: a USB-C charger cuts VBUS ~1 s after the FC release takes the Rd off, itself up to 1 s after
# the reset, and the state read is a ~2.5 s average. VBUS that is still up after this long stays up (a USB-A port).
LET_GO_S = 5


def loop_figures(data):
    """`debug loop` puts its figures under "loop"; older readers took the top level (all None)."""
    data = data or {}
    return data.get("loop", data) if isinstance(data.get("loop"), dict) else data


def presentation_of(raw):
    """The cable the K2 presents to the source: the Ra mode (an Ra on CC1, a powered cable) and the e-marker spoof. None: not read."""
    rr, sp = raw.get("cable"), raw.get("spoof")
    return {"ra": rr.get("ra") if rr is not None and rr.ok else None, "spoof": sp.get("active") if sp is not None and sp.ok else None}


def pres_label(p):
    """plain, ra, spoof, ra+spoof; unknown when the reads failed; not recorded for a recording made before the field."""
    if p is None:
        return "not recorded"
    if p.get("ra") is None and p.get("spoof") is None:
        return "unknown"
    return "+".join(n for n in ("ra", "spoof") if p.get(n)) or "plain"


def pres_change_text(i, kind, old, new):
    on_old, on_new = set(old.split("+")), set(new.split("+"))
    if "spoof" in on_new - on_old:
        return f"test {i} {kind} left the cable spoof armed ({old} -> {new})"
    if "ra" in on_new - on_old:
        return f"test {i} {kind} left the Ra mode on: a cable presented ({old} -> {new})"
    return f"test {i} {kind} changed the cable presentation: {old} -> {new}"


def caps_over_3a(caps):
    """True when a PDO in the caps text offers more than 3 A: the source saw a 5 A cable."""
    return any(float(m) > 3 for m in re.findall(r"([0-9.]+)A", caps or ""))


# How the caps a baseline sees were read: "attach" (a fresh attach: a clean re-attach or `pd attach`) or "asked" (a
# Get_Source_Cap on a held contract: pd-reread, and pd-rescan on a live contract). Some sources answer the two with
# different lists, so each has its own reference. Other kinds keep the last read path, unless the list matches the
# other path's reference (a test that re-attached on its own, a `pd attach` that kept the asked list).
ASKED_KINDS = ("pd-reread", "pd-rescan")
ATTACH_KINDS = ("pd-attach",)


class CapsRef:
    """The caps references, one per cable presentation and source ("attach" or "asked", ASKED_KINDS): the caps seen at
    the first clean re-attach (the start's, or a cold charger woken by the baseline) in that presentation, and the first
    list asked for on a held contract. Caps are compared only within one presentation and source; a presentation change
    between two baselines, or a caps change, is a finding against the test between them, except a switch of source to a
    list that matches that source's reference. A source that answers the two reads with different lists is a charger
    trait (traits()), not a finding."""

    def __init__(self):
        self.ref, self.last, self.src = {}, None, "attach"

    def ref_for(self, label, src=None):
        r = self.ref.get((label, src or self.src))
        return r[0] if r else None

    def restart(self, label, caps):
        """The state after a recovery: the next baseline is compared with it, not with what the recovery undid."""
        self.last = (label, self.src, caps or (self.last[2] if self.last else None))

    def traits(self):
        """[(presentation, attach caps, asked caps)] where the two references of one presentation differ."""
        return [(lb, r[0], self.ref[(lb, "asked")][0]) for (lb, src), r in self.ref.items()
                if src == "attach" and (lb, "asked") in self.ref and self.ref[(lb, "asked")][0] != r[0]]

    def observe(self, i, kind, label, caps, reattach):
        """(ok, value, findings) for one baseline after test i of kind."""
        f = []
        if reattach or (kind in ATTACH_KINDS and self.ref.get((label, "asked"), (None,))[0] != caps):
            self.src = "attach"
        elif kind in ASKED_KINDS:
            self.src = "asked"
        elif caps and self.src != "attach" and self.ref.get((label, "attach"), (None,))[0] == caps:
            self.src = "attach"   # any other test may have re-attached on its own (a Hard Reset): follow the list it left
        elif caps and self.src != "asked" and self.ref.get((label, "asked"), (None,))[0] == caps:
            self.src = "asked"
        src = self.src   # else the list stays as it was read last
        if not caps or caps == "none":
            return True, "not read", f
        tag = f"presentation {label}" + (", asked on a held contract" if src == "asked" else "")
        # an asked list's reference is taken once the presentation's attach list is known, before the change check: its first
        # difference from the attach list is the trait, not a finding; an attach reference is compared with what came before
        new = src == "asked" and (label, src) not in self.ref and (label, "attach") in self.ref
        if new:
            self.ref[(label, src)] = (caps, i)
        if self.last is not None:
            pl, ps, pc = self.last
            known = {"unknown", "not recorded"}
            own = self.ref.get((label, src))
            if pl != label and pl not in known and label not in known:
                f.append({"what": "presentation", "i": i, "kind": kind, "from": pl, "to": label,
                          "text": pres_change_text(i, kind, pl, label)})
            elif pl == label and pc != caps and not (ps != src and own and own[0] == caps):
                hint = "; a PDO above 3 A means the source saw a 5 A cable" if caps_over_3a(pc) != caps_over_3a(caps) else ""
                f.append({"what": "caps", "i": i, "kind": kind, "from": pc, "to": caps,
                          "text": f"caps changed after test {i} {kind} (presentation {label}"
                                  f"{', at a re-attach' if reattach else ''}{hint}): {pc} -> {caps}"})
        self.last = (label, src, caps)
        if new:
            return True, f"{caps} (reference, {tag})", f
        r = self.ref.get((label, src))
        if r is None:
            if reattach:
                self.ref[(label, src)] = (caps, i)
                return True, f"{caps} (reference, {tag})", f
            return True, f"{caps} (not compared: no clean re-attach yet in presentation {label})", f
        if caps == r[0]:
            return True, caps, f
        return False, f"{caps}; reference {r[0]} (after test {r[1]}, {tag})", f


class Baseline:
    """Reads what a test can leave behind and judges it. caps: the caps references; up/host: the last uptime and host time."""

    def __init__(self, dev, ref_caps=None):
        self.dev = dev
        self.caps = CapsRef()
        if ref_caps is not None:   # a known reference (tests): taken as seen at a clean re-attach with the plain cable
            self.caps.ref[("plain", "attach")] = (caps_text(ref_caps), 0)
        self.label = None   # the presentation at the last baseline
        self.caps_list = []   # the caps the last baseline read, as caps_of() tuples (the plan draws from them)
        self.up = self.host = None
        self.asked = (0.0, 0.0)   # the host clock before and after the last ping

    def ref_caps(self, kind=None):
        """The caps reference (text) of the presentation the last baseline saw, or None: the one a test of kind reads its
        list against (an asked list against the asked reference, else the attach one), the current source's without kind."""
        if not self.label:
            return None
        if kind in ASKED_KINDS:
            return self.caps.ref_for(self.label, "asked") or self.caps.ref_for(self.label, "attach")
        return self.caps.ref_for(self.label, "attach" if kind in ATTACH_KINDS else None)

    def uptime_check(self, up_ms):
        """None, or why the uptime says the K2 rebooted since the last check (back, or behind the host clock). The host time is
        the ping's own, not the end of the whole read: a busy host takes seconds over the other reads."""
        now, answered = self.asked
        why = None
        if self.up is not None and up_ms is not None:
            if up_ms < self.up:
                why = f"uptime went back: {self.up} -> {up_ms} ms"
            elif up_ms < self.up + (now - self.host) * 1000 * 0.8 - 5000:
                why = f"uptime {up_ms} ms is behind the host clock (last {self.up} ms, {now - self.host:.0f} s ago)"
        if up_ms is not None:
            self.up, self.host = up_ms, answered
        return why

    def read_one(self, name):
        asked = self.dev.clock()
        r = self.dev.k2(*READS[name])
        if r.lock:
            raise DeviceAway(r.err)
        if name == "ping":
            self.asked = (asked, self.dev.clock())
        return r

    def read(self):
        """One raw read of every state field; no change made."""
        return {name: self.read_one(name) for name in READS}

    def judge(self, raw):
        """{check: (ok, value)} from one read; the caps are judged by CapsRef."""
        c = {}
        ok = lambda n: raw[n].ok
        st = raw["state"].data if ok("state") else {}
        c["answers"] = (all(r.ok for r in raw.values()), ", ".join(f"{n}: {r.err[:80] or r.rc}" for n, r in raw.items() if not r.ok)
                        or "all")
        c["inline"] = (not st.get("inline", False), st.get("inline"))
        vbus = st.get("vbus_mv")
        c["vbus"] = (vbus is not None and VBUS_LO <= vbus <= VBUS_HI, vbus)
        busy = st.get("busy")
        c["session_idle"] = (busy in (None, "none"), busy)
        # "due": the attach's auto read starts once the contract settles (~0.8 s): a wake's baseline waits for it too, or the next
        # test lands inside it (soak 2026-12-19: a rescan refused Busy, an attach whose Request the read's EPR chunks overwrote)
        sv = st.get("survey") or {}
        survey = "running" if sv.get("running") else "due" if sv.get("due") else False
        c["survey_idle"] = (not survey, survey)
        pd = raw["pd"].data if ok("pd") else {}
        contract = pd.get("contract")
        c["contract_5v"] = (contract is None or contract.get("mv", 0) <= VBUS_HI, contract and contract.get("mv"))
        c["sink_idle"] = (pd.get("state") in ("idle", "ready", None), pd.get("state"))
        ct = raw["ct"].data if ok("ct") else {}
        c["ct_idle"] = (ct.get("state") not in CT_RUNNING, ct.get("state"))
        sp = spec_block(raw["spec"]) if ok("spec") else {}
        c["spec_idle"] = (sp.get("state") not in SPEC_RUNNING, sp.get("state"))
        fc = raw["fc"].data if ok("fc") else {}
        fc_live = fc.get("state") in ("negotiating", "active") or (fc.get("scan") or {}).get("running", False)
        c["fc_idle"] = (not fc_live, fc.get("state"))
        ls = raw["lease"].data if ok("lease") else {}
        c["lease_off"] = (not ls.get("armed", False), ls.get("armed"))
        sf = raw["spoof"].data if ok("spoof") else {}
        c["spoof_off"] = (not sf.get("active", False), sf.get("active"))
        tc = raw["transcap"].data if ok("transcap") else {}
        c["transcap_idle"] = (tc.get("state") in ("off", "frozen", None), tc.get("state"))
        bb = raw["blackbox"].data if ok("blackbox") else {}
        c["blackbox_live"] = (not bb.get("frozen", False), bb.get("frozen"))
        return c

    def settle(self, raw, checks):
        """Re-reads the sources of the failed settling checks every SETTLE_STEP_S until each passes or its SETTLE_S runs out.
        Updates raw and checks in place; {check: {"ms", "value"}} for the ones that settled (value: what it was)."""
        d, t0, out = self.dev, self.dev.clock(), {}
        pending = [k for k, v in checks.items() if not v[0] and k in SETTLE_S]
        while pending:
            live = [k for k in pending if d.clock() - t0 < SETTLE_S[k]]
            if not live:
                break
            d.sleep(SETTLE_STEP_S)
            for src in sorted({SETTLE_SRC[k] for k in live}):
                raw[src] = self.read_one(src)
            new = self.judge(raw)
            ms_ = round((d.clock() - t0) * 1000)
            for k in live:
                if new[k][0]:
                    out[k] = {"ms": ms_, "value": checks[k][1]}
                    checks[k] = new[k]
            pending = [k for k in live if not checks[k][0]]
        return out

    def check(self, after=(0, "start"), reattach=False, recover=True):
        """The whole baseline after test `after` (i, kind): raw read, reboot check, wake a cold charger, judge, let the
        settling states settle, judge the caps in their presentation, recover once if something stayed wrong.
        reattach: the caller has just re-attached the charger cleanly (the start)."""
        d = self.dev
        d.busy_seen.clear()
        raw = self.read()
        up = raw["ping"].get("uptime_ms")
        reboot = self.uptime_check(up)
        st = raw["state"].data if raw["state"].ok else {}
        res = {"reboot": reboot, "woke": False, "reset_cause": st.get("reset_cause"), "raw_vbus_mv": st.get("vbus_mv"),
               "uptime_ms": up}
        is_cold = lambda s: not s.get("inline", False) and (s.get("vbus_mv") or 0) < VBUS_LO
        cold = is_cold(st)
        if not cold and not st.get("inline", False) and raw["pd"].ok and not raw["pd"].get("contract"):
            # soak 2026-12-24: the read right after an SCP release passed at 5.1 V, and the next trigger ran on a dark charger
            res["let_go"] = cold = is_cold(poll(d, ("state",), is_cold, LET_GO_S, SETTLE_STEP_S).data or {})
        if cold:   # a charger stays dark until the K2 asserts Rd: wake it, then read again
            poll(d, ("state",), lambda r: r.get("busy") in (None, "none"), SETTLE_S["session_idle"])   # the FC release ends first
            d.k2("pd", "attach")
            poll(d, ("state",), lambda r: (r.get("vbus_mv") or 0) >= VBUS_LO, 6)
            res["woke"] = True
            first = raw
            raw = self.read()
            raw["loop"], raw["memory"] = first["loop"], first["memory"]   # the test's figures, not the few seconds since
        checks = self.judge(raw)
        res["settled"] = self.settle(raw, checks)
        pres = presentation_of(raw)
        label = pres_label(pres)
        self.caps_list = caps_of(raw["pdos"].data) if raw["pdos"].ok else []
        caps = caps_text(self.caps_list) if self.caps_list else None
        res.update({"presentation": pres, "pres": label, "caps": caps, "reattach": bool(reattach or res["woke"])})
        cok, cval, found = self.caps.observe(after[0], after[1], label, caps, res["reattach"])
        checks["caps"] = (cok, cval)
        res["caps_findings"] = [x["text"] for x in found]
        self.label = label
        checks["no_busy"] = (not d.busy_seen, "; ".join(f"{a}: {e}" for a, e in d.busy_seen) or "none")
        checks["no_reboot"] = (reboot is None, reboot or "none")
        res["checks"] = {k: {"ok": bool(v[0]), "value": v[1]} for k, v in checks.items()}
        res["failed"] = [k for k, v in checks.items() if not v[0]]
        res["ok"] = not res["failed"]
        mem = raw["memory"].data if raw["memory"].ok else {}
        loop = loop_figures(raw["loop"].data) if raw["loop"].ok else {}
        res["numbers"] = {"psp_now": mem.get("psp_now"), "psp_low": mem.get("psp_low"), "msp_low": mem.get("msp_low"),
                          "fs_free": mem.get("fs_free"), "mem_level": mem.get("level"),
                          "loop_max_ms": loop.get("loop_max_ms"), "svc_max_ms": loop.get("svc_max_ms"),
                          "loop_over_20ms": loop.get("over_20ms"), "worst_stage": loop.get("worst_stage"),
                          "worst_stage_ms": loop.get("worst_stage_ms")}
        fixable = [k for k in res["failed"] if k not in ("caps", "inline", "no_reboot")]
        if fixable and recover and not reboot and "inline" not in res["failed"]:
            res["recovery"] = recover_idle(d)
            raw2 = self.read()
            again = self.judge(raw2)
            res["after_recovery"] = [k for k in fixable if k in again and not again[k][0]]
            res["recovered"] = not res["after_recovery"]
            # `stop` disarms a spoof: the next test starts in the presentation after the recovery, not the one found
            self.caps_list = caps_of(raw2["pdos"].data) if raw2["pdos"].ok else self.caps_list
            res["after_recovery_pres"] = self.after_recovery(pres_label(presentation_of(raw2)),
                                                             caps_text(self.caps_list) if self.caps_list else None)
            res["after_recovery_caps"] = self.caps.last[2] if self.caps.last else None
        return res

    def after_recovery(self, label, caps):
        """The recovery's own presentation change is no finding: the next comparison starts from it."""
        self.caps.restart(label, caps)
        self.label = label
        return label


def clean_reattach(dev):
    """The start's clean re-attach, so the caps reference is the source's own look at the plain cable: end any run, take a
    spoof or Ra mode left by an earlier session off, release the K2's attach (the charger goes dark), attach again. What it did."""
    st = dev.k2("state")
    if st.lock:
        raise DeviceAway(st.err)
    if st.ok and st.get("inline"):   # a sink on the bottom port: send nothing (the baseline stops the session)
        return {"inline": True, "confirmed": False}
    out = {}
    for args in (("pd-spec", "stop"), ("stop",)):
        dev.k2(*args)
    sp = dev.k2("emarker", "spoof", "status")
    if sp.ok and sp.get("active"):
        out["spoof_was_armed"] = dev.k2("emarker", "spoof", "off").rc
    rr = dev.k2("pd-reread", "--status")
    if rr.ok and rr.get("ra"):
        out["ra_was_on"] = dev.k2("pd-reread", "--ra", "off", "--no-run").rc
    out["release_rc"] = dev.k2("pd-reread", "--abort").rc
    r = poll(dev, ("state",), lambda r: (r.get("vbus_mv") or 0) < VBUS_LO, 3)
    out["dark_mv"] = r.get("vbus_mv") if r.ok else None
    out["attach_rc"] = dev.k2("pd", "attach").rc
    poll(dev, ("pdos",), lambda r: bool(r.get("pdos")), 8)
    out["release_hold_rc"] = dev.k2("pd", "release").rc   # `pd attach` holds the contract for the user: hand it back
    # the reference is only clean when the charger really went dark and came back
    out["confirmed"] = out["dark_mv"] is not None and out["dark_mv"] < VBUS_LO and out["attach_rc"] == 0
    return out


def recover_idle(dev):
    """Back to idle: end a PD Spec run, `stop` (test, fc, contract, spoof), fc reset, transcap disarm, release. The replies."""
    out = {}
    for name, args in (("pd-spec stop", ("pd-spec", "stop")), ("stop", ("stop",)), ("fc reset", ("fc", "reset")),
                       ("transcap disarm", ("transcap", "disarm")), ("pd release", ("pd", "release"))):
        r = dev.k2(*args)
        out[name] = r.rc
    dev.sleep(1.5)
    return out


# ---- the tests: each returns {"verdict", "items" (compared with the reference run), "nums", "info"} ----

def _vbus(dev):
    r = dev.k2("state")
    return r.get("vbus_mv") if r.ok else None


def _release_5v(dev, how=("pd", "release")):
    dev.k2(*how)
    r = poll(dev, ("state",), lambda r: (r.get("vbus_mv") or 99999) <= VBUS_HI, 8)
    return r.get("vbus_mv") if r.ok else None


def refusal_reason(text):
    """The reason of a refusal, without the "refused: " prefixes and the explanation in brackets: "PD or load active"."""
    t = (text or "").strip()
    while t.lower().startswith("refused:"):
        t = t[len("refused:"):].strip()
    return t.split(" (")[0].strip() or "no reason given"


def refused(text):
    return "refused: " + refusal_reason(text)


def verdict_text(v):
    """A verdict for the tables: a refusal as "refused: <reason>" (older recordings doubled the prefix and cut the text)."""
    return refused(v) if str(v or "").startswith("refused") else v


def spec_block(rep):
    """The status block of a `pd-spec status` reply: k2_remote --json wraps it as {"pdspec": {...}}, unlike the other status reads."""
    d = rep.data if isinstance(rep.data, dict) else {}
    return d.get("pdspec", d)


def tol_mv(target):
    return max(250, target * 5 // 100)


def t_ct(dev, p, d, a):
    wait = {"light": 300, "medium": 600, "deep": 1800}[p["level"]]
    before = dev.k2("charger-test", "status").get("run_id")
    rc = dev.tool("ct_start.py", ["--units", ",".join(p["units"]), "--level", p["level"], "--cable", "off", "--wait", wait],
                  wait + 120, os.path.join(d, "ct.log"))
    info = {"ct_start_exit": rc}
    if rc in (2, 124):   # ct_start gave up waiting: the run may still go on
        dev.k2("stop")
        info["stopped_after_timeout"] = True
    res = dev.k2("charger-test", "results", timeout=60)
    items, nums = {}, {}
    if not res.ok:
        return {"verdict": f"ct_start exit {rc}, no results", "items": {f"ct:{p['level']}:run": f"exit {rc}"}, "nums": nums, "info": info}
    r = res.data
    if before is not None and r.get("run_id") == before:
        word = f"not started (ct_start exit {rc})"
        return {"verdict": word, "items": {f"ct:{p['level']}:run": word}, "nums": nums, "info": info}
    with open(os.path.join(d, "results.json"), "w") as f:
        json.dump(r, f, indent=1)
    seen = {}
    counts = {"pass": 0, "fail": 0, "skip": 0}
    for s in r.get("steps", []):
        g = s.get("group", "?")
        seen[g] = seen.get(g, 0) + 1
        key = f"ct:{p['level']}:{g}:{seen[g]}:{s.get('protocol')}:{s.get('target_mv')}"
        word = s.get("result", "?")
        counts[word] = counts.get(word, 0) + 1
        items[key] = word if word != "skip" else f"skip ({s.get('reason')})"
        if word == "pass" and s.get("measured_mv"):
            nums[key + ":mv"] = (s["measured_mv"], tol_mv(s.get("target_mv") or 5000))
    items[f"ct:{p['level']}:end"] = f"{r.get('state')} ({r.get('reason')})"
    info.update({"run_id": r.get("run_id"), "counts": counts})
    verdict = f"{counts['pass']} pass, {counts['fail']} fail, {counts['skip']} skip · {r.get('state')}"
    return {"verdict": verdict, "items": items, "nums": nums, "info": info}


def score_band(score):
    """The PD Spec penalty score as a band (0 is ideal), so a run is compared by band, not by point. A failing check adds its weight
    x1, x5 or x10: under 10 a few light findings, from 10 one wide failure, from 30 several, from 100 many heavy ones."""
    if score is None:
        return "none"
    for hi, name in ((1, "0"), (10, "1-9"), (30, "10-29"), (100, "30-99")):
        if score < hi:
            return name
    return "100+"


def t_spec(dev, p, d, a):
    fams = ",".join(p["families"])
    out = os.path.join(d, "pdspec")
    rc = dev.tool("pd_spec.py", ["run", "--charger", "mixsoak", "--confirm", "--families", fams, "--cable", p["cable"],
                                 "--wait", 1500, "--out", out], 1700, os.path.join(d, "pd_spec.log"))
    info = {"pd_spec_exit": rc}
    if rc in (4, 124):
        dev.k2("pd-spec", "stop")
    try:
        with open(os.path.join(out, "result.json")) as f:
            r = json.load(f)["result"]
    except (OSError, ValueError, KeyError):
        return {"verdict": f"pd_spec exit {rc}, no result", "items": {f"spec:{fams}:run": f"exit {rc}"}, "nums": {}, "info": info}
    items = {f"spec:{c['key']}": ("marginal" if c.get("marginal") else c["verdict"]) + (f" ({c['skip']})" if c.get("skip") else "")
             for c in r.get("checks", [])}   # a marginal time is stored Unverified: name it
    items[f"spec:{fams}:stop"] = r.get("stop")
    items[f"spec:{fams}:band"] = score_band(r.get("score"))
    fails = sum(c.get("verdict") == "fail" for c in r.get("checks", []))
    info.update({"score": r.get("score"), "fails": fails})
    return {"verdict": f"stop {r.get('stop')}, score {r.get('score')}, {fails} fail", "items": items, "nums": {}, "info": info}


def t_attach(dev, p, d, a):
    r = dev.k2("pd", "attach")
    pdos = poll(dev, ("pdos",), lambda r: bool(r.get("pdos")), 8)
    first = caps_text(caps_of(pdos.data) if pdos.ok else [])
    # A source may announce a short list first and the full one a moment later (the UGREEN after a QC session: 6 PDOs, then 7
    # within 400 ms): judge the list it settles on, and keep the first one in info when it differed.
    dev.sleep(1.5)
    pdos = dev.k2("pdos")
    caps = caps_text(caps_of(pdos.data) if pdos.ok else []) or first
    word = "same caps" if a.get("ref_caps") is None or caps == a["ref_caps"] else "other caps"
    # `pd attach` is the wake command and holds the contract for the user by design: the test hands it back as its last step
    rel = dev.k2("pd", "release")
    held = "hold released by the test" if rel.rc == 0 else f"hold release rc {rel.rc}"
    return {"verdict": f"attach rc {r.rc}, {caps.count(':')} PDOs, {word}; {held}",
            "items": {"attach:result": r.get("result", f"rc {r.rc}"), "attach:caps": caps, "attach:release": held}, "nums": {},
            "info": {"caps": caps, "hold_released": rel.rc == 0, **({"first_caps": first} if first != caps else {})}}


def t_rescan(dev, p, d, a):
    r = dev.k2("action", "pd-rescan")
    dev.sleep(3)
    pdos = poll(dev, ("pdos",), lambda r: bool(r.get("pdos")), 8)
    caps = caps_text(caps_of(pdos.data) if pdos.ok else [])
    word = "same caps" if a.get("ref_caps") is None or caps == a["ref_caps"] else "other caps"
    why = "" if r.rc == 0 else f" ({'busy' if r.busy else 'error'})"   # Busy: the K2 log names the reason ([RESCAN] busy: ...)
    return {"verdict": f"rescan rc {r.rc}{why}, {word}", "items": {"rescan:rc": r.rc, "rescan:caps": caps}, "nums": {},
            "info": {"caps": caps, **({"refusal": r.err[:200]} if r.rc else {})}}


def t_reread(dev, p, d, a):
    r = dev.k2("pd-reread", "--mask", p["mask"], timeout=40)
    k = f"reread:{p['mask']}"
    if not r.ok:
        return {"verdict": refused(r.err), "items": {k + ":state": f"rc {r.rc}"}, "nums": {}, "info": {"refusal": r.err[:200]}}
    pdos = poll(dev, ("pdos",), lambda r: bool(r.get("pdos")), 6)
    caps = caps_text(caps_of(pdos.data) if pdos.ok else [])
    items = {k + ":state": r.get("state"), k + ":answered": ",".join(r.get("answered") or []) or "none",
             k + ":skipped": ",".join(r.get("skipped") or []) or "none",
             k + ":caps": caps}
    return {"verdict": f"{r.get('state')}, answered {items[k + ':answered']}", "items": items, "nums": {},
            "info": {"attach_failed": r.get("attach_failed"), "pdos_last": r.get("pdos_last"), "caps": caps}}


def _pd_request(dev, args, target, key):
    r = dev.k2("pd", "request", *args)
    if not r.ok and r.rc != 0:
        return {"verdict": refused(r.err), "items": {key: f"refused rc {r.rc}"}, "nums": {}, "info": {"refusal": r.err[:200]}}
    poll(dev, ("state",), lambda r: abs((r.get("vbus_mv") or 0) - target) <= tol_mv(target), 6)
    dev.sleep(0.5)
    mv = _vbus(dev)
    st = dev.k2("pd", "status")
    back = _release_5v(dev)
    reached = mv is not None and abs(mv - target) <= tol_mv(target)
    word = "reached" if reached else f"{st.get('state')}/{st.get('result')} at {mv} mV"
    items = {key: word, key + ":release": "5V" if back is not None and back <= VBUS_HI else f"{back} mV"}
    nums = {key + ":err": (mv - target, 150)} if mv is not None else {}
    return {"verdict": f"{word}, release {items[key + ':release']}", "items": items, "nums": nums,
            "info": {"vbus_mv": mv, "after_mv": back, "pd": st.data}}


def t_fixed(dev, p, d, a):
    args = [p["pos"]] + (["--confirm"] if p["mv"] > 5000 else [])
    return _pd_request(dev, args, p["mv"], f"pd:{p['pos']}")


def t_apdo(dev, p, d, a):
    args = [p["pos"], "--mv", p["mv"], "--ma", p["ma"]] + (["--confirm"] if p["mv"] > 5000 else [])
    return _pd_request(dev, args, p["mv"], f"apdo:{p['pos']}")


def t_fc(dev, p, d, a):
    v = p["volts"]
    if p["proto"] in ("qc2", "qc3") and v > QC_MAX_V:
        return {"verdict": "skip: above the QC limit", "items": {}, "nums": {}, "info": {}}
    key = f"fc:{p['proto']}" + (f":{v:g}" if p["proto"] != "qc3" else "")
    r = dev.k2("fc", "trigger", p["proto"], "--volts", v, *(["--confirm"] if v > 5 else []))
    if r.rc == 5:   # a refusal names its reason (PD contract, unsupported...): its own verdict, compared per kind (compare())
        word = refused(r.err)
        dev.k2("fc", "reset")
        return {"verdict": word, "items": {key: word}, "nums": {}, "info": {"refusal": r.err[:200]}}
    st = poll(dev, ("fc", "status"), lambda r: r.get("state") in ("active", "failed", "idle"), 20)   # a dark charger's wake is up to 8 s of it
    target = round(v * 1000)
    # VBUS still rises for a while after the trigger goes active (the source ramps): poll up to 6 s for the target band, and name a
    # short output without its number, so a run's verdict does not depend on when the status was read (the number stays in info).
    st2 = dev.k2("fc", "status")
    for _ in range(12):
        dev.sleep(0.5)
        st2 = dev.k2("fc", "status")
        mv = st2.get("vbus_mv") if st2.ok else None
        if st2.get("state") != "active" or (mv is not None and abs(mv - target) <= tol_mv(target)):
            break
    mv = st2.get("vbus_mv") if st2.ok else None
    if st2.get("state") == "active":
        word = "reached" if mv is not None and abs(mv - target) <= tol_mv(target) else "active, below the target"
    else:
        word = f"{st.get('state')}: {st.get('fail')}"
    back = _release_5v(dev, ("fc", "reset"))
    items = {key: word, key + ":release": "5V" if back is not None and back <= VBUS_HI else f"{back} mV"}
    nums = {key + ":err": (mv - target, 300)} if word == "reached" else {}
    return {"verdict": f"{word}, release {items[key + ':release']}", "items": items, "nums": nums,
            "info": {"vbus_mv": mv, "after_mv": back}}


def t_fc_scan(dev, p, d, a):
    r = dev.k2("fc", "scan", "--confirm")
    if not r.ok:
        word = refused(r.err)
        return {"verdict": word, "items": {"fcscan:start": word}, "nums": {}, "info": {"refusal": r.err[:200]}}
    # done, or refused after the start (a dark port that brought no VBUS): running ends and done never comes
    st = poll(dev, ("fc", "status"), lambda r: not (r.get("scan") or {}).get("running") and
              ((r.get("scan") or {}).get("done") or r.get("fail") not in (None, "none")), 90, 1.0)
    done = (st.get("scan") or {}).get("done")
    res = (st.get("scan") or {}).get("results", []) if done else []
    items = {f"fcscan:{x['proto']}": x["outcome"] for x in res} if done else {"fcscan:start": f"failed: {st.get('fail')}"}
    back = _release_5v(dev, ("fc", "reset"))
    items["fcscan:release"] = "5V" if back is not None and back <= VBUS_HI else f"{back} mV"
    acc = [x["proto"] for x in res if x["outcome"] == "accepted"]
    return {"verdict": f"accepted {','.join(acc) or 'none'}" if done else items["fcscan:start"], "items": items, "nums": {},
            "info": {"results": res}}


def t_cable(dev, p, d, a):
    r = dev.k2("action", "emarker", timeout=30)
    em = dev.k2("emarker")
    found = bool(em.get("valid")) if em.ok else None
    word = f"rc {r.rc}, " + ("e-marker read" if found else "no e-marker" if found is False else "no reply")
    return {"verdict": word, "items": {"cable:action": r.rc, "cable:found": found}, "nums": {},
            "info": {"vid": em.get("vid"), "stale": em.get("stale")}}


def _readout(name, args, timeout=30):
    def run(dev, p, d, a):
        r = dev.k2(*args, timeout=timeout)
        info = {}
        if r.ok:
            with open(os.path.join(d, f"{name}.json"), "w") as f:
                json.dump(r.data, f, indent=1)
            if name == "diagnose":
                info = {"state": r.get("state"), "worst": r.get("worst"), "findings": len(r.get("findings") or [])}
            elif name == "loop":
                lf = loop_figures(r.data)
                info = {k: lf.get(k) for k in ("loop_max_ms", "svc_max_ms", "over_20ms", "worst_ms", "worst_stage", "worst_stage_ms")}
            elif name == "memory":
                info = {k: r.get(k) for k in ("psp_now", "psp_low", "msp_low", "fs_free", "level")}
        word = "ok" if r.ok else f"rc {r.rc}: {r.err[:60]}"
        return {"verdict": word, "items": {f"read:{name}": "ok" if r.ok else f"rc {r.rc}"}, "nums": {}, "info": info}
    return run


def t_blackbox(dev, p, d, a):
    st = dev.k2("blackbox", "status")
    caps = dev.k2("blackbox", "captures")
    rc = dev.tool("pd_trace.py", ["dump", "--jsonl", os.path.join(d, "blackbox.jsonl")], 120, os.path.join(d, "pd_trace.log"))
    try:
        with open(os.path.join(d, "blackbox.jsonl")) as f:
            events = sum(1 for _ in f)
    except OSError:
        events = None
    items = {"read:blackbox-status": "ok" if st.ok else f"rc {st.rc}", "read:blackbox-captures": "ok" if caps.ok else f"rc {caps.rc}",
             "read:blackbox-dump": "ok" if rc == 0 else f"rc {rc}"}
    return {"verdict": f"dump rc {rc}, {events} events", "items": items, "nums": {},
            "info": {"used": st.get("used"), "events": events}}


def t_transcap(dev, p, d, a):
    arm = dev.k2("transcap", "arm")
    dev.sleep(0.5)
    trig = dev.k2("transcap", "trigger")
    st = poll(dev, ("transcap", "status"), lambda r: r.get("state") in ("frozen", "off"), 4)
    dis = dev.k2("transcap", "disarm")
    end = dev.k2("transcap", "status")
    word = f"{arm.get('result', f'rc {arm.rc}')} -> {st.get('state')} -> {end.get('state')}"
    items = {"transcap:arm": arm.get("result", f"rc {arm.rc}"), "transcap:frozen": st.get("state"),
             "transcap:disarm": "ok" if dis.rc == 0 else f"rc {dis.rc}", "transcap:end": end.get("state")}
    return {"verdict": word, "items": items, "nums": {}, "info": {"samples": st.get("samples"), "trigger_rc": trig.rc}}


RUNNERS = {
    "ct-light": t_ct, "ct-medium": t_ct, "ct-deep": t_ct, "pdspec-subset": t_spec, "pdspec-full": t_spec,
    "pd-attach": t_attach, "pd-rescan": t_rescan, "pd-reread": t_reread, "pd-fixed": t_fixed, "pd-apdo": t_apdo,
    "fc-trigger": t_fc, "fc-scan": t_fc_scan, "cable-read": t_cable, "read-diagnose": _readout("diagnose", ("diagnose",)),
    "read-memory": _readout("memory", ("memory",)), "read-loop": _readout("loop", ("debug", "loop")),
    "read-blackbox": t_blackbox, "transcap": t_transcap, "read-identity": _readout("identity", ("identity",)),
}


# ---- the independence verdict ----

# The parameters that change a test's outcome: runs are compared only with a reference run of the same values.
REF_PARAMS = {"ct-light": ("level", "units"), "ct-medium": ("level", "units"), "ct-deep": ("level", "units"),
              "pdspec-subset": ("families", "cable"), "pdspec-full": ("families", "cable")}
CAPS_KINDS = ("pd-attach", "pd-rescan", "pd-reread")   # items ending in ":caps": compared within one cable presentation


def ref_tag(kind, params):
    """The reference key's parameter part: "families=avs,reset cable=off"; "" for kinds whose parameters are in the items."""
    out = []
    for k in REF_PARAMS.get(kind, ()):
        v = (params or {}).get(k)
        if v is None:
            continue
        out.append(f"{k}={','.join(sorted(map(str, v))) if isinstance(v, list) else v}")
    return " ".join(out)


def compare_items(r):
    """(items, nums, refused) of one test as compare() reads them. A refusal is one item, "<kind>:start" = "refused: <reason>",
    and nothing else (a refused run is no reference for the rest); a run that started has "<kind>:start" = "ran". PD Spec
    checks not selected are left out (not executed). Caps items carry the presentation the test started in, and are left out
    while that presentation had no reference yet. With a reference key (REF_PARAMS) every item is suffixed [key]."""
    kind, verdict = r["kind"], str(r.get("verdict") or "")
    if verdict.startswith("refused"):
        return {f"{kind}:start": refused(verdict)}, {}, True
    tag = ref_tag(kind, r.get("params"))
    sfx = f" [{tag}]" if tag else ""
    info = r.get("info") or {}
    items = {}
    for k, v in (r.get("items") or {}).items():
        if kind.startswith("pdspec") and v == "skip (not selected)":
            continue
        if kind in CAPS_KINDS and k.endswith(":caps"):
            if not r.get("_ref_before", True):
                continue
            if kind != "pd-reread" and info.get("caps"):
                v = info["caps"]   # the caps themselves: older recordings hold "same/other caps" against a bad reference
            k = f"{k}@{r.get('_pres_before')}"
        items[k + sfx] = v
    nums = {k + sfx: v for k, v in (r.get("nums") or {}).items()}
    items[f"{kind}:start"] = "ran"
    return items, nums, False


def compare(records):
    """Each item of each test against its first run (the reference). Returns {"diffs": [...], "per_kind": {...},
    "suspects": [...]} where a suspect is an item whose differing runs all followed a predecessor kind that none of its
    matching runs followed. A "<kind>:start" item counts as compared only when a refusal is on either side."""
    ref, diffs, per_item = {}, [], {}
    per_kind = {}
    for r in records:
        k = r["kind"]
        pred = r.get("predecessor") or "start"
        pk = per_kind.setdefault(k, {"runs": 0, "compared": 0, "differ": 0, "refused": 0, "by_pred": {}})
        pk["runs"] += 1
        bp = pk["by_pred"].setdefault(pred, {"runs": 0, "differ": 0, "refused": 0})
        bp["runs"] += 1
        items, nums, was_refused = compare_items(r)
        if was_refused:
            pk["refused"] += 1
            bp["refused"] += 1
        changed, compared = [], False
        for key, val in items.items():
            if key not in ref:
                ref[key] = (val, r["i"], None)
                per_item.setdefault(key, {"same": set(), "differ": set()})
                continue
            if not key.endswith(":start") or "refused" in str(val) + str(ref[key][0]):
                compared = True
            if val != ref[key][0]:
                changed.append({"item": key, "ref": ref[key][0], "ref_test": ref[key][1], "now": val})
                per_item[key]["differ"].add(pred)
            else:
                per_item[key]["same"].add(pred)
        for key, (val, tol) in nums.items():
            if key not in ref:
                ref[key] = (val, r["i"], tol)
                per_item.setdefault(key, {"same": set(), "differ": set()})
                continue
            compared = True
            if abs(val - ref[key][0]) > tol:
                changed.append({"item": key, "ref": ref[key][0], "ref_test": ref[key][1], "now": val, "tol": tol})
                per_item[key]["differ"].add(pred)
            else:
                per_item[key]["same"].add(pred)
        if compared:
            pk["compared"] += 1
        if changed:
            pk["differ"] += 1
            bp["differ"] += 1
            for c in changed:
                diffs.append({"i": r["i"], "kind": k, "predecessor": pred, **c})
    suspects = []
    for key, s in per_item.items():
        only = s["differ"] - s["same"]
        if s["differ"] and only == s["differ"]:
            suspects.append({"item": key, "predecessors": sorted(only), "matching_after": sorted(s["same"])})
    return {"diffs": diffs, "per_kind": per_kind, "suspects": sorted(suspects, key=lambda x: x["item"])}


def derive(records):
    """Re-judges every baseline from its recorded values, so `report` gives the same verdicts for an old recording:
    the caps through CapsRef (per presentation; "not recorded" before the field existed, the woken charger standing for the
    clean re-attach), and the settling states. Returns (records with the baselines re-judged and _pres_before /
    _ref_before set on each test, caps and presentation findings, settled states)."""
    caps_ref, out, findings, settled = CapsRef(), [], [], []
    label, has_ref = None, False
    for r in records:
        if r.get("type") not in ("baseline0", "test"):
            out.append(r)
            continue
        r = dict(r, _pres_before=label, _ref_before=has_ref)
        b = dict(r.get("baseline") or {})
        if not b:
            out.append(r)
            continue
        i, kind = r.get("i", 0), r.get("kind", "start")
        checks = {k: dict(v) for k, v in (b.get("checks") or {}).items()}
        label = b.get("pres") or pres_label(b.get("presentation"))
        caps = b["caps"] if "caps" in b else (checks.get("caps") or {}).get("value")
        reattach = b.get("reattach", b.get("woke", False))
        ok, val, found = caps_ref.observe(i, kind, label, caps, reattach)
        checks["caps"] = {"ok": ok, "value": val}
        findings += found
        old = "settled" not in b   # recorded before the settle poll: the recovery (stop, release) came first
        after = set(b.get("after_recovery") or [])
        for k, v in (b.get("settled") or {}).items():
            settled.append({"i": i, "kind": kind, "check": k, "value": v.get("value"), "ms": v.get("ms")})
        if old and "recovery" in b:
            for k in [k for k, v in checks.items() if not v["ok"] and k in SETTLE_S and k not in after]:
                settled.append({"i": i, "kind": kind, "check": k, "value": checks[k]["value"], "ms": None})
                checks[k] = {"ok": True, "value": checks[k]["value"]}
        if b.get("after_recovery_pres"):
            caps_ref.restart(b["after_recovery_pres"], b.get("after_recovery_caps"))
            label = b["after_recovery_pres"]
        b["checks"] = checks
        b["failed"] = [k for k, v in checks.items() if not v["ok"]]
        b["ok"] = not b["failed"]
        if "recovery" in b:
            b["recovered"] = not [k for k in b["failed"] if k in after]
        r["baseline"] = b
        has_ref = caps_ref.ref_for(label) is not None
        out.append(r)
    return out, findings, settled, caps_ref.traits()


def summary_md(head, records):
    """summary.md from the header facts and the JSONL records (re-judged by derive())."""
    records, cfind, settled, traits = derive(records)
    tests = [r for r in records if r.get("type") == "test"]
    bases = [r for r in records if r.get("type") == "baseline0"]
    cmp_ = compare(tests)
    out = [f"# Mixed soak {head.get('started', '')}", "",
           f"- firmware {head.get('fw')}, seed {head.get('seed')}, charger caps {head.get('caps')}",
           f"- tests run {len(tests)} of {head.get('planned')}; ended: {head.get('ended', 'unknown')}",
           "- start: " + (("clean re-attach confirmed" if head["start_clean"].get("confirmed") else
                            "re-attach not confirmed (no caps reference until a cold charger is woken)") + " ("
                           + ", ".join(f"{k} {v}" for k, v in head["start_clean"].items() if k != "confirmed") + ")"
                           if head.get("start_clean") else "no clean re-attach recorded (a recording before it)"),
           f"- command: `{head.get('command', '')}`"]
    if "cable_choice" in head:   # recorded since the restore; older recordings have neither line
        out.append("- " + ct_start.keep_cable_text(head.get("cable")))
    out.append("")
    reboots = [r for r in tests if (r.get("baseline") or {}).get("reboot")]
    out += ["## Reboots", ""] + ([f"- after test {r['i']} {r['kind']} ({params_text(r['params'])}): {r['baseline']['reboot']}"
                                  for r in reboots] or ["none"]) + [""]
    out += ["## Baseline failures (state a test left behind)", "",
            f"A settling state (session busy, VBUS, contract, sink, FC, survey, tool states) is polled every {SETTLE_STEP_S:g} s "
            f"for up to its settle time ({', '.join(f'{k} {v} s' for k, v in SETTLE_S.items())}); it fails only when it "
            "never settles.", ""]
    bad = [r for r in bases + tests if (r.get("baseline") or {}).get("failed")]
    if bad:
        out += ["| after test | kind | params | failed checks | values | recovered |", "|---|---|---|---|---|---|"]
        for r in bad:
            b = r["baseline"]
            vals = "; ".join(f"{k}={b['checks'][k]['value']}" for k in b["failed"])
            out.append(f"| {r.get('i', 0)} | {r.get('kind', 'start')} | {params_text(r.get('params', {}))} | {', '.join(b['failed'])} "
                       f"| {vals} | {b.get('recovered', '-')} |")
    else:
        out.append("none")
    out += ["", "### States that settled", ""]
    if settled:
        out += ["| after test | kind | check | value | settled after |", "|---|---|---|---|---|"]
        for s in settled:
            when = f"{s['ms']} ms" if s["ms"] is not None else "not recorded (old recording: cleared after the recovery)"
            out.append(f"| {s['i']} | {s['kind']} | {s['check']} | {s['value']} | {when} |")
    else:
        out.append("none")
    woke = [r for r in tests if (r.get("baseline") or {}).get("woke")]
    out += ["", f"Cold charger woken by the baseline after: " + (", ".join(sorted({r['kind'] for r in woke})) or "none")
            + " (observed, not a failure: the K2 idles without Rd)", ""]
    out += ["## Cable presentation and caps", "",
            "The caps are compared only with the reference of the same presentation (the Ra mode and the e-marker spoof) and "
            "source: taken at a clean re-attach, or at the first list asked for on a held contract (pd-reread, pd-rescan).", ""]
    labels = []
    for r in bases + tests:
        lb = (r.get("baseline") or {}).get("pres") or pres_label((r.get("baseline") or {}).get("presentation"))
        if not labels or labels[-1][0] != lb:
            labels.append((lb, r.get("i", 0)))
    out.append("- presentations: " + (", ".join(f"{lb} from test {i}" for lb, i in labels) or "none"))
    out += [f"- {x['text']}" for x in cfind] or ["- no caps or presentation change"]
    out += [f"- charger trait (presentation {lb}): Get_Source_Cap on a held contract lists {b.count(':')} PDOs, the attach "
            f"{a.count(':')} ({', '.join(caps_diff(a, b))})" for lb, a, b in traits]
    out += ["", "## Independence", "",
            "Runs are compared item by item with the first run of the same kind and outcome parameters (charger test: level and "
            "units; PD Spec: families and cable), only on the checks both ran. A refusal is its own verdict.", "",
            "| kind | runs | compared | differ | refused | by predecessor: runs/differ/refused |", "|---|---|---|---|---|---|"]
    for k, s in sorted(cmp_["per_kind"].items()):
        bp = ", ".join(f"{p} {v['runs']}/{v['differ']}/{v['refused']}" for p, v in sorted(s["by_pred"].items()))
        out.append(f"| {k} | {s['runs']} | {s['compared']} | {s['differ']} | {s['refused']} | {bp} |")
    allref = sorted(k for k, s in cmp_["per_kind"].items() if s["refused"] and s["refused"] == s["runs"])
    once = sorted(k for k, s in cmp_["per_kind"].items() if not s["compared"] and k not in allref)
    out += ["", "Ran once or nothing to compare (not proven independent): " + (", ".join(once) or "none"),
            "Refused in every run (predecessor-dependent: never ran): " + (", ".join(allref) or "none"), ""]
    refs = [r for r in tests if str(r.get("verdict") or "").startswith("refused")]
    out += ["### Refusals", ""] + ([f"- test {r['i']} {r['kind']} after {r.get('predecessor')}: {refused(r['verdict'])}"
                                    for r in refs] or ["none"]) + [""]
    out += ["### Differences from the reference run, by predecessor", ""]
    if cmp_["diffs"]:
        byp = {}
        for x in cmp_["diffs"]:
            byp.setdefault(x["predecessor"], []).append(x)
        for p in sorted(byp):
            out.append(f"- after **{p}**:")
            for x in byp[p]:
                out.append(f"  - test {x['i']} {x['kind']}: `{x['item']}` {x['ref']} (test {x['ref_test']}) -> {x['now']}")
    else:
        out.append("none")
    out += ["", "### Items whose changes follow one predecessor kind only", ""]
    out += [f"- `{s['item']}`: differs after {', '.join(s['predecessors'])}; matches after {', '.join(s['matching_after']) or 'nothing'}"
            for s in cmp_["suspects"]] or ["none"]
    out += ["", "## Resources", ""]
    lows = [(r["i"], r["kind"], (r.get("baseline") or {}).get("numbers", {}).get("psp_low")) for r in tests]
    lows = [x for x in lows if x[2] is not None]
    if lows:
        drops, prev = [], None
        for i, k, v in lows:
            if prev is not None and v < prev:
                drops.append(f"{prev} -> {v} B after test {i} {k}")
            prev = v
        out.append(f"- stack low-water: {lows[0][2]} B at the first baseline, {min(x[2] for x in lows)} B lowest; drops: "
                   + ("; ".join(drops) or "none"))
    loops = []
    for r in tests:
        n = (r.get("baseline") or {}).get("numbers", {})
        if n.get("loop_max_ms") is not None:
            stage = f", worst stage {n['worst_stage']} {n.get('worst_stage_ms')} ms" if n.get("worst_stage") else ""
            loops.append((n["loop_max_ms"], r["i"], r["kind"], n.get("loop_over_20ms"), stage))
    loops = sorted(loops, key=lambda x: (x[0], x[1]))[-5:]
    out.append("- longest main-loop gap per test (debug loop, reset per baseline), top 5: "
               + (", ".join(f"{ms} ms in test {i} {k} ({o} over 20 ms{st})" for ms, i, k, o, st in reversed(loops))
                  or "not recorded (no baseline holds loop figures)"))
    badlog = [r for r in tests if r.get("bad_log")]
    out += ["", "## Log lines with fault words", ""] + ([f"- test {r['i']} {r['kind']}: {r['bad_log'][0]}" for r in badlog] or ["none"])
    out += ["", "## Tests", "", "| # | kind | params | predecessor | s | verdict | baseline |", "|---|---|---|---|---|---|---|"]
    for r in tests:
        b = r.get("baseline") or {}
        out.append(f"| {r['i']} | {r['kind']} | {params_text(r['params'])} | {r.get('predecessor')} | {r.get('duration_s')} "
                   f"| {verdict_text(r.get('verdict'))} | {'ok' if b.get('ok') else ','.join(b.get('failed', [])) or '-'} |")
    return "\n".join(out) + "\n"


# ---- the session ----

REC_LINE = re.compile(r"^\s*\d+\s+\S*python[\d.]*\s+(-\S+\s+)*\S*k2_stream\.py\s+record\b")


def recorders_on_this_k2(pgrep_out, port=None):
    """The pgrep lines of k2_stream recorders that may hold this K2's stream, one string ("" = none). With a K2 selected a
    recorder whose command line names another K2 (--k2 <port or serial>) is not in the way; one that names none, or one
    that cannot be found, might be on any K2."""
    port = port or k2_select.current()
    # Only a Python process running the recorder counts: a shell whose command line quotes "k2_stream.py record" (a launcher
    # that starts two soaks, a ps | grep) is not one, and once made two soaks on two K2s each skip their own (2026-12-20).
    lines = [x for x in pgrep_out.strip().splitlines() if REC_LINE.match(x)]
    def another(line):
        m = re.search(r"--k2[ =](\S+)", line)
        try:
            return bool(m) and (m[1] if k2_select.is_port(m[1]) else k2_select.find(m[1])["port"]) != port
        except k2_select.K2SelectError:
            return False

    if port:
        lines = [x for x in lines if not another(x)]
    return lines[0] if lines else ""


class Session:
    def __init__(self, dev, a, out):
        self.dev, self.a, self.out = dev, a, out
        self.jsonl = os.path.join(out, "mixsoak.jsonl")
        self.rec = None
        self.stop_reason = None

    def log_lines(self):
        try:
            with open(os.path.join(self.out, "stream", "log.jsonl")) as f:
                return f.readlines()
        except OSError:
            return []

    def write(self, obj):
        with open(self.jsonl, "a") as f:
            f.write(json.dumps(obj, default=str) + "\n")

    def start_recorder(self):
        if self.a.no_record:
            return
        other = recorders_on_this_k2(subprocess.run(["pgrep", "-af", "k2_stream.py record"], capture_output=True, text=True).stdout)
        if other:   # a second recorder would stop the first one's stream (k2_stream sends stream off before its start)
            print(f"warning: a k2_stream recorder already runs ({other.splitlines()[0][:120]}): not starting another; "
                  "no per-test log lines this session", file=sys.stderr, flush=True)
            return
        self.rec = subprocess.Popen([PY, os.path.join(ROOT, "tools", "k2_stream.py"), "record", *k2_select.child_args(), "--out",
                                     os.path.join(self.out, "stream"), "--kinds", "log,run", "--quiet"],
                                    stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT, cwd=ROOT)
        time.sleep(2.5)
        if self.rec.poll() is not None:   # the CDC stream takes one recorder: another session's is running
            print(f"warning: k2_stream record ended at once (exit {self.rec.returncode}): another recorder holds the stream? "
                  "No per-test log lines this session", file=sys.stderr, flush=True)
            self.rec = None

    def stop_recorder(self):
        if self.rec:
            self.rec.send_signal(signal.SIGTERM)
            try:
                self.rec.wait(timeout=10)
            except subprocess.TimeoutExpired:
                self.rec.kill()

    def cleanup(self):
        """Leave the K2 idle: end a PD Spec run, stop, then release; the VBUS after."""
        d = self.dev
        for args in (("pd-spec", "stop"), ("stop",), ("pd", "release")):
            d.k2(*args)
        d.sleep(1.5)
        return _vbus(d)

    def run(self, plan, base, head):
        a, dev = self.a, self.dev
        t_end = dev.clock() + a.hours * 3600 if a.hours else None
        pred = "start"
        for t in plan:
            if t_end is not None and dev.clock() >= t_end:
                self.stop_reason = "time budget reached"
                break
            d = os.path.join(self.out, "tests", f"{t['i']:03d}-{t['kind']}")
            os.makedirs(d, exist_ok=True)
            n0 = len(self.log_lines())
            t0 = dev.clock()
            try:
                res = RUNNERS[t["kind"]](dev, t["params"], d, {"ref_caps": base.ref_caps(t["kind"])})
            except DeviceAway:
                raise
            except Exception as e:   # a tool bug must not end a long soak: record it as the verdict
                res = {"verdict": f"tool error: {type(e).__name__}: {e}", "items": {f"{t['kind']}:tool": "error"}, "nums": {},
                       "info": {}}
            dur = round(dev.clock() - t0, 1)
            b = base.check(after=(t["i"], t["kind"]))
            lines = self.log_lines()[n0:]
            bad = [json.loads(x).get("text", "")[:160] for x in lines if any(w in x for w in BAD_WORDS)]
            rec = {"type": "test", "i": t["i"], "kind": t["kind"], "params": t["params"], "predecessor": pred,
                   "duration_s": dur, "verdict": res["verdict"], "items": res["items"],
                   "nums": {k: list(v) for k, v in res["nums"].items()}, "info": res["info"], "baseline": b,
                   "log_lines": [n0, n0 + len(lines)], "bad_log": bad}
            self.write(rec)
            flag = "ok" if b["ok"] else "BASELINE " + ",".join(b["failed"]) + (" (recovered)" if b.get("recovered") else "")
            flag += "".join(f" | settled {k} {v['ms']} ms" for k, v in b["settled"].items())
            flag += "".join(f" | {x}" for x in b["caps_findings"])
            print(f"{t['i']:4d} {t['kind']:<14} {dur:6.1f}s  {res['verdict'][:70]}  | {flag}", flush=True)
            pred = t["kind"]
            if b.get("reboot") and not a.keep_going:
                self.stop_reason = f"reboot after test {t['i']} {t['kind']}: {b['reboot']}"
                print("REBOOT: stopping; investigate " + d, flush=True)
                break
            if (b["checks"].get("inline") or {}).get("ok") is False:
                self.stop_reason = f"inline after test {t['i']}: something is on the bottom port"
                break
        else:
            self.stop_reason = "plan done"


def read_records(path):
    out = []
    try:
        with open(path) as f:
            for line in f:
                try:
                    out.append(json.loads(line))
                except json.JSONDecodeError:
                    pass
    except OSError:
        pass
    return out


def write_summary(out):
    recs = read_records(os.path.join(out, "mixsoak.jsonl"))
    head = next((r for r in recs if r.get("type") == "head"), {})
    end = next((r for r in reversed(recs) if r.get("type") == "end"), {})
    head = {**head, "ended": end.get("reason", "unknown (no end record)"), "cable": end.get("cable")}
    with open(os.path.join(out, "summary.md"), "w") as f:
        f.write(summary_md(head, recs))
    return os.path.join(out, "summary.md")


def parse_args(argv):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0], formatter_class=argparse.RawDescriptionHelpFormatter,
                                 epilog=__doc__.split("\n", 2)[2])
    if argv and argv[0] == "report":
        rp = argparse.ArgumentParser(prog="k2_mixsoak.py report")
        rp.add_argument("dir")
        a = rp.parse_args(argv[1:])
        a.report = True
        return a
    ap.add_argument("--out", required=True, help="output directory (absolute path, e.g. <main checkout>/runs/mixsoak-1)")
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--hours", type=float, help="run for this long (the plan is sized from per-kind estimates)")
    g.add_argument("--count", type=int, help="run this many tests")
    ap.add_argument("--seed", type=int, default=None, help="random seed (printed; the same seed and charger replay the plan)")
    ap.add_argument("--long", action="store_true", help="add the Deep charger test and the full PD Spec run")
    ap.add_argument("--kinds", help="only these kinds (comma list): " + ",".join(KINDS))
    ap.add_argument("--exclude", default="", help="leave these kinds out (comma list)")
    ap.add_argument("--variants", type=int, default=3,
                    help="fixed variants per parameterised kind (charger-test unit subsets "
                    "per level, PD Spec family subsets; APDO voltages: N+1 each), drawn from the seed; 0 = every draw fresh "
                    "(default 3)")
    ap.add_argument("--keep-going", action="store_true", help="do not stop at a reboot")
    ap.add_argument("--no-record", action="store_true", help="do not start the session's k2_stream recorder")
    ap.add_argument("--plan-only", action="store_true", help="read the caps, print the plan, run nothing")
    k2_select.add_argument(ap)      # also passed to every child tool and the recorder, and exported as K2_DEVICE
    a = ap.parse_args(argv)
    a.report = False
    if not os.path.isabs(a.out):
        ap.error("--out must be an absolute path (worktrees are removed after merge; use the main checkout's runs/)")
    bad = [k for k in (a.kinds.split(",") if a.kinds else []) + [x for x in a.exclude.split(",") if x] if k not in KINDS]
    if bad:
        ap.error("unknown kind(s): " + ",".join(bad))
    return a


def command_args(argv):
    """argv for the head record with --out cut to its base name (runs/ is local: no paths in recorded files)."""
    out = list(argv)
    for i, x in enumerate(out):
        if x == "--out" and i + 1 < len(out):
            out[i + 1] = os.path.basename(out[i + 1].rstrip("/"))
        elif x.startswith("--out="):
            out[i] = "--out=" + os.path.basename(x[6:].rstrip("/"))
    return out


def main(argv=None, dev=None):
    argv = sys.argv[1:] if argv is None else argv
    a = parse_args(argv)
    if a.report:
        print(write_summary(a.dir))
        return 0
    if dev is None:      # the real device: pin the K2 before the first child starts (a test's fake Device needs none)
        rc = k2_select.apply_cli(a, "k2_mixsoak")
        if rc:
            return rc
    dev = dev or Device()
    os.makedirs(a.out, exist_ok=True)
    ping = dev.k2("ping")
    if not ping.ok:
        print(f"no K2 answering ping: {ping.err}", file=sys.stderr)
        return 2
    set_ceiling(ping.get("monitor"))
    s = Session(dev, a, a.out)
    # the ct runs pass --cable off and the device remembers it: the choice found here is put back at the end
    keep = ct_start.KeepCable(lambda: (lambda r: ct_start.cable_words(r.data) if r.ok and "choice" in (r.data or {}) else None)(
        dev.k2("charger-cable")), lambda w: dev.k2("charger-cable", w).ok)
    seed = a.seed if a.seed is not None else random.randrange(1 << 30)
    base = Baseline(dev)

    def on_term(signum, frame):
        raise KeyboardInterrupt
    old = signal.signal(signal.SIGTERM, on_term)
    if not a.plan_only:
        s.start_recorder()
    try:
        if not a.plan_only:
            keep.start()
        start_clean = {} if a.plan_only else clean_reattach(dev)
        b0 = base.check(reattach=bool(start_clean.get("confirmed")))
        caps = base.caps_list
        plan, skip = make_plan(seed, caps, a.count, a.hours, a.long, a.kinds.split(",") if a.kinds else None,
                               [x for x in a.exclude.split(",") if x], a.variants)
        text = plan_text(plan, seed, caps, skip)
        print(f"# mixsoak fw {ping.get('version')}\n{text}", flush=True)
        with open(os.path.join(a.out, "plan.txt"), "w") as f:
            f.write(f"fw {ping.get('version')}\n{text}\n")
        if a.plan_only:
            return 0
        s.write({"type": "head", "started": time.strftime("%Y-%m-%d %H:%M"), "fw": ping.get("version"), "seed": seed, "k2": k2_select.current(),
                 "caps": caps_text(caps), "presentation": b0["pres"], "start_clean": start_clean, "planned": len(plan),
                 "skipped_kinds": skip,
                 "variants": a.variants, "cable_choice": keep.before,
                 "command": " ".join(["k2_mixsoak.py"] + command_args(argv))})
        s.write({"type": "baseline0", "i": 0, "kind": "start", "params": {}, "baseline": b0})
        print(f"   0 baseline        {'ok' if b0['ok'] else 'FAILED ' + ','.join(b0['failed'])}", flush=True)
        if (b0["checks"].get("inline") or {}).get("ok") is False:
            s.stop_reason = "inline at the start: something is on the bottom port"
        elif not caps:
            s.stop_reason = "no caps read from the charger"
        else:
            s.run(plan, base, {})
    except KeyboardInterrupt:
        s.stop_reason = "interrupted"
        print("\ninterrupted: stopping the K2", flush=True)
    except DeviceAway as e:
        s.stop_reason = f"K2 not reachable from the host: {e}"
    finally:
        signal.signal(signal.SIGTERM, old)
        if not a.plan_only:
            try:
                vbus = s.cleanup()
            except DeviceAway:
                vbus = None
            try:
                cable = keep.restore()
            except DeviceAway:
                cable = {"before": keep.before, "left": None, "after": None, "restored": False}
            s.stop_recorder()
            s.write({"type": "end", "reason": s.stop_reason, "vbus_after_mv": vbus, "cable": cable})
            print(ct_start.keep_cable_text(cable), flush=True)
            print(f"end: {s.stop_reason}; VBUS {vbus} mV; summary {write_summary(a.out)}", flush=True)
    return 0 if s.stop_reason in ("plan done", "time budget reached") else 1


if __name__ == "__main__":
    sys.exit(main())
