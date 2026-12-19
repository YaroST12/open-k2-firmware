#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Start a full charger-test run from the UI and wait for it: preflight (VBUS >= 4.5 V or no sink inline: START presents Rd; PD caps rescanned),
Algorithms -> restore all selected -> Next (Spoof cable) -> Next (Review, START on top) -> OK (opens the confirmation window,
nothing is touched) -> OK (confirms: Ra guard, identity, then Rd as the last stage) -> the "waiting" stage (the K2 stays
responsive) -> the run starts by itself, then the run id must go up. The presses follow the stage, they are never
blind: OK in "waiting" would cancel the START. When the Ra guard refuses the chosen identity ("refuse": the plug
carries a cable, not a charger, or the port pulses VBUS like a USB-A port) the refusal is cancelled and the exit code is 6. When the run id stays 0 the START
preflight refused: its reason (the K2's "[TEST] preflight refused" log line, read from the USB log on the same HID
link) is printed with the run id, exit code 5. A summary is never printed for a run
that did not start. Then polls `charger-test status`
until the run ends (done, stopped, unsafe...) and prints `charger-test summary`. Run `k2_remote.py action pd-rescan` first:
a run with 0 PDOs is invalid.

    python3 tools/ct_start.py [--wait 300] [--level light|medium|deep] [--units qc2,qc3,pd] [--cable off|builtin|builtin:N|saved:N]

--level sets the run's thoroughness (`charger-level`, sent before every START: the device keeps the last choice): light
records what the charger advertises and asks for nothing above 5 V, medium (the default) is the full run without deep
sweeps, deep adds the PPS and AVS deep sweeps and the PD spec section (a build with the PD spec engine; the summary lists its
verdicts, nothing is asked above what the charger advertises). Medium and deep also run the OPPO test's guarded SuperVOOC
trigger (the ceiling stage, after a detected VOOC family; light stops at the detection; ct_start sends --svooc-cap, else on at
deep; usb-a is a no-op, the stage runs as on). --avs-sweep without --level means deep;
--sweep / --no-sweep override the level's PPS sweep for this run, --scp-sweep / --no-scp-sweep the SCP sweep's. --sweep-depth 200|100|phone|20 (mV, `charger-sweep-depth`) sets the
sweep step (Settings > Sweep step), sent right after the level. The summary ends with the VOOC family's ident and, on a
deep run, the ceiling stage's words.

--units sends the unit list (names and order) with `charger-units` before START: only those test units run, in that
order, each one detach -> attach -> rows -> detach. Without it the full default order runs: vendor modes (FCP, SCP, AFC, VOOC...), PD, then QC/UFCS.
--cable picks the Spoof cable step's identity (`charger-cable`): off (no spoof, no Ra), builtin
(the built-in EPR 50 V / 5 A cable), builtin:<id|name> (1 epr-50v, 2 xiaomi-6a (older name cuktech-6a), 4 oneplus; 3 is the retired oneplus-mag, read as 4: the list's
captured-cable rows) or saved:<library id>. Any identity arms that spoof and runs in Ra mode (PC13 high,
Rd on CC2 alone) until the run ends. Without --cable the device's own choice runs: the EPR spoof (builtin) on a K2 where nobody
picked another, so a charger whose PDO 1 has the EPR bit gets its EPR and AVS levels tested; the choice is read back and printed
before START, and it is whatever was picked last on the device (a remembered off prints a WARNING). --cable serves this run
only: the device's choice is read first, the given one is sent before START, and the read one is put back when ct_start ends
(a run still going at the end of --wait refuses the write: a WARNING says the choice was not restored).
A charger that is not on the plug directly (a cable in between) is refused by the Ra guard (exit 6) for any identity but off; so is
a USB-A port that pulses VBUS with no sink (its A-to-C cable has no e-marker to spoof).
A charger whose PDO list differs from its card's last run stops at the K2's "List changed" warning; the warning is printed to stderr and
the tool presses Start anyway (the result joins the card as another list). Cancel the run from the K2 (BACK) to decline.
"""
import argparse
import sys
import time
from argparse import Namespace
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import charger_summary
import k2_lock
import k2_select
import k2_remote as kr
import logdb
from ui_walk import START_ROW, Walk

MIN_VBUS_MV = 4500
START_WAIT_S = 45.0     # the K2's own wait is <= ~21 s (VBUS 5-10 s, caps 2 s, one Rd re-present), plus the presses
VBUS_WAIT_S = 5.0       # the wait for VBUS to come up on a dark port before START presents Rd: a sleeping source
                        # answers 1.1-1.7 s after a steady Rd (pattern slow-rp-wake) - the idle Wake sleeping port
                        # hold or an already-awake port - so the wait covers that plus margin
# The standby-signature window of an open CC reading, the same bounds as pd::kStandbyOpenMv / kStandbyOpenHiMv
# (include/k2/pd/pd_rdseek.hpp): at/above the top an open Rp / VCONN reads the 3.3 V rail, below the bottom the
# CC2 bias net (1.69 V) or an Ra.
CC_STANDBY_LO_MV, CC_STANDBY_HI_MV = 2800, 3150
MAX_PRESSES = 3         # open the confirmation, confirm; one more is slack for a press lost on the way
STARTED, REFUSED, FAILED = "started", "refused", "failed"
# The same text as raguard::kRefusalText in include/k2/pd/ra_guard.hpp (the dialog's wrapped lines say it too).
REFUSAL_TEXT = ("spoof needs the charger plugged into the K2 directly (top port); "
                "through a cable the cable itself answers")



# Every state in which the runner is no longer busy; "done" is the only success.
TERMINAL = ("done", "stopped", "unsafe", "aborted", "failed")


def preflight(link, sleep=time.sleep):
    """None when a run may start, else the refusal text. A PD charger whose caps were not read is rescanned once."""
    st = kr.cmd_state(link, None)
    if st["vbus_mv"] < MIN_VBUS_MV and st.get("inline", False):
        # Inline, a reading under the floor may be the fall of a USB-A port's auto-off cut (pattern usb-a-no-load-auto-off: a
        # healthy source, back within ~2 s, 1.0.2-137 read the first sample of one and called the source unsafe): wait for VBUS
        # before refusing, as the rescan below does.
        waited = 0.0
        while st["vbus_mv"] < MIN_VBUS_MV and waited < VBUS_WAIT_S:
            sleep(0.5)
            waited += 0.5
            st = kr.cmd_state(link, None)
    if st["vbus_mv"] < MIN_VBUS_MV and not st.get("inline", False):
        # A charger alone on the bottom port gets no VBUS without Rd, and plain boot presents none. A sleeping
        # source (pattern slow-rp-wake) answers 1.1-1.7 s after a steady Rd, so wait for VBUS to come up on its
        # own first (the idle Wake sleeping port hold may already have the Rd out); only then does START present
        # Rd and wait again.
        waited = 0.0
        while st["vbus_mv"] < MIN_VBUS_MV and waited < VBUS_WAIT_S:
            sleep(0.5)
            waited += 0.5
            st = kr.cmd_state(link, None)
        if st["vbus_mv"] < MIN_VBUS_MV:
            # The give-up line names why: a standby-signature open CC line with VBUS dark reads as a sleeping source.
            cc = max(st.get("cc1_mv", -1), st.get("cc2_mv", -1))
            if CC_STANDBY_LO_MV <= cc < CC_STANDBY_HI_MV:
                print(f"note: VBUS is {st['vbus_mv'] / 1000:.2f} V after {waited:.1f} s and CC reads {cc / 1000:.2f} V open: "
                      f"the source looks asleep; START will present Rd and wait for VBUS", file=sys.stderr)
            else:
                print(f"note: VBUS is {st['vbus_mv'] / 1000:.2f} V: START will present Rd and wait for VBUS", file=sys.stderr)
            return None
        # VBUS came up while waiting: the normal checks below run on the fresh reading.
    if st["vbus_mv"] < MIN_VBUS_MV:
        return f"VBUS is {st['vbus_mv'] / 1000:.2f} V (< {MIN_VBUS_MV / 1000:.1f} V): no charger attached or it is not powering"
    if not st["pd_valid"]:
        kr.cmd_action(link, Namespace(name="pd-rescan"))
        sleep(3)
        st = kr.cmd_state(link, None)
        # A USB-A port with nothing drawing cuts VBUS every ~6.5 s and brings it back by itself (pattern
        # usb-a-no-load-auto-off): one reading inside a cut is not a lost source. Wait for VBUS like the START does.
        waited = 0.0
        while st["vbus_mv"] < MIN_VBUS_MV and waited < VBUS_WAIT_S:
            sleep(0.5)
            waited += 0.5
            st = kr.cmd_state(link, None)
        if st["vbus_mv"] < MIN_VBUS_MV:
            return f"VBUS dropped to {st['vbus_mv'] / 1000:.2f} V after the PD rescan"
        if not st["pd_valid"]:
            # The passive K2 presents no Rd and the rescan cycles CC without one: a source that waits for a sink's Rd stays
            # silent here and offers to the run's own Rd (Xiaomi 120W USB-A, 2026-12-17: 6 PDOs in the PD unit).
            print("note: no PD offer heard while the K2 is passive (no Rd); the run's PD units attach with Rd and ask",
                  file=sys.stderr)
    return None


def cable_words(reply):
    """The device's cable choice as --cable spells it: off, builtin:<id>, saved:<id> (charger_cable's reply)."""
    kind = reply["choice"]
    return kind if kind == "off" else f"{kind}:{reply['choice_seq']}"


def cable_identity_lines(given, now):
    """What a run says about its cable identity: the --cable given, else the device's choice (charger_cable's reply), with a
    WARNING when that is off. The device remembers a pick made on it (or by a tool that left an explicit Off behind), and a
    remembered Off strips every later run of the EPR spoof that unlocks the 5 A and EPR offers."""
    if given is not None:
        return ["cable identity: " + given]
    w = cable_words(now)
    out = [f"cable identity: {w} (the device's choice)"]
    if w == "off":
        out.append("WARNING: this run has NO cable identity (no spoof, no Ra): the device's remembered choice is off, so offers "
                   "gated on a 5 A or EPR cable stay hidden. Pass --cable builtin for the EPR spoof")
    return out


class KeepCable:
    """Puts the device's charger-test cable choice back after a tool that sets its own (--cable off per run): the device
    remembers the last choice, an explicit Off included. read() -> the choice as --cable spells it, or None; write(words) ->
    True when the device took it. start() at the beginning, restore() in a finally."""

    def __init__(self, read, write):
        self.read, self.write, self.before = read, write, None

    def start(self):
        self.before = self.read()
        return self.before

    def restore(self):
        """{"before", "left", "after", "restored"}: the choice at start(), the one the tool left, the one after the restore."""
        if self.before is None:
            return {"before": None, "left": None, "after": None, "restored": False}
        left = self.read()
        if left != self.before:
            self.write(self.before)
        after = self.read() if left != self.before else left
        return {"before": self.before, "left": left, "after": after, "restored": after == self.before}


def keep_cable_text(r):
    """One line on what KeepCable.restore() did."""
    if r is None or r["before"] is None:
        return "cable choice: not read at the start, not restored"
    if r["left"] == r["before"]:
        return f"cable choice: {r['before']}, unchanged"
    if r["restored"]:
        return f"cable choice: {r['before']} at the start, {r['left']} at the end, restored to {r['before']}"
    return (f"WARNING: cable choice NOT restored: {r['before']} at the start, {r['after'] or 'unreadable'} now "
            f"(set it with k2_remote.py charger-cable {r['before']})")


def run_id_of(link, tries=8, sleep=time.sleep):
    """The current run id, or None when the K2 stays silent (it is busy in START's Rd wait or a handshake: ask again)."""
    for _ in range(tries):
        try:
            return kr.cmd_charger_test(link, Namespace(test_cmd="status"))["run_id"]
        except (kr.RemoteTimeout, kr.FrameError):   # silent, or a short reply while the run sets up: ask again
            sleep(1)
    return None


def press_ok(link):
    kr.cmd_press(link, Namespace(button="ok", ms=0, long=False))


def press_back(link):
    kr.cmd_press(link, Namespace(button="back", ms=0, long=False))


def stage_of(link):
    """The charger-test stage name, or None when the K2 does not answer (a handshake keeps it busy for a moment)."""
    try:
        return kr.cmd_charger_test(link, Namespace(test_cmd="status"))["stage"]
    except kr.RemoteTimeout:
        return None


def drain_log(link, frames, seconds=1.0, clock=time.monotonic):
    """Read the K2's USB log text into `frames` for `seconds`: the log lines ride the same HID IN endpoint as the
    responses (ASCII frames; a response's first byte has the high bit set), so every read collects them."""
    deadline = clock() + seconds
    while clock() < deadline:
        raw = link.transport.read(200)
        if raw:
            frames.append(raw)


def last_preflight_refusal(frames):
    """The last START-refusal log line among the log frames (decoded from their msg# ids), or None.

    Every refusal the K2 logs while the START is refused counts, not only the preflight's: the
    "[TEST] preflight refused: ..." line (with the holding tool named on a busy refusal), the
    "[TEST] cable arm refused: ..." line (the identity arming refused, footer-only before 2026-11-10),
    "[TEST] START: Rd refused ..." - a run id that stays 0 is always printed with one of them (B3)."""
    text = b"".join(f for f in frames if f and f[0] < 0x80).replace(b"\x00", b"").decode("ascii", "replace")
    refused = [l for l in (logdb.decode_line(l) for l in text.splitlines())
               if l.startswith("[TEST] ") and "refused" in l]
    return refused[-1].rstrip("\n") if refused else None


def guard_refusal_text(frames, own_choice):
    """The stderr line for the Ra guard's refusal (exit 6). A pulsing USB-A port (pattern usb-a-sink-probe-pulse) logs its own
    "[TEST] spoof refused: VBUS pulses ..." line: its A-to-C cable has no e-marker, so the top-port advice does not apply."""
    tail = "; the identity was the device's own choice" if own_choice else ""
    reason = last_preflight_refusal(frames)
    if reason and "VBUS pulses" in reason:
        return f"refusing to start: {kr.CT_PULSE_REFUSAL} ({reason.removeprefix('[TEST] ')}; use --cable off){tail}"
    return f"refusing to start: {REFUSAL_TEXT} (use --cable off, or put the charger on the top port){tail}"


def start_failure_text(before, frames):
    """The stderr line for a START that left the run id unchanged: with the preflight's refusal reason from the log
    when the log carries one, the plain message otherwise."""
    reason = last_preflight_refusal(frames)
    if reason:
        return f"START did not start a run (run id still {before}): {reason}"
    return f"START did not start a run (run id still {before})"


def start_run(link, before, press=press_ok, run_id=None, stage=None, back=press_back, sleep=time.sleep,
              wait_s=START_WAIT_S):
    """Press OK on Review START and follow the stage until the run id differs from `before`.

    STARTED, REFUSED (the Ra guard: the refusal is cancelled with BACK, the K2 is left on Review, nothing armed) or FAILED.

    START is two OKs on Review. The first opens the confirmation window (the stage stays "review", nothing is touched);
    the second runs the Ra guard ("refuse" when the plug carries a cable, not a charger), arms the identity and presents
    Rd as the last stage. The K2 then sits in "waiting" while VBUS and the source's capabilities arrive (5-21 s, the main
    loop keeps running) and the run starts by itself: OK there would cancel the wait, so nothing is pressed once the
    stage has been "waiting". Review showing up again after a "waiting" means the wait ended in a refusal (footer
    message): FAILED, never a retry. A stage poll that gets no answer is skipped."""
    run_id = run_id or (lambda: run_id_of(link, tries=2, sleep=sleep))
    stage = stage or (lambda: stage_of(link))
    def safe_press():
        try:
            press(link)
        except kr.RemoteTimeout:
            pass    # the K2 answers a press at once; a lost one is repeated by the loop below
    safe_press()
    presses, waited, was_waiting, warned = 1, 0.0, False, False
    while waited < wait_s:
        sleep(0.5)
        waited += 0.5
        rid = run_id()
        if rid is not None and rid != before:
            return STARTED
        st = stage()
        if st == "refuse":
            try:
                back(link)
            except kr.RemoteTimeout:
                pass
            return REFUSED
        if st == "listwarn":   # the caps differ from the card's last list: say so, then Start anyway (the focused row)
            if not warned:
                print(kr.LIST_WARN_TEXT, file=sys.stderr)
                warned = True
            safe_press()
            continue
        if st == "waiting":
            was_waiting = True
        elif st == "review":
            if was_waiting:
                return FAILED   # the wait ended without a run: the K2 refused on its final check
            if presses < MAX_PRESSES:
                safe_press()
                presses += 1
    return FAILED


def parse_args(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    # A deep run sweeps every PPS APDO (about 0.7 s per 100 mV point: ~55 s for 3.3-11 V, ~125 s for 3.3-21 V)
    ap.add_argument("--wait", type=float, default=900)
    ap.add_argument("--level", choices=kr.TEST_LEVELS,
                    help="light: what is advertised, nothing above 5 V; medium (default): the full run, no deep sweeps; "
                         "deep: medium plus the PPS and AVS deep sweeps and the PD spec section")
    ap.add_argument("--sweep-depth", choices=kr.SWEEP_DEPTHS,
                    help="sweep step: the step of the PPS and AVS deep sweeps in mV: 200 (the device default), 100, phone (100 mV plus 20 mV points in "
                         "the 6.8-11 V and 14-19 V PPS windows), 20 (every PPS quantum); sent before START, the device keeps it")
    ap.add_argument("--path")
    k2_select.add_argument(ap)
    sweep = ap.add_mutually_exclusive_group()
    sweep.add_argument("--sweep", action="store_true",
                       help="also run the PPS deep sweep (every 100 mV across each PPS APDO, 1 A, after the APDO's own "
                            "checks; part of --level deep)")
    sweep.add_argument("--no-sweep", action="store_true",
                       help="leave the PPS deep sweep out of this run (e.g. a deep run with the AVS sweep alone)")
    scp = ap.add_mutually_exclusive_group()
    scp.add_argument("--scp-sweep", action="store_true",
                     help="also run the SCP deep sweep (the SCP adapter's listed range from 4.5 V at the sweep step, no load, after the "
                          "SCP unit's fixed rows; part of --level deep)")
    scp.add_argument("--no-scp-sweep", action="store_true", help="leave the SCP deep sweep out of this run (e.g. a deep run without it)")
    ap.add_argument("--avs-sweep", action="store_true",
                    help="also run the AVS deep sweep (every 100 mV across each AVS APDO, 1 A); alone it means --level deep")
    ap.add_argument("--svooc-cap", choices=["on", "usb-a"],
                    help="the SuperVOOC ceiling stage's mode (medium and deep runs; not with --level light): reads the 0x86 ceiling "
                         "from the protocol, never loads the charger. "
                         "usb-a is accepted and runs as on: the charger test waives nothing since the "
                         "2026-11-15 latch policy, the Review step warns about the other port instead")
    ap.add_argument("--units", default="",
                    help="run only these test units, in this order, e.g. qc2,qc3 or pd,qc2 (names: " + ", ".join(kr.TEST_UNITS) +
                         "); default = the full order: vendor modes, PD, QC/UFCS, pd-low. The PPS sweep is split at 5 V: "
                         "the part from 5 V up runs in pd, the part below 5 V in pd-low (a list without pd-low skips it)")
    ap.add_argument("--cable", default=None,
                    help="cable identity of the run: off, builtin, builtin:<id|name> (1 epr-50v, 2 xiaomi-6a, 4 oneplus) "
                         "or saved:<library id>. Default: the device's own choice (the EPR spoof until another one is picked); "
                         "it is printed before START. A given --cable serves this run only: the device's choice is put back at the end")
    a = ap.parse_args(argv)
    if a.level == "light" and (a.sweep or a.avs_sweep or a.scp_sweep):
        ap.error("--level light asks for nothing above 5 V: no deep sweep with it")
    if a.level == "light" and a.svooc_cap:
        ap.error("the OPPO test's SuperVOOC trigger runs at --level medium and deep (light stops at the detection)")
    return a


def run_level(a):
    """The level ct_start sends for this run: --level, else deep for a bare --avs-sweep, else medium (--svooc-cap alone is medium:
    the OPPO test's trigger runs from medium up)."""
    return a.level or ("deep" if a.avs_sweep else "medium")


def svooc_mode(a):
    """The SuperVOOC ceiling mode ct_start sends after the level: --svooc-cap when given, else "on" on a deep run (so an earlier
    run's usb-a waiver never carries over unasked there); None otherwise (the level decides: the stage runs from medium up, light
    stops at the detection; usb-a runs as on anyway)."""
    return a.svooc_cap or ("on" if run_level(a) == "deep" else None)


def send_level(link, level):
    """Send the run's level; None when the K2 took it, else the cause (Busy while a run is active, an unknown command on
    firmware without levels)."""
    try:
        kr.charger_level(link, level)
    except kr.RemoteError as e:
        return f"could not set the level {level}: {e}"
    return None


def pps_sweep(a):
    """The PPS deep sweep state ct_start sends after the level: True (--sweep), False (--no-sweep) or None (the level
    decides: on at deep, off at light and medium)."""
    return True if a.sweep else False if a.no_sweep else None


def scp_sweep(a):
    """The SCP deep sweep state ct_start sends after the level: True (--scp-sweep), False (--no-scp-sweep) or None (the level
    decides: on at deep, off at light and medium)."""
    return True if a.scp_sweep else False if a.no_scp_sweep else None


def main(argv=None):
    held = {}   # {"keep": KeepCable} once an explicit --cable was sent: put the device's choice back however the run ends
    try:
        return _main(argv, held)
    finally:
        keep = held.get("keep")
        if keep is not None:
            with k2_lock.hold():
                print(keep_cable_text(keep.restore()), file=sys.stderr)


def _cable_read(link):
    try:
        return cable_words(kr.charger_cable(link))
    except (kr.RemoteError, kr.RemoteTimeout, kr.FrameError):
        return None


def _cable_write(link, words):
    try:
        kr.charger_cable(link, kr.parse_cable(words))
        return True
    except (kr.RemoteError, kr.RemoteTimeout, kr.FrameError):
        return False


def _main(argv, held):
    a = parse_args(argv)
    try:
        units = kr.parse_units(a.units)
    except kr.FrameError as e:
        print(f"bad --units: {e}", file=sys.stderr)
        return 4
    try:
        cable = kr.parse_cable(a.cable) if a.cable is not None else None
    except kr.FrameError as e:
        print(f"bad --cable: {e}", file=sys.stderr)
        return 4
    if a.k2 or not a.path:
        rc = k2_select.apply_cli(a, "ct_start")
        if rc:
            return rc
    with k2_lock.hold():
        link = kr.RemoteLink(kr.open_transport(a.path), 1.0)
        link.call(kr.CMD_SET_PAGE, bytes([2]))
        w = Walk(link)
        for _ in range(3):      # leave the results screen of a finished run
            if w.where()[0] != "results":
                break
            kr.cmd_press(link, Namespace(button="back", ms=0, long=False))
            time.sleep(0.8)
        why = preflight(link)
        if why:
            print(f"refusing to start: {why}", file=sys.stderr)
            return 4
        # The wizard advances on a pick: "All tests" -> Cable, the identity in force -> Review (no Next row).
        ok = (w.to_algorithms() and w.pick_all() and w.press("ok", ("review", START_ROW)))
        if not ok:
            print("\n".join(w.log))
            print("could not reach Review START", file=sys.stderr)
            return 1
        # Sent on every start: the device keeps the last choice (Settings > Test level, the charger test settings page) until it is set
        # again. The level sets both deep sweeps; a sweep flag after it overrides that for this run.
        level = run_level(a)
        why = send_level(link, level)
        if why:
            print(why, file=sys.stderr)
            return 1
        print("level: " + level + {"light": " (what is advertised, nothing above 5 V)", "medium": " (no deep sweeps)",
                                   "deep": " (PPS and AVS deep sweeps, PD spec section)"}[level], file=sys.stderr)
        if a.sweep_depth:
            try:
                kr.charger_sweep_depth(link, a.sweep_depth)
            except kr.RemoteError as e:
                print(f"could not set the sweep step {a.sweep_depth}: {e}", file=sys.stderr)
                return 1
            print(f"sweep step: {a.sweep_depth} mV" if a.sweep_depth != "phone" else "sweep step: phone", file=sys.stderr)
        if pps_sweep(a) is not None:
            kr.charger_sweep(link, pps_sweep(a))
            print("PPS deep sweep: " + ("on (every 100 mV per PPS APDO, 1 A)" if pps_sweep(a) else "off (--no-sweep)"),
                  file=sys.stderr)
        if scp_sweep(a) is not None:
            kr.charger_scp_sweep(link, scp_sweep(a))
            print("SCP deep sweep: " + ("on (the adapter's listed range, no load)" if scp_sweep(a) else "off (--no-scp-sweep)"),
                  file=sys.stderr)
        if a.avs_sweep and level != "deep":
            kr.charger_avs_sweep(link, True)
            print("AVS deep sweep: on (every 100 mV per AVS APDO, 1 A)", file=sys.stderr)
        if svooc_mode(a):
            kr.charger_svooc_cap(link, svooc_mode(a))
            print(f"SuperVOOC ceiling stage: {svooc_mode(a)} (protocol read, no load)", file=sys.stderr)
        if units:
            try:    # the list serves the next START only; the firmware refuses it while a run is active
                kr.charger_units(link, units)
            except kr.RemoteError as e:
                print(f"could not set the unit list: {e}", file=sys.stderr)
                return 1
            print("units: " + ",".join(kr.TEST_UNITS[u] for u in units), file=sys.stderr)
        try:    # the device remembers the last choice and the press loop below takes it: an explicit --cable is set for this run
                # (the choice read here is put back by main()), without one the device's own choice is read back and printed
            if cable is not None:
                keep = KeepCable(lambda: _cable_read(link), lambda w: _cable_write(link, w))
                keep.start()
                held["keep"] = keep
            now = kr.charger_cable(link, cable)
        except kr.RemoteError as e:
            print(f"could not set the cable identity: {e}", file=sys.stderr)
            return 1
        for line in cable_identity_lines(a.cable, now):
            print(line, file=sys.stderr)
        before = run_id_of(link)
        if before is None:
            print("the K2 does not answer charger-test status", file=sys.stderr)
            return 1
        log_frames = []
        link.tap = log_frames.append   # the log text frames read during the polls (the preflight refusal among them)
        try:
            started = start_run(link, before)
        finally:
            link.tap = None
        if started == REFUSED:
            drain_log(link, log_frames, 0.5)   # the pulse refusal line may still be queued on the K2
            print(guard_refusal_text(log_frames, a.cable is None), file=sys.stderr)
            return 6
        if started != STARTED:
            drain_log(link, log_frames)   # the refusal line may still be queued on the K2
            print(start_failure_text(before, log_frames), file=sys.stderr)
            return 5
    # START is confirmed: the run proceeds by itself, so the device lock is released here instead of being
    # held for the whole run. Each poll below takes it again, for that one exchange only, so other HID
    # tools (k2_remote state, pd_trace dump, ...) can use the K2 between the polls.
    k2_lock.release()   # balance the transport's own acquire (LinuxHidTransport.__init__): lock depth 1 -> 0,
                        # so the flock is really dropped here; the HID fd stays open and usable (a vendor/WebUSB
                        # transport keeps its claimed interface, which is exclusive: other tools wait for exit)
    deadline = time.monotonic() + a.wait
    while time.monotonic() < deadline:
        with k2_lock.hold():
            try:
                st = kr.cmd_charger_test(link, Namespace(test_cmd="status"))
            except (kr.RemoteTimeout, kr.FrameError):   # busy bit-banging a handshake, or a short reply while the run sets up: ask again
                st = None
        if st is not None and st["state"] in TERMINAL:
            break
        time.sleep(1 if st is None else 2)
    else:
        print("timeout waiting for done", file=sys.stderr)
        return 2
    with k2_lock.hold():
        r = kr.cmd_charger_test(link, Namespace(test_cmd="summary", out=None))
        r.pop("_summary", None)
        r["cable_identity"] = kr.charger_cable(link)
        try:   # the run's guard byte: a one-wire cable dropped the identity mid-run (pattern ra-on-the-cable-cc)
            r["run_guard"] = kr.decode_charger_test_view(link.call(kr.CMD_CHARGER_TEST, bytes([3])).payload)["guard"]["run_guard"]
        except (kr.RemoteError, kr.RemoteTimeout, kr.FrameError):
            pass
        # the level the run ran at: the firmware's own (selection.run_level), else the one sent above
        r["level"] = (r.get("selection") or {}).get("run_level") or level
    print(charger_summary.summarize(r))
    if st["state"] != "done":
        print(f"run ended in state {st['state']}", file=sys.stderr)
        return 3
    return 0


if __name__ == "__main__":
    sys.exit(main())
