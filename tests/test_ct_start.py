# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""ct_start preflight, no device."""
import contextlib
import io
import os
import sys
import unittest
from pathlib import Path
from unittest.mock import patch

os.environ.setdefault("K2_DEVICE", "any")   # the tools must not scan the real USB bus (tools/k2_select.py)
sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import ct_start
import logdb


class Preflight(unittest.TestCase):
    def run_pf(self, states):
        it = iter(states)
        with patch.object(ct_start.kr, "cmd_state", lambda l, a: next(it)), \
             patch.object(ct_start.kr, "cmd_action", lambda l, a: None):
            return ct_start.preflight(None, sleep=lambda s: None)

    def test_low_vbus_inline_refused(self):
        # dark for the whole wait: refused, naming the last reading
        self.assertIn("4.30 V", self.run_pf([{"vbus_mv": 4300, "pd_valid": True, "inline": True}] * 20))

    def test_inline_reading_in_a_cut_waits_for_the_comeback(self):
        # a USB-A port's auto-off cut (first sample 4.3 V, dark 2 V, back at 5.1 V): not a missing charger
        fall = {"vbus_mv": 4300, "pd_valid": True, "inline": True}
        dark = {"vbus_mv": 2000, "pd_valid": True, "inline": True}
        back = {"vbus_mv": 5100, "pd_valid": True, "inline": True}
        self.assertIsNone(self.run_pf([fall, dark, dark, dark, back, back]))

    def test_low_vbus_without_sink_lets_start_present_rd(self):
        # dark the whole wait: START still presents Rd (the note says so); the wait ran VBUS_WAIT_S worth of polls
        states = [{"vbus_mv": 0, "pd_valid": False, "inline": False}] * 12
        self.assertIsNone(self.run_pf(states))

    def test_good_source_passes(self):
        self.assertIsNone(self.run_pf([{"vbus_mv": 5000, "pd_valid": True}]))

    def test_rescan_then_vbus_gone_refused(self):
        # gone for the whole wait: refused, naming the last reading
        r = self.run_pf([{"vbus_mv": 5000, "pd_valid": False}] + [{"vbus_mv": 0, "pd_valid": False}] * 20)
        self.assertIn("dropped", r)

    def test_rescan_landing_in_an_auto_off_cut_waits_for_vbus(self):
        # pattern usb-a-no-load-auto-off: a USB-A port with nothing drawing cuts VBUS every ~6.5 s (to ~3.9-4.4 V, then back
        # by itself). The one reading after the rescan landed in a cut ("VBUS dropped to 4.42 V", 1.0.0-564): the START
        # itself presents Rd and waits for VBUS, so the preflight waits for the port to come back too.
        cut = {"vbus_mv": 4420, "pd_valid": False}
        r = self.run_pf([{"vbus_mv": 5120, "pd_valid": False}, cut, cut, {"vbus_mv": 5120, "pd_valid": False}])
        self.assertIsNone(r)

    def test_no_caps_while_passive_proceeds_and_never_says_legacy_only(self):
        # Xiaomi 120W USB-A, 2026-12-17: a passive K2 presents no Rd and the rescan cycles CC without one, so a source that waits for
        # an Rd never offers here. The run's PD units then got all 6 PDOs: the note must not call the run legacy-only.
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            r = self.run_pf([{"vbus_mv": 5000, "pd_valid": False}, {"vbus_mv": 5000, "pd_valid": False}])
        self.assertIsNone(r)
        self.assertNotIn("legacy-only", err.getvalue())
        self.assertIn("PD units", err.getvalue())


class VbusWait(unittest.TestCase):
    """The VBUS wait before START presents Rd: a sleeping source (pattern slow-rp-wake) answers 1.1-1.7 s after
    a steady Rd - the idle Wake sleeping port hold or an already-awake port brings VBUS up by itself. The wait
    must cover that (+ margin), and when it gives up with VBUS still dark its note names why (a standby-signature
    open CC line = the source looks asleep)."""
    def run_pf(self, states):
        it = iter(states)
        calls = []
        def state(link, a):
            calls.append(1)
            return next(it)
        err = io.StringIO()
        with patch.object(ct_start.kr, "cmd_state", state), \
             patch.object(ct_start.kr, "cmd_action", lambda l, a: None), \
             contextlib.redirect_stderr(err):
            r = ct_start.preflight(None, sleep=lambda s: None)
        return r, len(calls), err.getvalue()

    @staticmethod
    def dark(cc1=3000, cc2=40, vbus=0):
        return {"vbus_mv": vbus, "pd_valid": False, "inline": False, "cc1_mv": cc1, "cc2_mv": cc2}

    def test_a_source_that_answers_after_1_6s_is_waited_for(self):
        up = {"vbus_mv": 5000, "pd_valid": True, "inline": False, "cc1_mv": 200, "cc2_mv": 40}
        r, calls, _ = self.run_pf([self.dark(), self.dark(), self.dark(), up])   # up after ~1.5-2.0 s of 0.5 s polls
        self.assertIsNone(r)                      # the START proceeds on the fresh, up reading
        self.assertGreaterEqual(calls, 4)         # the wait covered the 1.1-1.7 s wake, not one poll

    def test_the_wait_gives_up_naming_the_asleep_source(self):
        r, calls, err = self.run_pf([self.dark(cc1=3000) for _ in range(12)])
        self.assertIsNone(r)                      # START will still present Rd and wait again
        self.assertGreaterEqual(calls, 10)        # the whole wait ran
        self.assertIn("asleep", err)              # the give-up line names why
        self.assertIn("3.00 V", err)              # the open CC reading
        self.assertIn("START", err)

    def test_a_waiting_charger_at_3_3v_is_not_called_asleep(self):
        _, _, err = self.run_pf([self.dark(cc1=3300) for _ in range(12)])
        self.assertNotIn("asleep", err)           # an open Rp reads the 3.3 V rail: outside the window

    def test_the_cc2_bias_net_is_not_called_asleep(self):
        _, _, err = self.run_pf([self.dark(cc1=40, cc2=1690) for _ in range(12)])
        self.assertNotIn("asleep", err)           # the CC2 bias net (1.69 V) is below the window


class StartRunWake(unittest.TestCase):
    def test_a_start_against_a_source_that_answers_after_1_6s_runs(self):
        # the K2's own Rd wait covers the wake (4 polls of 0.5 s = 2.0 s > 1.7 s): the run starts, no extra press
        k2 = FakeK2(wait_polls=4)
        slept = []
        r = ct_start.start_run(None, 5, press=k2.press, run_id=k2.run_id, stage=k2.stage_of, back=k2.back,
                               sleep=slept.append)
        self.assertEqual(r, ct_start.STARTED)
        self.assertEqual(k2.presses, 2)
        self.assertEqual(k2.presses_in_wait, 0)


class FakeK2:
    """The START screens as the firmware has them: Review -OK-> Review with the confirm window -OK-> (refuse | waiting |
    run); the run starts by itself when the wait ends (or, with `wait_fails`, the K2 is back on Review with a message).
    OK in `waiting` cancels the START (back to review, nothing started), as on the device. One stage poll = 0.5 s."""
    def __init__(self, wait_polls=0, refuse=False, silent=False, stuck_review=False, wait_fails=False, list_warn=False,
                 changed=0):
        self.changed = changed          # confirms the K2 refuses because the reading changed (a re-announce under the window)
        self.stage, self.run, self.wait_left = "review", 5, 0
        self.wait_polls, self.refuse, self.silent, self.stuck_review = wait_polls, refuse, silent, stuck_review
        self.wait_fails, self.list_warn = wait_fails, list_warn
        self.presses, self.presses_in_wait, self.backs, self.cancelled, self.confirm_open = 0, 0, 0, False, False

    def press(self, link):
        self.presses += 1
        if self.stage == "review" and not self.stuck_review:
            if not self.confirm_open:
                self.confirm_open = True        # the first OK: the window opens, the stage stays Review
            elif self.changed:
                self.changed, self.confirm_open = self.changed - 1, False   # "confirm refused": back on Review, nothing done
            elif self.refuse:
                self.stage, self.confirm_open = "refuse", False
            elif self.list_warn:
                self.stage, self.confirm_open = "listwarn", False
            elif self.wait_polls:
                self.stage, self.wait_left, self.confirm_open = "waiting", self.wait_polls, False
            else:
                self.stage, self.run, self.confirm_open = "running", self.run + 1, False
        elif self.stage == "listwarn":   # Start anyway is the focused row
            self.list_warn = False
            self.stage, self.run = "running", self.run + 1
        elif self.stage == "waiting":
            self.presses_in_wait += 1
            self.stage, self.cancelled = "review", True

    def back(self, link):
        self.backs += 1
        self.stage = "review"

    def stage_of(self):
        if self.silent:
            return None
        if self.stage == "waiting":
            self.wait_left -= 1
            if self.wait_left <= 0:
                if self.wait_fails:
                    self.stage = "review"
                else:
                    self.stage, self.run = "running", self.run + 1
        return self.stage

    def run_id(self):
        return None if self.silent else self.run


class StartRun(unittest.TestCase):
    def go(self, k2, **kw):
        slept = []
        r = ct_start.start_run(None, 5, press=k2.press, run_id=k2.run_id, stage=k2.stage_of, back=k2.back,
                               sleep=slept.append, **kw)
        return r, sum(slept)

    def test_two_presses_without_a_wait(self):
        k2 = FakeK2()
        r, _ = self.go(k2)
        self.assertEqual(r, ct_start.STARTED)
        self.assertEqual(k2.presses, 2)    # open the confirmation, confirm: the run starts by itself

    def test_waits_for_the_charger_without_pressing(self):
        k2 = FakeK2(wait_polls=40)         # 20 s of "waiting"
        r, slept = self.go(k2)
        self.assertEqual(r, ct_start.STARTED)
        self.assertEqual(k2.presses_in_wait, 0)    # OK there would cancel the START
        self.assertFalse(k2.cancelled)
        self.assertEqual(k2.presses, 2)            # the wait is the last stage: no third press
        self.assertGreaterEqual(slept, 20)

    def test_a_start_cancelled_in_the_wait_is_never_made_by_us(self):
        # a press that lands as the wait ends must not be the one that cancels it: only review gets presses
        k2 = FakeK2(wait_polls=3)
        self.go(k2)
        self.assertEqual(k2.presses_in_wait, 0)

    def test_a_wait_that_ends_on_review_is_a_failure_not_a_retry(self):
        k2 = FakeK2(wait_polls=3, wait_fails=True)
        r, _ = self.go(k2)
        self.assertEqual(r, ct_start.FAILED)
        self.assertEqual(k2.presses, 2)    # the refusal is the K2's answer: no new confirmation, no second Rd

    def test_a_confirm_refused_for_a_changed_reading_is_opened_again(self):
        # 2026-12-21: a Xiaomi chain re-announce landed inside the confirmation; the second window's confirm was never pressed
        k2 = FakeK2(changed=1)
        r, _ = self.go(k2)
        self.assertEqual(r, ct_start.STARTED)
        self.assertEqual(k2.presses, 4)

    def test_the_list_warning_is_printed_and_start_anyway_is_pressed(self):
        k2 = FakeK2(list_warn=True)
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            r, _ = self.go(k2)
        self.assertEqual(r, ct_start.STARTED)
        self.assertEqual(k2.backs, 0); self.assertEqual(k2.presses, 3)
        self.assertEqual(err.getvalue().count("other PDOs"), 1)
        self.assertFalse(hasattr(ct_start, "LIST_WARNED"))
        self.assertNotIn("--any-list", ct_start.parse_args([]).__dict__)

    def test_the_guard_refusal_is_reported_and_cancelled(self):
        k2 = FakeK2(refuse=True)
        r, _ = self.go(k2)
        self.assertEqual(r, ct_start.REFUSED)
        self.assertEqual(k2.backs, 1)
        self.assertEqual(k2.stage, "review")
        self.assertEqual(k2.presses, 2)    # confirmation opened and confirmed, nothing after the refusal

    def test_refusal_text_matches_the_firmware(self):
        header = (Path(__file__).resolve().parent.parent / "include" / "k2" / "pd" / "ra_guard.hpp").read_text()
        self.assertIn(ct_start.REFUSAL_TEXT, header)

    def test_gives_up_with_a_bounded_number_of_presses(self):
        k2 = FakeK2(stuck_review=True)     # a Review that never moves on
        r, slept = self.go(k2)
        self.assertEqual(r, ct_start.FAILED)
        self.assertEqual(k2.presses, ct_start.MAX_PRESSES)
        self.assertLessEqual(slept, ct_start.START_WAIT_S + 0.5)

    def test_silent_k2_is_not_a_start(self):
        k2 = FakeK2(silent=True)
        r, _ = self.go(k2)
        self.assertEqual(r, ct_start.FAILED)
        self.assertEqual(k2.presses, 1)

    def test_a_remote_error_while_the_run_goes_on_is_polled_again(self):
        # 2026-12-21: one status poll answered an error and the script ended with a traceback while the run went on
        calls = []

        def fake_ct(link, a):
            if a.test_cmd == "status":
                calls.append(1)
                if len(calls) == 1:
                    raise ct_start.kr.RemoteError(2, ct_start.kr.CMD_CHARGER_TEST)
                return {"state": "done", "run_id": 6}
            return {"state": "done", "run_id": 6, "steps": []}

        class FakeLink:
            tap = None

            def __init__(self, *a):
                pass

            def call(self, cmd, payload=b""):
                return ct_start.kr.Response(cmd, 1, 0, b"")

        class FakeTransport:
            def __init__(self, path=None, wait_sec=0.0):
                pass

            def close(self):
                pass

        class FakeWalk:
            def __init__(self, link):
                self.log = []

            def where(self):
                return ("home", 0)

            def to_start(self):
                return True

        with patch.dict(os.environ, {"K2_TRANSPORT": "hid"}), \
             patch.object(ct_start.k2_lock, "acquire", lambda *a, **k: None), \
             patch.object(ct_start.k2_lock, "release", lambda: None), \
             patch.object(ct_start.kr, "RemoteLink", FakeLink), \
             patch.object(ct_start.kr, "LinuxHidTransport", FakeTransport), \
             patch.object(ct_start, "Walk", FakeWalk), \
             patch.object(ct_start, "preflight", lambda link: None), \
             patch.object(ct_start, "run_id_of", lambda link: 5), \
             patch.object(ct_start, "start_run", lambda *a, **k: ct_start.STARTED), \
             patch.object(ct_start.kr, "cmd_charger_test", fake_ct), \
             patch.object(ct_start.kr, "charger_cable", lambda link, choice=None: {"choice": "builtin", "choice_seq": 1, "run": "off"}), \
             patch.object(ct_start.kr, "charger_level", lambda link, level: level), \
             patch.object(ct_start.charger_summary, "summarize", lambda r: "SUMMARY"), \
             patch.object(ct_start.time, "sleep", lambda s: None), \
             contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            rc = ct_start.main(["--wait", "5"])
        self.assertEqual(rc, 0)
        self.assertEqual(len(calls), 2)

    def test_press_rpc_timing_out_is_tolerated(self):
        k2 = FakeK2()
        real = k2.press
        calls = []
        def press(link):
            calls.append(1)
            real(link)
            if len(calls) == 1:
                raise ct_start.kr.RemoteTimeout("no response")
        r, _ = ct_start.start_run(None, 5, press=press, run_id=k2.run_id, stage=k2.stage_of, back=k2.back,
                                  sleep=lambda s: None), 0
        self.assertEqual(r, ct_start.STARTED)


class PreflightRefusalPrint(unittest.TestCase):
    """The START preflight's refusal must reach ct_start's output: the K2 logs it as one [TEST] line and the log text
    rides the same HID IN endpoint as the responses (tapped while the polls run), so a run id that stays 0 is printed
    together with the reason from that line."""

    def test_the_refusal_reason_is_printed_with_the_run_id(self):
        frames = [b"[TEST] preflight refused: VBUS not safe 5V (7700 mV)\n" + b"\x00" * 20]
        text = ct_start.start_failure_text(5, frames)
        self.assertIn("run id still 5", text)
        self.assertIn("VBUS not safe 5V (7700 mV)", text)

    def test_packed_log_frames_decode_to_the_reason(self):
        fmt = "[TEST] preflight refused: %s (%d mV)\n"
        ids = [k for k, v in logdb.load().items() if v == fmt]
        if not ids:
            self.skipTest("the preflight-refusal format is not in tools/logdb.json yet")
        # the wire form of that line (msg#<id> args; a %s arg is %XX-escaped, a %d arg decimal), as the K2 sends it
        frames = [(f"msg#{ids[0]} VBUS%20not%20safe%205V 7700\n").encode()]
        self.assertIn("VBUS not safe 5V (7700 mV)", ct_start.start_failure_text(5, frames))

    def test_response_frames_are_ignored(self):
        frames = [b"\xA6\x4B\x01\x01\x00" + b"\x00" * 59, b"[TEST] preflight refused: no source (0 mV)\n"]
        self.assertIn("no source (0 mV)", ct_start.start_failure_text(7, frames))

    def test_without_a_refusal_line_the_message_stays(self):
        self.assertEqual(ct_start.start_failure_text(5, [b"[TEST] start selected=1 units=2 -> none\n"]),
                         "START did not start a run (run id still 5)")
        self.assertEqual(ct_start.start_failure_text(5, []), "START did not start a run (run id still 5)")

    def test_the_wrong_voltage_phrase_line_is_printed_verbatim(self):
        # the WrongVoltage preflight refusal (a live PDO 1 contract held outside vSafe5V, pattern shared-bus-split)
        # reads "VBUS 8.5 V on a 5 V contract (shared bus)" in the log; ct_start prints that line as the reason
        frames = [b"[TEST] preflight refused: VBUS 8.5 V on a 5 V contract (shared bus)\n"]
        text = ct_start.start_failure_text(0, frames)
        self.assertIn("run id still 0", text)
        self.assertIn("VBUS 8.5 V on a 5 V contract (shared bus)", text)

    def test_a_busy_preflight_line_names_the_holding_tool(self):
        # a "tool busy" refusal names the tool that holds the line (the busy_reason footer text), not a bare "busy"
        frames = [b"[TEST] preflight refused: tool busy: PD hold: release it (5100 mV)\n"]
        text = ct_start.start_failure_text(5, frames)
        self.assertIn("run id still 5", text)
        self.assertIn("tool busy: PD hold: release it (5100 mV)", text)

    def test_a_cable_arm_refusal_line_is_printed(self):
        # the cable/Ra arming refusal (a hold or a live contract while the identity arms, e.g. a re-read's leftover)
        # is logged as its own [TEST] line; a START that leaves the run id unchanged must print it, never stay
        # silent (hardware 2026-11-10, 72c2e28: "START did not start a run" with NO reason printed)
        frames = [b"[TEST] cable arm refused: Ra refused: contract live\n"]
        text = ct_start.start_failure_text(5, frames)
        self.assertIn("run id still 5", text)
        self.assertIn("cable arm refused: Ra refused: contract live", text)

    def test_packed_cable_arm_refusal_decodes_to_the_reason(self):
        fmt = "[TEST] cable arm refused: %s\n"
        ids = [k for k, v in logdb.load().items() if v == fmt]
        if not ids:
            self.skipTest("the cable-arm-refusal format is not in tools/logdb.json yet")
        # the wire form of that line (msg#<id> args; a %s arg is %XX-escaped), as the K2 sends it
        frames = [(f"msg#{ids[0]} Ra%20refused:%20contract%20live\n").encode()]
        self.assertIn("cable arm refused: Ra refused: contract live", ct_start.start_failure_text(5, frames))

    def test_a_pulsing_usb_a_port_names_itself_on_the_guard_refusal(self):
        frames = [b"[TEST] spoof refused: VBUS pulses, a USB-A port (330 ms period)\n"]
        text = ct_start.guard_refusal_text(frames, True)
        self.assertIn("VBUS pulses, a USB-A port (330 ms period)", text)
        self.assertIn("--cable off", text)
        self.assertNotIn("top port", text)
        self.assertIn("the device's own choice", text)
        plain = ct_start.guard_refusal_text([], False)   # a cable on the plug: the guard's own words
        self.assertIn(ct_start.REFUSAL_TEXT, plain)
        self.assertIn("top port", plain)

    def test_packed_pulse_refusal_decodes(self):
        fmt = "[TEST] spoof refused: VBUS pulses, a USB-A port (%u ms period)\n"
        ids = [k for k, v in logdb.load().items() if v == fmt]
        self.assertTrue(ids, "the pulse refusal format is not in tools/logdb.json: rebuild the firmware")
        frames = [(f"msg#{ids[0]} 14A\n").encode()]   # %u rides the wire in hex
        self.assertIn("a USB-A port (330 ms period)", ct_start.guard_refusal_text(frames, False))

    def test_a_start_rd_refusal_line_is_printed(self):
        frames = [b"[TEST] START: Rd refused (sink inline)\n"]
        text = ct_start.start_failure_text(3, frames)
        self.assertIn("START: Rd refused (sink inline)", text)


class RunId(unittest.TestCase):
    def test_retries_while_the_k2_is_busy_in_start(self):
        calls = iter([ct_start.kr.RemoteTimeout("no response"), ct_start.kr.RemoteTimeout("no response"), {"run_id": 7}])
        def status(link, args):
            r = next(calls)
            if isinstance(r, Exception):
                raise r
            return r
        with patch.object(ct_start.kr, "cmd_charger_test", status):
            self.assertEqual(ct_start.run_id_of(None, sleep=lambda s: None), 7)

    def test_gives_up_with_none_when_the_k2_never_answers(self):
        def status(link, args):
            raise ct_start.kr.RemoteTimeout("no response")
        with patch.object(ct_start.kr, "cmd_charger_test", status):
            self.assertIsNone(ct_start.run_id_of(None, tries=3, sleep=lambda s: None))


class UnitsOption(unittest.TestCase):
    def test_bad_unit_name_is_refused_before_any_device_access(self):
        self.assertEqual(ct_start.main(["--units", "qc2,bogus"]), 4)

    def test_duplicate_unit_is_refused(self):
        self.assertEqual(ct_start.main(["--units", "qc2,qc2"]), 4)


class SvoocCapOption(unittest.TestCase):
    def test_only_on_and_usb_a_are_accepted(self):
        for bad in ("bogus", "off", ""):
            with self.assertRaises(SystemExit):
                ct_start.main(["--svooc-cap", bad])

    def test_svooc_cap_alone_means_medium(self):
        # the OPPO test's trigger runs from Medium up (Light stops at the detection and its ident)
        self.assertEqual(ct_start.run_level(ct_start.parse_args(["--svooc-cap", "usb-a"])), "medium")

    def test_svooc_cap_at_light_is_refused(self):
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            ct_start.parse_args(["--level", "light", "--svooc-cap", "on"])
        ct_start.parse_args(["--level", "medium", "--svooc-cap", "on"])

    def test_a_deep_run_sends_its_ceiling_mode(self):
        # sent explicitly on every deep run, so a usb-a waiver from an earlier run never carries over unasked
        self.assertEqual(ct_start.svooc_mode(ct_start.parse_args(["--level", "deep"])), "on")
        self.assertEqual(ct_start.svooc_mode(ct_start.parse_args(["--svooc-cap", "usb-a"])), "usb-a")
        self.assertIsNone(ct_start.svooc_mode(ct_start.parse_args([])))   # medium: the level turns the stage on by itself
        self.assertIsNone(ct_start.svooc_mode(ct_start.parse_args(["--level", "medium"])))
        self.assertIsNone(ct_start.svooc_mode(ct_start.parse_args(["--level", "light"])))


class LevelOption(unittest.TestCase):
    """--level light|medium|deep is sent on every start (the device keeps the last choice): Medium by default, the run
    without deep sweeps; Deep adds the QC3, UFCS and SCP sweeps. The PPS / AVS sweep flags are refused before any device
    access (PD Spec runs those sweeps since 2026-12-19), and --scp-sweep needs Deep."""

    def test_the_default_level_is_medium(self):
        self.assertEqual(ct_start.run_level(ct_start.parse_args([])), "medium")

    def test_each_level_parses(self):
        for name in ("light", "medium", "deep"):
            self.assertEqual(ct_start.run_level(ct_start.parse_args(["--level", name])), name)

    def test_an_unknown_level_is_refused(self):
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            ct_start.parse_args(["--level", "max"])

    def test_the_pd_sweep_flags_are_refused(self):
        for args in (["--avs-sweep"], ["--sweep"], ["--no-sweep"], ["--level", "deep", "--sweep"], ["--level", "deep", "--avs-sweep"]):
            err = io.StringIO()
            with contextlib.redirect_stderr(err), self.assertRaises(SystemExit):
                ct_start.parse_args(args)
            self.assertIn("pd_spec.py", err.getvalue())

    def test_scp_sweep_flags_override_the_level_at_deep(self):
        self.assertIsNone(ct_start.scp_sweep(ct_start.parse_args(["--level", "deep"])))
        self.assertIs(ct_start.scp_sweep(ct_start.parse_args(["--level", "deep", "--scp-sweep"])), True)
        self.assertIs(ct_start.scp_sweep(ct_start.parse_args(["--level", "deep", "--no-scp-sweep"])), False)
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            ct_start.parse_args(["--scp-sweep", "--no-scp-sweep"])

    def test_scp_sweep_below_deep_is_refused(self):
        for args in (["--scp-sweep"], ["--level", "medium", "--scp-sweep"], ["--level", "light", "--scp-sweep"]):
            with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                ct_start.parse_args(args)


class SetupUi:
    """The charger test's setup screens as the firmware moves them, for the walker: `old` opens on Tests and goes Tests, Cable, Review
    with START as Review's row 0; otherwise Review comes first and its rows open the pickers. `started` counts OK presses on START."""
    MASK = 0x38FFFF

    def __init__(self, old, stage=None, cursor=None, last=True):
        self.old, self.last, self.started, self.left = old, last, 0, False
        self.start = 0 if old else 3
        self.stage = stage or ("algorithms" if old else "review")
        self.cursor = cursor if cursor is not None else (0 if self.stage != "review" else self.start)
        self.mask = 0x7                       # something else was picked

    def rows(self):
        if self.stage == "review":
            return self.start + 1 + self.last
        return {"algorithms": 5 + ((1 + self.last) if self.old else 0), "custom": 7, "group": 3, "cable": 9}.get(self.stage, 2)

    def go(self, stage, cursor):
        self.stage, self.cursor = stage, cursor

    def press(self, button, long):
        if button in ("plus", "minus"):
            self.cursor = max(0, min(self.rows() - 1, self.cursor + (1 if button == "plus" else -1)))
        elif button == "back":
            to = {"group": ("custom", 0), "custom": ("algorithms", 4), "refuse": ("review", self.start), "waiting": ("review", self.start),
                  "listwarn": ("review", self.start), "cable": ("algorithms", 0) if self.old else ("review", 2),
                  "algorithms": None if self.old else ("review", 0), "review": ("cable", 1) if self.old else None}[self.stage]
            if to is None:
                self.left = True
            else:
                self.go(*to)
        elif self.stage == "algorithms" and self.cursor == 0:
            self.mask = self.MASK
            self.go("cable", 1) if self.old else self.go("review", self.start)
        elif self.stage == "algorithms" and self.cursor == 4:
            self.go("custom", 0)
        elif self.stage == "custom" and long:
            self.go("group", 0)
        elif self.stage == "cable":
            self.go("review", self.start)
        elif self.stage == "review" and self.cursor == self.start:
            self.started += 1
        elif self.stage == "review" and not self.old and self.cursor in (0, 2):
            self.go("algorithms" if self.cursor == 0 else "cable", 0)
        else:
            raise AssertionError(f"OK on {self.stage} row {self.cursor}")

    def call(self, cmd, payload=b""):         # RemoteLink.call: the view (0x0B req [3]) is all the walker reads through it
        kr = ct_start.kr
        assert (cmd, payload) == (kr.CMD_CHARGER_TEST, bytes([3]))
        fixed = bytes([kr.TEST_STAGES.index(self.stage), self.cursor, self.rows()])
        return kr.Response(cmd, 1, 0, fixed.ljust(kr.CT_VIEW_FIXED, b"\0"))


class ReviewCursor(unittest.TestCase):
    """The walker's rows are the firmware's own, and it reaches Review's START on both setup orders without an OK on START."""

    def walk(self, ui):
        import ui_walk
        walk = ui_walk.Walk(ui)
        for name, fake in (("cmd_press", lambda link, a: ui.press(a.button, a.long)),
                           ("cmd_charger_test", lambda link, a: {"stage": ui.stage, "cursor": ui.cursor,
                                                                 "selection": {"configured_mask": ui.mask}})):
            p = patch.object(ui_walk.kr, name, fake)
            p.start()
            self.addCleanup(p.stop)
        p = patch.object(ui_walk.time, "sleep", lambda s: None)
        p.start()
        self.addCleanup(p.stop)
        return walk

    def test_the_walker_expects_the_firmware_rows(self):
        import re
        import ui_walk
        src = (Path(__file__).resolve().parent.parent / "src" / "ui" / "ui_charger_test.cpp").read_text()
        m_review = re.search(r"constexpr int kTestsRow = (\d+), kDepthRow = \d+, kSpoofRow = (\d+), kStartRow = (\d+),", src)
        m_alg = re.search(r"constexpr int kFamilyCount = \d+, kPresets = \d+, kCustomRow = (\d+);", src)
        self.assertIsNotNone(m_review)
        self.assertIsNotNone(m_alg)
        self.assertEqual((ui_walk.TESTS_ROW, ui_walk.SPOOF_ROW, ui_walk.START_ROW), tuple(map(int, m_review.groups())))
        self.assertEqual((ui_walk.ALG_ALL_ROW, ui_walk.ALG_CUSTOM_ROW), (0, int(m_alg.group(1))))

    def test_start_is_reached_from_every_setup_screen(self):
        for old in (False, True):
            for last in (False, True):
                for stage in ("algorithms", "custom", "group", "cable", "review", "refuse", "waiting", "listwarn"):
                    with self.subTest(old=old, last=last, stage=stage):
                        ui = SetupUi(old, stage, last=last)
                        self.assertTrue(self.walk(ui).to_start())
                        self.assertEqual((ui.stage, ui.cursor, ui.mask), ("review", ui.start, ui.MASK))
                        self.assertEqual((ui.started, ui.left), (0, False))

    def test_a_round_never_presses_start(self):
        for old in (False, True):
            with self.subTest(old=old):
                ui = SetupUi(old)
                w = self.walk(ui)
                self.assertTrue(w.round() and w.round(), w.log)
                self.assertEqual((ui.started, ui.left, w.dropped, w.wrong), (0, False, 0, 0))


class SendLevel(unittest.TestCase):
    """The level command is refused while a run is active (Busy) and unknown to older firmware: ct_start names the cause
    and stops before START instead of a traceback."""

    def test_a_refused_level_is_a_message(self):
        for status in (ct_start.kr.STATUS_BUSY, ct_start.kr.STATUS_UNKNOWN_CMD):
            err = ct_start.kr.RemoteError(status, ct_start.kr.CMD_CHARGER_LEVEL)
            def refuse(link, level, err=err):
                raise err
            with patch.object(ct_start.kr, "charger_level", refuse):
                why = ct_start.send_level(None, "light")
            self.assertIn("could not set the level", why)
            self.assertIn("light", why)

    def test_an_accepted_level_is_none(self):
        with patch.object(ct_start.kr, "charger_level", lambda link, level: level):
            self.assertIsNone(ct_start.send_level(None, "deep"))


class SweepDepthOption(unittest.TestCase):
    """--sweep-depth names the step in mV; without it nothing is sent and the device keeps its own choice. phone was retired
    2026-12-19."""

    def test_the_choices_and_the_default(self):
        self.assertEqual(ct_start.parse_args([]).sweep_depth, None)
        for d in ("200", "100", "20"):
            self.assertEqual(ct_start.parse_args(["--sweep-depth", d]).sweep_depth, d)
        for d in ("50", "phone"):
            with self.assertRaises(SystemExit), contextlib.redirect_stderr(io.StringIO()):
                ct_start.parse_args(["--sweep-depth", d])


class SweepOption(unittest.TestCase):
    def test_the_default_wait_leaves_room_for_the_sweeps(self):
        self.assertGreaterEqual(ct_start.parse_args([]).wait, 900)


class CableOption(unittest.TestCase):
    def test_bad_cable_is_refused_before_any_device_access(self):
        self.assertEqual(ct_start.main(["--cable", "bogus"]), 4)
        self.assertEqual(ct_start.main(["--cable", "saved:0"]), 4)
        self.assertEqual(ct_start.main(["--cable", "saved"]), 4)
        self.assertEqual(ct_start.main(["--cable", "builtin:5"]), 4)     # past the built-in table 0..4 (5, 6, 7 removed 2026-11-17)
        self.assertEqual(ct_start.main(["--cable", "builtin:6"]), 4)
        self.assertEqual(ct_start.main(["--cable", "builtin:mi-2717"]), 4)
        self.assertEqual(ct_start.main(["--cable", "builtin:kowsi-6a"]), 4)
        self.assertEqual(ct_start.main(["--cable", "builtin:nope"]), 4)

    def test_default_follows_the_device_and_names_parse(self):
        self.assertIsNone(ct_start.parse_args([]).cable)          # no --cable: the device's own choice (the EPR spoof by default)
        self.assertEqual(ct_start.parse_args(["--cable", "off"]).cable, "off")
        self.assertEqual(ct_start.cable_words({"choice": "off", "choice_seq": 0}), "off")
        self.assertEqual(ct_start.cable_words({"choice": "builtin", "choice_seq": 1}), "builtin:1")
        self.assertEqual(ct_start.cable_words({"choice": "saved", "choice_seq": 7}), "saved:7")
        self.assertEqual(ct_start.kr.parse_cable("off"), (0, 0))
        self.assertEqual(ct_start.kr.parse_cable(""), (0, 0))
        self.assertEqual(ct_start.kr.parse_cable("builtin"), (1, 1))
        self.assertEqual(ct_start.kr.parse_cable("builtin:3"), (1, 4))                # the retired id 3 is sent as 4
        self.assertEqual(ct_start.kr.parse_cable("builtin:oneplus-mag"), (1, 4))
        self.assertEqual(ct_start.kr.parse_cable("builtin:xiaomi-6a"), (1, 2))
        self.assertEqual(ct_start.kr.parse_cable("Builtin:CUKTECH-6A"), (1, 2))       # id 2's name until 2026-11-17, still accepted
        self.assertEqual(ct_start.kr.parse_cable("builtin:oneplus"), (1, 4))
        self.assertEqual(ct_start.kr.parse_cable("builtin:0"), (1, 0))                # remote-only: the generic cable
        self.assertEqual(ct_start.kr.parse_cable("saved:3"), (2, 3))
        self.assertEqual(ct_start.kr.parse_cable("Clone:65535"), (2, 65535))


class CableDefaultRun(unittest.TestCase):
    """Without --cable ct_start sends no identity (the device's own choice, the EPR spoof, runs) and prints it; with --cable it
    sends that choice. A START the Ra guard refuses exits 6 and says how to run without the identity."""

    def run_main(self, argv, started=None, device_choice=("builtin", 1), stateful=False, log=()):
        sent = []          # the choices passed to charger_cable (None = a read)
        queued = list(log)  # log frames the K2 still holds after the polls (drain_log reads them)

        class FakeTransport:
            def read(self, ms):
                return queued.pop(0) if queued else b""
        dev = {"c": device_choice}
        kinds = {0: "off", 1: "builtin", 2: "saved"}
        started = ct_start.STARTED if started is None else started

        class FakeLink:
            def __init__(self, *a):
                self.tap = None
                self.transport = FakeTransport()

            def call(self, cmd, payload=b""):
                return ct_start.kr.Response(cmd, 1, 0, b"")

        class FakeWalk:
            def __init__(self, link):
                self.log = []

            def where(self):
                return ("home", 0)

            def to_start(self):
                return True

        def cable(link, choice=None):
            sent.append(choice)
            if stateful and choice is not None:
                dev["c"] = (kinds[choice[0]], choice[1])
            c = dev["c"] if stateful else device_choice
            return {"choice": c[0], "choice_seq": c[1], "run": "off", "run_seq": 0, "run_name": ""}

        err = io.StringIO()
        with patch.dict(os.environ, {"K2_TRANSPORT": "hid"}), \
             patch.object(ct_start.k2_lock, "hold", contextlib.nullcontext), \
             patch.object(ct_start.k2_lock, "release", lambda: None), \
             patch.object(ct_start.kr, "RemoteLink", FakeLink), \
             patch.object(ct_start.kr, "open_transport", lambda path=None: object()), \
             patch.object(ct_start, "Walk", FakeWalk), \
             patch.object(ct_start, "preflight", lambda link: None), \
             patch.object(ct_start, "run_id_of", lambda link: 5), \
             patch.object(ct_start, "start_run", lambda *a, **k: started), \
             patch.object(ct_start.kr, "cmd_charger_test",
                          lambda link, a: {"state": "done", "run_id": 6, "steps": []}), \
             patch.object(ct_start.kr, "charger_cable", cable), \
             patch.object(ct_start.kr, "charger_level", lambda link, level: level), \
             patch.object(ct_start.charger_summary, "summarize", lambda r: "SUMMARY"), \
             contextlib.redirect_stderr(err):
            rc = ct_start.main(argv)
        self.device_after = dev["c"]
        return rc, sent, err.getvalue()

    def test_an_explicit_cable_serves_the_run_only(self):
        rc, sent, text = self.run_main(["--wait", "5", "--cable", "off"], stateful=True)
        self.assertEqual(rc, 0)
        self.assertEqual(self.device_after, ("builtin", 1))       # the device's choice is back: the next run keeps its spoof
        self.assertIn("cable choice: builtin:1 at the start, off at the end, restored to builtin:1", text)
        rc, sent, text = self.run_main(["--wait", "5", "--cable", "off"], started=ct_start.REFUSED, stateful=True)
        self.assertEqual(rc, 6)
        self.assertEqual(self.device_after, ("builtin", 1))       # an early exit restores it too

    def test_no_cable_flag_restores_nothing(self):
        rc, sent, text = self.run_main(["--wait", "5"], stateful=True)
        self.assertEqual(sent, [None, None])                      # the read before START and the summary's read, no write
        self.assertNotIn("cable choice:", text)

    def test_no_cable_flag_sends_nothing_and_prints_the_devices_choice(self):
        rc, sent, text = self.run_main(["--wait", "5"])
        self.assertEqual(rc, 0)
        self.assertEqual(sent[0], None)                   # the first call is a read: no identity was forced (not off)
        self.assertNotIn((0, 0), sent)
        self.assertIn("cable identity: builtin:1 (the device's choice)", text)

    def test_an_explicit_cable_is_sent_before_start(self):
        rc, sent, text = self.run_main(["--wait", "5", "--cable", "off"])
        self.assertEqual(rc, 0)
        self.assertEqual(sent[:2], [None, (0, 0)])        # the device's choice is read (to put back), then off is sent
        self.assertIn("cable identity: off", text)
        rc, sent, text = self.run_main(["--wait", "5", "--cable", "builtin:xiaomi-6a"])
        self.assertEqual(sent[1], (1, 2))
        rc, sent, text = self.run_main(["--wait", "5", "--cable", "builtin:cuktech-6a"])   # the older name of id 2
        self.assertEqual(sent[1], (1, 2))

    def test_a_guard_refusal_exits_six_and_points_at_cable_off(self):
        rc, sent, text = self.run_main(["--wait", "5"], started=ct_start.REFUSED)
        self.assertEqual(rc, 6)
        self.assertIn("--cable off", text)
        self.assertIn("the identity was the device's own choice", text)
        rc, sent, text = self.run_main(["--wait", "5", "--cable", "builtin"], started=ct_start.REFUSED)
        self.assertEqual(rc, 6)
        self.assertNotIn("the device's own choice", text)

    def test_a_pulsing_usb_a_port_exits_six_naming_the_pulses(self):
        # the refusal line arrives after the last poll: ct_start drains the log before it prints
        rc, sent, text = self.run_main(["--wait", "5"], started=ct_start.REFUSED,
                                       log=[b"[TEST] spoof refused: VBUS pulses, a USB-A port (330 ms period)\n"])
        self.assertEqual(rc, 6)
        self.assertIn("VBUS pulses, a USB-A port", text)
        self.assertIn("--cable off", text)
        self.assertNotIn("top port", text)


class LockReleaseAfterStart(unittest.TestCase):
    """ct_start must not hold the device lock for the whole run: once START is confirmed the lock is released
    and only re-taken around each poll, so other HID tools can use the K2 between the polls."""

    def test_lock_is_released_once_start_is_confirmed(self):
        events = []          # ("A"|"R"|"start"|"poll"|"call", lock depth after the event)
        sweeps = []          # the PPS deep sweep states sent (kr.charger_sweep)
        levels = []          # the levels sent (kr.charger_level)
        depths = []          # the sweep depths sent (kr.charger_sweep_depth)
        depth = 0

        def acquire(wait_s=None, report=None):
            nonlocal depth
            depth += 1
            events.append(("A", depth))

        def release():
            nonlocal depth
            depth -= 1
            events.append(("R", depth))

        class FakeLink:
            def __init__(self, *a):
                self.tap = None

            def call(self, cmd, payload=b""):
                events.append(("call", depth))
                return ct_start.kr.Response(cmd, 1, 0, b"")

        class FakeTransport:
            # mirrors the real LinuxHidTransport: __init__ takes the device lock itself and only
            # close() releases it, so a release that never reaches depth 0 is visible in the events
            def __init__(self, path=None, wait_sec=0.0):
                acquire()

            def close(self):
                release()


        class FakeWalk:
            def __init__(self, link):
                self.log = []

            def where(self):
                return ("home", 0)

            def to_start(self):
                return True

        def fake_ct(link, a):
            events.append(("poll", depth))
            if a.test_cmd == "status":
                return {"state": "done", "run_id": 6}
            return {"state": "done", "run_id": 6, "steps": []}

        with patch.dict(os.environ, {"K2_TRANSPORT": "hid"}), \
             patch.object(ct_start.k2_lock, "acquire", acquire), \
             patch.object(ct_start.k2_lock, "release", release), \
             patch.object(ct_start.kr, "RemoteLink", FakeLink), \
             patch.object(ct_start.kr, "LinuxHidTransport", FakeTransport), \
             patch.object(ct_start, "Walk", FakeWalk), \
             patch.object(ct_start, "preflight", lambda link: None), \
             patch.object(ct_start, "run_id_of", lambda link: 5), \
             patch.object(ct_start, "start_run",
                          lambda *a, **k: events.append(("start", depth)) or ct_start.STARTED), \
             patch.object(ct_start.kr, "cmd_charger_test", fake_ct), \
             patch.object(ct_start.kr, "charger_cable",
                          lambda link, choice=None: {"choice": "builtin", "choice_seq": 1, "run": "off"}), \
             patch.object(ct_start.kr, "charger_sweep", lambda link, on: sweeps.append(on) or on), \
             patch.object(ct_start.kr, "charger_level", lambda link, level: levels.append(level) or level), \
             patch.object(ct_start.kr, "charger_sweep_depth", lambda link, d=None: depths.append(d) or d), \
             patch.object(ct_start.charger_summary, "summarize", lambda r: "SUMMARY"), \
             contextlib.redirect_stderr(io.StringIO()):
            rc = ct_start.main(["--wait", "5", "--sweep-depth", "20"])
        self.assertEqual(rc, 0)
        self.assertEqual(levels, ["medium"])                # the level is sent on every start (default Medium)
        self.assertEqual(sweeps, [])                        # no sweep flag: the level decides, no sweep command
        self.assertEqual(depths, ["20"])                    # --sweep-depth is sent before START
        self.assertEqual(depth, 0)                          # every acquire was released
        kinds = [e for e, _ in events]
        start, first_poll = kinds.index("start"), kinds.index("poll")
        between = events[start + 1:first_poll]
        # after START the lock is fully released (depth 0) before the first poll takes it again;
        # only releases happen in between, then the poll's own one-exchange hold
        self.assertIn(("R", 0), between)
        rel = between.index(("R", 0))
        self.assertTrue(all(e == "R" for e, _ in between[:rel + 1]))
        self.assertEqual([e for e, _ in between[rel + 1:]], ["A"])
        # every poll runs at depth 1 and leaves the lock released again
        for i, (e, d) in enumerate(events):
            if e == "poll":
                self.assertEqual(d, 1)
                after = [x for x in events[i + 1:] if x[0] != "call"]   # the summary's hold also reads the view (run guard)
                self.assertEqual(after[0], ("R", 0))



class CableChoiceTest(unittest.TestCase):
    def test_a_remembered_off_warns_when_no_cable_was_given(self):
        lines = ct_start.cable_identity_lines(None, {"choice": "off", "choice_seq": 0})
        self.assertEqual(lines[0], "cable identity: off (the device's choice)")
        self.assertTrue(lines[1].startswith("WARNING: this run has NO cable identity"))

    def test_no_warning_for_the_spoof_or_an_explicit_off(self):
        self.assertEqual(ct_start.cable_identity_lines(None, {"choice": "builtin", "choice_seq": 4}),
                         ["cable identity: builtin:4 (the device's choice)"])
        self.assertEqual(ct_start.cable_identity_lines("off", {"choice": "off", "choice_seq": 0}), ["cable identity: off"])

    def test_keep_cable_restores_and_says_so(self):
        dev = {"c": "builtin:4"}
        keep = ct_start.KeepCable(lambda: dev["c"], lambda w: dev.update(c=w) or True)
        self.assertEqual(keep.start(), "builtin:4")
        dev["c"] = "off"
        r = keep.restore()
        self.assertEqual(dev["c"], "builtin:4")
        self.assertEqual(ct_start.keep_cable_text(r), "cable choice: builtin:4 at the start, off at the end, restored to builtin:4")

    def test_keep_cable_unchanged_writes_nothing_and_a_refused_write_warns(self):
        writes = []
        keep = ct_start.KeepCable(lambda: "saved:3", lambda w: writes.append(w) or True)
        keep.start()
        self.assertEqual(ct_start.keep_cable_text(keep.restore()), "cable choice: saved:3, unchanged")
        self.assertEqual(writes, [])
        dev = {"c": "builtin:4"}
        keep = ct_start.KeepCable(lambda: dev["c"], lambda w: False)   # refused (a run still active)
        keep.start()
        dev["c"] = "off"
        self.assertTrue(ct_start.keep_cable_text(keep.restore()).startswith("WARNING: cable choice NOT restored: builtin:4"))
        self.assertEqual(ct_start.keep_cable_text(ct_start.KeepCable(lambda: None, None).restore()),
                         "cable choice: not read at the start, not restored")

if __name__ == "__main__":
    unittest.main()
