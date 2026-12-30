# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Two K2s on one PC (tools/k2_select.py): selection from a fake sysfs tree, scoped HID enumeration, the per-K2 lock, the
flasher's bootloader wait on the same port, the stream and screenshot ports, and the mixsoak child command lines.
Nothing here reads the real /sys or the real /tmp lock."""
import io
import json
import os
import subprocess
import sys
import tempfile
import time
import types
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
from unittest.mock import patch

TOOLS = Path(__file__).resolve().parent.parent / "tools"
sys.path.insert(0, str(TOOLS))
import k2_flasher as kf
import k2_lock
import k2_mixsoak as ms
import k2_remote as kr
import k2_select as sel
import k2_stream as ks


def put(path, text):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text + "\n")


def add_k2(root, port, bus, devnum, hidraw=None, tty=None, product="Open-K2 Logger", serial="0001", vid="0716", pid="5060"):
    d = root / "bus" / "usb" / "devices" / port
    for name, val in (("idVendor", vid), ("idProduct", pid), ("product", product), ("serial", serial),
                      ("busnum", str(bus)), ("devnum", str(devnum))):
        put(d / name, val)
    if hidraw:
        (d / f"{port}:1.0" / "0003:0716:5060.0001" / "hidraw" / hidraw).mkdir(parents=True)
    if tty:
        (d / f"{port}:1.2" / "tty" / tty).mkdir(parents=True)


def remove_k2(root, port):
    import shutil
    shutil.rmtree(root / "bus" / "usb" / "devices" / port)


class Fake(unittest.TestCase):
    """Two app K2s: 3-2 (hidraw3, ttyACM0) and 7-1.4 (hidraw2, ttyACM1), plus a bystander and a root hub."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name) / "sys"
        add_k2(self.root, "3-2", 3, 24, "hidraw3", "ttyACM0")
        add_k2(self.root, "7-1.4", 7, 9, "hidraw2", "ttyACM1")
        add_k2(self.root, "1-4", 1, 5, "hidraw0", None, product="Mouse", serial="x", vid="046d", pid="c077")
        (self.root / "bus" / "usb" / "devices" / "usb3").mkdir(parents=True)
        self.proc_dir = Path(self.tmp.name) / "proc"
        self.proc_dir.mkdir()
        self.env = patch.dict(os.environ, {"K2_SYSFS": str(self.root), "K2_PROC": str(self.proc_dir), "K2_LOCK_FILE": str(Path(self.tmp.name) / "k2.lock")})
        self.env.start()
        for k in ("K2_DEVICE", "K2_LOCK_OWNER_PID"):
            os.environ.pop(k, None)
        sel._pinned.clear()

    def tearDown(self):
        self.env.stop()
        sel._pinned.clear()
        self.tmp.cleanup()

    def hid_enum(self):
        """What hidapi would list for the two app K2s now (whatever sysfs has)."""
        return [{"path": h.encode(), "vendor_id": 0x716, "product_id": 0x5060, "serial_number": k["serial"],
                 "manufacturer_string": "WITRN", "product_string": k["product"]}
                for k in sel.list_k2s() for h in k["hidraw"]]


class Listing(Fake):
    def test_lists_only_k2s_by_port_path_with_their_nodes(self):
        k = sel.list_k2s()
        self.assertEqual([x["port"] for x in k], ["3-2", "7-1.4"])
        self.assertEqual(k[0]["hidraw"], ["/dev/hidraw3"])
        self.assertEqual(k[1]["tty"], ["/dev/ttyACM1"])
        self.assertEqual((k[0]["bus"], k[0]["devnum"], k[0]["usb"]), (3, 24, "usb:3:24"))
        self.assertEqual([x["mode"] for x in k], ["app", "app"])

    def test_both_k2s_report_the_same_serial(self):
        self.assertEqual({k["serial"] for k in sel.list_k2s()}, {"0001"})

    def test_find_by_port_hidraw_and_usb_path(self):
        self.assertEqual(sel.find("7-1.4")["hidraw"], ["/dev/hidraw2"])
        self.assertEqual(sel.find("/dev/hidraw3")["port"], "3-2")
        self.assertEqual(sel.find("hidraw2")["port"], "7-1.4")
        self.assertEqual(sel.find("usb:3:24")["port"], "3-2")

    def test_a_serial_shared_by_two_k2s_is_refused(self):
        with self.assertRaises(sel.AmbiguousK2) as cm:
            sel.find("0001")
        self.assertIn("3-2", str(cm.exception))
        self.assertIn("7-1.4", str(cm.exception))

    def test_a_serial_that_one_k2_has_selects_it(self):
        remove_k2(self.root, "7-1.4")
        self.assertEqual(sel.find("0001")["port"], "3-2")

    def test_unknown_selector_lists_what_is_there(self):
        with self.assertRaises(sel.NoSuchK2) as cm:
            sel.find("5-5")
        self.assertIn("3-2", str(cm.exception))

    def test_the_bootloader_is_recognised_by_its_strings(self):
        remove_k2(self.root, "3-2")
        add_k2(self.root, "3-2", 3, 25, "hidraw4", None, product="WITRN.K2", serial="20230727")
        self.assertEqual({k["port"]: k["mode"] for k in sel.list_k2s()}, {"3-2": "bootloader", "7-1.4": "app"})


class Serials(Fake):
    """K2s with serials of their own: 3-2 is 4ED13138, 7-1.4 is 0A1B2C3D."""

    def setUp(self):
        super().setUp()
        put(self.root / "bus" / "usb" / "devices" / "3-2" / "serial", "4ED13138")
        put(self.root / "bus" / "usb" / "devices" / "7-1.4" / "serial", "0A1B2C3D")

    def to_bootloader(self, port="3-2"):
        remove_k2(self.root, port)
        add_k2(self.root, port, 3, 25, "hidraw4", None, product="WITRN.K2", serial="20230727")

    def test_a_serial_selects_in_any_case(self):
        for s in ("4ED13138", "4ed13138", " 4Ed13138 "):
            self.assertEqual(sel.find(s)["port"], "3-2", s)
        self.assertEqual(sel.find("0a1b2c3d")["port"], "7-1.4")

    def test_digits_only_serial_is_no_port_path(self):
        put(self.root / "bus" / "usb" / "devices" / "3-2" / "serial", "12345678")
        self.assertEqual(sel.find("12345678")["port"], "3-2")

    def test_apply_pins_the_port_which_a_flash_keeps(self):
        self.assertEqual(sel.apply("4ed13138"), "3-2")
        self.assertEqual(os.environ["K2_DEVICE"], "3-2")     # children get the port, never the serial
        self.to_bootloader()                                  # the bootloader reports its own fixed serial
        self.assertEqual(sel.current(), "3-2")

    def test_the_environment_serial_is_pinned_for_children_too(self):
        os.environ["K2_DEVICE"] = "4ED13138"
        self.assertEqual(sel.current(), "3-2")
        self.assertEqual(os.environ["K2_DEVICE"], "3-2")
        self.to_bootloader()
        sel._pinned.clear()                                   # as in a child process
        self.assertEqual(sel.current(), "3-2")

    def test_an_unknown_serial_lists_what_is_there(self):
        with self.assertRaises(sel.NoSuchK2) as cm:
            sel.find("DEADBEEF")
        for text in ("DEADBEEF", "3-2", "serial 4ED13138", "7-1.4", "serial 0A1B2C3D"):
            self.assertIn(text, str(cm.exception))
        self.assertNotIn("bootloader", str(cm.exception))

    def test_a_serial_of_a_k2_in_the_bootloader_says_why_it_is_not_found(self):
        self.to_bootloader()
        with self.assertRaises(sel.NoSuchK2) as cm:
            sel.find("4ED13138")
        self.assertIn("in the bootloader does not report its serial", str(cm.exception))

    def test_the_old_shared_serial_still_selects(self):
        put(self.root / "bus" / "usb" / "devices" / "7-1.4" / "serial", "0001")
        self.assertEqual(sel.find("0001")["port"], "7-1.4")
        self.assertEqual(sel.find("4ED13138")["port"], "3-2")

    def test_only_an_app_k2_with_new_firmware_has_a_serial_of_its_own(self):
        put(self.root / "bus" / "usb" / "devices" / "7-1.4" / "serial", "0001")
        self.assertEqual([sel.serial_of(k) for k in sel.list_k2s()], ["4ED13138", None])
        self.to_bootloader()
        self.assertEqual(sel.serial_of(sel.find("3-2")), None)

    def test_the_k2_behind_a_shell_port(self):
        self.assertEqual(sel.k2_of_tty("/dev/ttyACM1")["port"], "7-1.4")
        self.assertIsNone(sel.k2_of_tty("/dev/ttyACM7"))
        by_id = self.root.parent / "usb-WITRN_Open-K2_Logger_4ED13138-if02"
        os.symlink("/dev/ttyACM0", by_id)
        self.assertEqual(sel.k2_of_tty(str(by_id))["port"], "3-2")

    def list_text(self, *args, reply=None):
        out = io.StringIO()
        answer = types.SimpleNamespace(returncode=0, stdout=json.dumps(reply or {}), stderr="")
        with redirect_stdout(out), patch.object(sel.subprocess, "run", return_value=answer):
            self.assertEqual(sel.main(["list", *args]), 0)
        return out.getvalue()

    def test_list_shows_the_serial_and_with_ping_the_hardware(self):
        self.assertIn("serial 4ED13138", self.list_text())
        text = self.list_text("--ping", reply={"version": "1.4.3-9-abc", "hw": "Q7.03"})
        self.assertIn("fw 1.4.3-9-abc  HW Q7.03", text)
        self.assertNotIn("HW", self.list_text("--ping", reply={"version": "1.0"}))
        k = json.loads(self.list_text("--json", "--ping", reply={"version": "1.0", "hw": "Q6.03"}))[0]
        self.assertEqual((k["serial"], k["fw"], k["hw"]), ("4ED13138", "1.0", "Q6.03"))

    def test_the_flasher_names_the_k2_it_flashes(self):
        os.environ["K2_DEVICE"] = "3-2"
        self.assertEqual(kf.target_line(), "K2 serial 4ED13138 on USB port 3-2")
        put(self.root / "bus" / "usb" / "devices" / "3-2" / "serial", "0001")
        self.assertEqual(kf.target_line(), "K2 on USB port 3-2: its firmware gives no serial of its own")
        self.to_bootloader()
        self.assertEqual(kf.target_line(), "K2 on USB port 3-2: in the bootloader, which does not report its serial")
        remove_k2(self.root, "3-2")
        self.assertIsNone(kf.target_line())
        os.environ.pop("K2_DEVICE")
        self.assertEqual(kf.target_line(), "K2 serial 0A1B2C3D on USB port 7-1.4")   # the only one left

    def test_the_recorder_guard_resolves_a_serial(self):
        pg = ("101 python3 tools/k2_stream.py record --k2 4ed13138 --out a\n"
              "102 python3 tools/k2_stream.py record --k2 0A1B2C3D --out b\n"
              "103 python3 tools/k2_stream.py record --k2 FFFF0000 --out c\n")
        lines = pg.splitlines()
        self.assertEqual(ms.recorders_on_this_k2(pg, "3-2"), lines[0])
        self.assertEqual(ms.recorders_on_this_k2("\n".join(lines[1:]), "3-2"), lines[2])   # unknown: might be this one


def add_program(proc, pid, comm, target):
    fds = Path(proc) / str(pid) / "fd"
    fds.mkdir(parents=True)
    os.symlink("/dev/null", fds / "0")
    os.symlink(target, fds / "5")
    put(Path(proc) / str(pid) / "comm", comm)


class Holders(unittest.TestCase):
    """Who has a K2 open, on a fake /proc: the lock does not show a browser."""

    def test_names_the_programs_on_the_hidraw_and_the_usb_node(self):
        k = {"hidraw": ["/dev/hidraw3"], "bus": 3, "devnum": 7}
        with tempfile.TemporaryDirectory() as d:
            for pid, comm, target in ((12, "chrome", "/dev/hidraw3"), (13, "browser", "/dev/bus/usb/003/007"),
                                      (14, "other", "/dev/hidraw4"), (os.getpid(), "me", "/dev/hidraw3")):
                add_program(d, pid, comm, target)
            (Path(d) / "15").mkdir()      # gone meanwhile, or another user's
            with patch.dict(os.environ, {"K2_PROC": d}):
                self.assertEqual(sel.holders(k), ["chrome (pid 12)", "browser (pid 13)"])
                self.assertEqual(sel.holders({"hidraw": ["/dev/hidraw9"], "bus": None, "devnum": None}), [])

    def test_the_bridge_refuses_and_names_it(self):
        import web_hid_bridge as bridge
        k = {"port": "3-2", "mode": "app", "hidraw": ["/dev/null"], "product": "Open-K2", "bus": 3, "devnum": 7}
        err = io.StringIO()
        with tempfile.TemporaryDirectory() as d, patch.dict(os.environ, {"K2_LOCK_FILE": os.path.join(d, "lock"), "K2_LOCK_OWNER_PID": ""}), \
                patch.object(sel, "apply_cli", return_value=None), patch.object(sel, "current", return_value="3-2"), \
                patch.object(sel, "find", return_value=k), patch.object(sel, "holders", return_value=["chrome (pid 12)"]), \
                patch.object(bridge, "pump", side_effect=AssertionError("the K2 was opened")), redirect_stderr(err):
            self.assertEqual(bridge.main(["--k2", "3-2"]), 2)
        self.assertIn("chrome (pid 12) has the K2 on 3-2 open", err.getvalue())


class Apply(Fake):
    def test_two_k2s_and_no_selector_refuse_with_the_list(self):
        with self.assertRaises(sel.AmbiguousK2) as cm:
            sel.apply(None)
        self.assertIn("2 K2s", str(cm.exception))
        self.assertIn("/dev/hidraw2", str(cm.exception))

    def test_one_k2_is_pinned_even_without_a_selector(self):
        remove_k2(self.root, "7-1.4")
        self.assertEqual(sel.apply(None), "3-2")
        self.assertEqual(os.environ["K2_DEVICE"], "3-2")

    def test_no_k2_pins_nothing(self):
        remove_k2(self.root, "7-1.4")
        remove_k2(self.root, "3-2")
        self.assertIsNone(sel.apply(None))
        self.assertNotIn("K2_DEVICE", os.environ)

    def test_a_selector_becomes_the_port_path_for_children(self):
        self.assertEqual(sel.apply("/dev/hidraw2"), "7-1.4")
        self.assertEqual(os.environ["K2_DEVICE"], "7-1.4")
        self.assertEqual(sel.child_args(), ["--k2", "7-1.4"])

    def test_a_port_path_needs_no_sysfs_entry(self):
        remove_k2(self.root, "3-2")                  # the K2 is re-enumerating: still the same selection
        self.assertEqual(sel.apply("3-2"), "3-2")

    def test_the_environment_selects_like_the_flag(self):
        os.environ["K2_DEVICE"] = "7-1.4"
        self.assertEqual(sel.apply(None), "7-1.4")

    def test_any_keeps_the_old_behaviour(self):
        os.environ["K2_DEVICE"] = "any"
        self.assertIsNone(sel.apply(None))
        self.assertIsNone(sel.current())
        self.assertEqual(sel.child_args(), [])

    def test_cli_wrapper_prints_and_returns_two(self):
        err = io.StringIO()
        with redirect_stderr(err):
            rc = sel.apply_cli(types.SimpleNamespace(k2=None), "tool")
        self.assertEqual(rc, 2)
        self.assertIn("tool: 2 K2s", err.getvalue())


class Scoping(Fake):
    def fake_hid(self):
        return types.SimpleNamespace(enumerate=lambda vid, pid: self.hid_enum())

    def enum(self):
        with patch.dict(sys.modules, {"hid": self.fake_hid()}):
            return kf.LinuxHidTransport.enumerate_k2()

    def test_no_selection_lists_both(self):
        self.assertEqual(len(self.enum()), 2)

    def test_selection_keeps_only_that_k2(self):
        os.environ["K2_DEVICE"] = "7-1.4"
        self.assertEqual([d["path"] for d in self.enum()], [b"/dev/hidraw2"])

    def test_absent_selected_k2_reads_as_none_never_the_other_one(self):
        os.environ["K2_DEVICE"] = "3-2"
        remove_k2(self.root, "3-2")
        self.assertEqual(self.enum(), [])

    def test_a_libusb_style_hidapi_path_matches_its_port(self):
        os.environ["K2_DEVICE"] = "3-2"
        devs = [{"path": b"3-2:1.0"}, {"path": b"7-1.4:1.0"}]
        self.assertEqual(sel.scope_hid(devs), [{"path": b"3-2:1.0"}])

    def test_a_k2_in_the_bootloader_does_not_turn_the_other_into_one(self):
        # flashing 3-2: it re-enumerates as the bootloader on the same port; 7-1.4 keeps answering as the app
        remove_k2(self.root, "3-2")
        add_k2(self.root, "3-2", 3, 31, "hidraw4", None, product="WITRN.K2", serial="20230727")
        os.environ["K2_DEVICE"] = "7-1.4"
        self.assertEqual(kf.classify_enumeration(self.enum()), "app")
        os.environ["K2_DEVICE"] = "3-2"
        self.assertEqual(kf.classify_enumeration(self.enum()), "bootloader")

    def test_dfu_wait_follows_its_own_port_through_the_reset(self):
        os.environ["K2_DEVICE"] = "3-2"
        states = []

        class Env(kf.RealDfuEnv):
            pass

        steps = iter(["app", "none", "none", "bootloader"])    # the other K2 stays app throughout

        def enumerate_fn():
            st = next(steps)
            states.append(st)
            if st == "none":
                if (self.root / "bus/usb/devices/3-2").exists():
                    remove_k2(self.root, "3-2")
            elif st == "bootloader":
                add_k2(self.root, "3-2", 3, 31, "hidraw4", None, product="WITRN.K2", serial="20230727")
            return self.enum()

        class E:
            cause = ""
            sleeps = []

            def __init__(s):
                s.n = 0
                s.asked = False

            def state(s):
                devs = enumerate_fn() if s.asked else self.enum()
                return kf.classify_enumeration(devs) if devs else "none" if s.asked else "app"

            def request_dfu(s):
                s.asked = True

            def sleep(s, t):
                pass

            def now(s):
                s.n += 1
                return s.n * 0.01

        self.assertEqual(kf.ensure_dfu(E(), timeout_s=10), "entered-dfu")


class Opening(Fake):
    """LinuxHidTransport over a fake hidapi: one open, two K2s."""

    class Dev:
        opened = []

        def open_path(self, p):
            Opening.Dev.opened.append(p)

        def set_nonblocking(self, n):
            pass

        def close(self):
            pass

    def hid(self):
        return types.SimpleNamespace(enumerate=lambda v, p: self.hid_enum(), device=self.Dev)

    def open(self, path=None):
        self.Dev.opened.clear()
        with patch.dict(sys.modules, {"hid": self.hid()}):
            t = kf.LinuxHidTransport(path)
        t.close()
        return self.Dev.opened[0]

    def test_two_k2s_and_no_selector_refuse_to_open(self):
        with self.assertRaises(sel.AmbiguousK2) as cm:
            self.open()
        self.assertIn("3-2", str(cm.exception))

    def test_the_selected_k2_is_the_one_opened(self):
        os.environ["K2_DEVICE"] = "7-1.4"
        self.assertEqual(self.open(), b"/dev/hidraw2")
        os.environ["K2_DEVICE"] = "3-2"
        self.assertEqual(self.open(), b"/dev/hidraw3")

    def test_an_explicit_path_wins_over_the_selection(self):
        os.environ["K2_DEVICE"] = "3-2"
        self.assertEqual(self.open("/dev/hidraw2"), b"/dev/hidraw2")

    def test_any_does_not_license_a_silent_pick_at_open(self):
        os.environ["K2_DEVICE"] = "any"
        with self.assertRaises(sel.AmbiguousK2):
            self.open()

    def test_one_k2_unselected_opens_as_before(self):
        remove_k2(self.root, "7-1.4")
        self.assertEqual(self.open(), b"/dev/hidraw3")

    def test_a_selected_port_without_a_k2_says_so(self):
        os.environ["K2_DEVICE"] = "5-5"
        with self.assertRaises(RuntimeError) as cm:
            self.open()
        self.assertIn("no K2 on USB port 5-5", str(cm.exception))

    def test_vendor_pipe_is_scoped_by_bus_and_port_numbers(self):
        os.environ["K2_DEVICE"] = "7-1.4"
        a = types.SimpleNamespace(bus=3, port_numbers=(2,))
        b = types.SimpleNamespace(bus=7, port_numbers=(1, 4))
        self.assertEqual(sel.scope_vendor([a, b]), [b])
        os.environ.pop("K2_DEVICE")
        self.assertEqual(sel.scope_vendor([a, b]), [a, b])


class Ports(Fake):
    def test_cdc_port_follows_the_selected_k2_across_a_renumbering(self):
        os.environ["K2_DEVICE"] = "3-2"
        self.assertEqual(sel.cdc_port(), "/dev/ttyACM0")
        remove_k2(self.root, "3-2")
        add_k2(self.root, "3-2", 3, 40, "hidraw5", "ttyACM2")
        self.assertEqual(sel.cdc_port(), "/dev/ttyACM2")
        os.environ["K2_DEVICE"] = "7-1.4"
        self.assertEqual(sel.cdc_port(), "/dev/ttyACM1")

    def test_shell_port_is_the_selected_k2s_or_a_refusal(self):
        os.environ["K2_DEVICE"] = "7-1.4"
        self.assertEqual(sel.shell_port(), "/dev/ttyACM1")
        import perf_gate
        self.assertEqual(perf_gate.device_port(), "/dev/ttyACM1")   # it wrote to ttyACM0, the other K2, on 2026-12-30
        del os.environ["K2_DEVICE"]
        with self.assertRaises(sel.AmbiguousK2):
            sel.shell_port()
        with self.assertRaises(perf_gate.PerfError):
            perf_gate.device_port()
        remove_k2(self.root, "7-1.4")
        self.assertEqual(sel.shell_port(), "/dev/ttyACM0")   # the only one
        remove_k2(self.root, "3-2")
        with self.assertRaises(sel.NoSuchK2):
            sel.shell_port()

    def test_stream_and_screenshot_ports_use_it(self):
        os.environ["K2_DEVICE"] = "7-1.4"
        self.assertEqual(ks.default_port(), "/dev/ttyACM1")
        self.assertEqual(kr.find_cdc_port(), "/dev/ttyACM1")
        with patch("os.path.exists", lambda p: True):
            self.assertEqual(ks.port_candidates("/dev/ttyACM0"), ["/dev/ttyACM1"])

    def test_stream_default_port_never_falls_back_to_ttyacm0(self):
        os.environ["K2_DEVICE"] = "3-2"
        remove_k2(self.root, "3-2")
        with self.assertRaises(sel.NoSuchK2):
            ks.default_port()
        err = io.StringIO()
        with redirect_stderr(err):
            rc = ks.main(["record", "--out", self.tmp.name + "/s"])
        self.assertEqual(rc, 2)
        self.assertIn("shows no shell port", err.getvalue())

    def test_stream_port_gone_gives_no_candidate_instead_of_the_other_k2(self):
        os.environ["K2_DEVICE"] = "3-2"
        remove_k2(self.root, "3-2")
        with patch("os.path.exists", lambda p: True):
            self.assertEqual(ks.port_candidates("/dev/ttyACM0"), [])


HOLDER = (
    "import sys, time; sys.path.insert(0, %r); import k2_lock\n"
    "with k2_lock.hold(wait_s=5):\n"
    "    print('held', flush=True); time.sleep(float(sys.argv[1]))\n" % str(TOOLS)
)
TRY = (
    "import sys; sys.path.insert(0, %r); import k2_lock\n"
    "try:\n    k2_lock.hold(wait_s=0.4, report=lambda m: None).__enter__()\n"
    "except k2_lock.DeviceLockTimeout as e:\n    print(e); sys.exit(7)\n" % str(TOOLS)
)


class Locks(Fake):
    def proc(self, code, k2=None, *args):
        env = dict(os.environ)
        env.pop("K2_DEVICE", None)
        if k2:
            env["K2_DEVICE"] = k2
        return subprocess.Popen([sys.executable, "-c", code, *map(str, args)], env=env, stdout=subprocess.PIPE, text=True)

    def holder(self, k2, secs=4):
        p = self.proc(HOLDER, k2, secs)
        self.assertEqual(p.stdout.readline().strip(), "held")
        self.addCleanup(lambda: (p.kill(), p.wait(), p.stdout.close()))
        return p

    def attempt(self, k2):
        p = self.proc(TRY, k2)
        out = p.communicate()[0]
        return p.returncode, out

    def test_tools_on_different_k2s_run_side_by_side(self):
        self.holder("3-2")
        self.assertEqual(self.attempt("7-1.4")[0], 0)

    def test_two_tools_on_the_same_k2_exclude_each_other_and_name_the_holder(self):
        h = self.holder("3-2")
        rc, out = self.attempt("3-2")
        self.assertEqual(rc, 7)
        self.assertIn(f"pid {h.pid}", out)

    def test_an_old_style_tool_waits_for_every_selected_holder(self):
        h = self.holder("3-2")
        rc, out = self.attempt(None)
        self.assertEqual(rc, 7)
        self.assertIn("3-2", out)
        self.assertIn(f"pid {h.pid}", out)

    def test_a_selected_tool_waits_for_an_old_style_holder(self):
        self.holder(None)
        self.assertEqual(self.attempt("7-1.4")[0], 7)
        self.assertEqual(self.attempt("3-2")[0], 7)

    def test_the_per_k2_lock_file_sits_next_to_the_global_one(self):
        self.assertEqual(k2_lock.lock_path("3-2"), str(Path(self.tmp.name) / "k2-device-3-2.lock"))
        self.assertEqual(k2_lock.lock_path(), str(Path(self.tmp.name) / "k2.lock"))

    def test_free_probe_per_k2(self):
        self.assertIsNone(k2_lock.probe("3-2"))
        self.holder("3-2")
        self.assertIn("held by pid", k2_lock.probe("3-2"))
        self.assertIsNone(k2_lock.probe("7-1.4"))
        self.assertIn("held by", k2_lock.probe(None))   # the global file: the per-K2 holder keeps an old-style tool out

    def test_free_cli_exit_codes(self):
        run = lambda *a: subprocess.run([sys.executable, str(TOOLS / "k2_select.py"), *a], env=dict(os.environ),
                                        capture_output=True, text=True)
        self.assertEqual(run("free", "--k2", "3-2").returncode, 0)
        self.holder("3-2")
        r = run("free", "--k2", "3-2")
        self.assertEqual(r.returncode, 1)
        self.assertIn("busy", r.stdout)
        self.assertEqual(run("free", "--k2", "7-1.4").returncode, 0)

    def test_free_names_a_program_that_has_the_k2_open_without_the_lock(self):
        run = lambda *a: subprocess.run([sys.executable, str(TOOLS / "k2_select.py"), "free", *a], env=dict(os.environ),
                                        capture_output=True, text=True)
        add_program(self.proc_dir, 4242, "chrome", "/dev/hidraw3")
        r = run("--k2", "3-2")
        self.assertEqual(r.returncode, 1)
        self.assertIn("busy: chrome (pid 4242) has the K2 on 3-2 open", r.stdout)
        self.assertEqual(run("--k2", "7-1.4").returncode, 0)
        self.assertEqual(run("--k2", "any").returncode, 1)

    def test_reentrant_and_released(self):
        with k2_lock.hold(wait_s=0.2, device="3-2"):
            with k2_lock.hold(wait_s=0.2, device="3-2"):
                pass
            self.assertEqual(self.attempt("3-2")[0], 7)     # still held after the inner release
            self.assertEqual(self.attempt("7-1.4")[0], 0)
        self.assertEqual(self.attempt("3-2")[0], 0)
        self.assertEqual(self.attempt(None)[0], 0)          # the shared global lock went with it

    def test_a_child_inherits_its_parents_k2_lock(self):
        code = ("import os, subprocess, sys; sys.path.insert(0, %r); import k2_lock\n"
                "with k2_lock.hold(wait_s=2):\n"
                "    r = subprocess.run([sys.executable, '-c', %r], env=k2_lock.child_env())\n"
                "    sys.exit(r.returncode)\n" % (str(TOOLS), TRY))
        p = self.proc(code, "3-2")
        p.communicate()
        self.assertEqual(p.returncode, 0)

    def test_an_unresolvable_selector_is_a_selection_error_not_a_hang(self):
        os.environ["K2_DEVICE"] = "hidraw9"
        with self.assertRaises(sel.K2SelectError):
            k2_lock.acquire(wait_s=0.1)


class Flasher(Fake):
    def run_main(self, *argv):
        seen = []
        os.environ["K2_FLASHER_LOG"] = str(Path(self.tmp.name) / "f.log")
        with patch.object(sys, "argv", ["k2_flasher.py", *argv]), patch.object(kf, "run", lambda a, log: seen.append(a) or 0):
            kf.main()
        return seen[0]

    def test_a_hidraw_path_becomes_its_k2_so_the_bootloader_is_followed(self):
        # the bootloader gets a new hidraw node: the path would point at nothing after the app resets
        a = self.run_main("flash", "x.k2", "--auto-dfu", "--path", "/dev/hidraw3")
        self.assertEqual((a.k2, a.path), ("3-2", None))
        self.assertEqual(os.environ["K2_DEVICE"], "3-2")

    def test_an_unknown_path_is_kept(self):
        remove_k2(self.root, "7-1.4")
        a = self.run_main("probe", "--path", "/dev/hidraw9")
        self.assertEqual(a.path, "/dev/hidraw9")

    def test_backup_names_and_log_carry_the_port(self):
        os.environ["K2_DEVICE"] = "3-2"
        self.assertTrue(str(kf.default_backup_dir()).endswith("-3-2"))
        self.assertEqual(kf.default_log_path().name, "k2_flasher-3-2.log")
        manifest = {"timestamp_utc": "2026-12-19T10:00:01+00:00", "identity": {"current_version": "1.4.2"}}
        self.assertTrue(str(kf.backup_zip_path("/x/out", manifest)).endswith("_20261219T100001Z_3-2.zip"))

    def test_without_a_selection_the_names_are_unchanged(self):
        manifest = {"timestamp_utc": "2026-12-19T10:00:01+00:00", "identity": {"current_version": "1.4.2"}}
        self.assertEqual(kf.backup_zip_path("/x/out", manifest), Path("/x/K2_BACKUP_1.4.2_20261219T100001Z.zip"))
        self.assertEqual(kf.default_log_path().name, "k2_flasher.log")

    def test_the_flash_command_takes_k2(self):
        a = kf.build_parser().parse_args(["flash", "x.k2", "--auto-dfu", "--k2", "3-2"])
        self.assertEqual(a.k2, "3-2")


class Mixsoak(Fake):
    def test_children_get_the_k2_on_their_command_lines(self):
        os.environ["K2_DEVICE"] = "7-1.4"
        seen = []

        def fake_run(cmd, **kw):
            seen.append(cmd)
            return types.SimpleNamespace(returncode=0, stdout="{}", stderr="")

        with patch.object(ms.subprocess, "run", fake_run):
            dev = ms.Device(root="/r")
            dev.k2("ping", retry_s=0)
            dev.tool("ct_start.py", ["--units", "pd"], 5, os.devnull)
        self.assertEqual(seen[0][1:], ["/r/tools/k2_remote.py", "--json", "--k2", "7-1.4", "ping"])
        self.assertEqual(seen[1][1:], ["/r/tools/ct_start.py", "--k2", "7-1.4", "--units", "pd"])

    def test_without_a_selection_the_command_lines_are_unchanged(self):
        seen = []
        with patch.object(ms.subprocess, "run", lambda cmd, **kw: seen.append(cmd) or types.SimpleNamespace(returncode=0, stdout="{}", stderr="")):
            ms.Device(root="/r").k2("ping", retry_s=0)
        self.assertEqual(seen[0][1:], ["/r/tools/k2_remote.py", "--json", "ping"])

    def test_every_emitted_command_line_parses_in_its_real_tool(self):
        os.environ["K2_DEVICE"] = "3-2"
        k = sel.child_args()
        import ct_start
        import pd_spec
        kr.build_parser().parse_args(["--json", *k, "ping"])
        self.assertEqual(ct_start.parse_args([*k, "--units", "pd", "--level", "light", "--cable", "off", "--wait", "5"]).k2, "3-2")
        self.assertEqual(pd_spec.build_parser().parse_args([*k, "run", "--charger", "mixsoak", "--confirm"]).k2, "3-2")
        # the tools whose parser sits inside main(): run them offline and see that argparse did not refuse --k2
        for argv in (["pd_trace.py", *k, "decode", "/nonexistent/x"], ["k2_stream.py", "record", *k, "--out", self.tmp.name + "/o",
                                                                        "--port", "/nonexistent/tty"]):
            r = subprocess.run([sys.executable, str(TOOLS / argv[0]), *argv[1:]], capture_output=True, text=True,
                               env=dict(os.environ, K2_SYSFS=str(self.root)))
            self.assertNotIn("unrecognized arguments", r.stderr, argv[0])
            self.assertNotIn("usage:", r.stderr, argv[0])

    def test_the_recorder_guard_looks_at_this_k2_only(self):
        pg = "101 python3 tools/k2_stream.py record --k2 3-2 --out a\n102 python3 tools/k2_stream.py record --k2 7-1.4 --out b\n"
        self.assertEqual(ms.recorders_on_this_k2(pg, "3-2"), pg.splitlines()[0])
        self.assertEqual(ms.recorders_on_this_k2(pg, "3-1"), "")
        self.assertEqual(ms.recorders_on_this_k2(pg, "7-1"), "")           # a port that only starts the same way
        legacy = "103 python3 tools/k2_stream.py record --out c\n"
        self.assertEqual(ms.recorders_on_this_k2(legacy, "3-2"), legacy.strip())   # names no K2: might be on this one
        self.assertEqual(ms.recorders_on_this_k2(pg, None), pg.splitlines()[0])    # nothing selected: any recorder
        shell = ("104 /usr/bin/zsh -c python3 tools/k2_mixsoak.py --k2 3-2 & python3 tools/k2_mixsoak.py --k2 7-1.4; "
                 "pgrep -af 'k2_stream.py record'\n105 grep k2_stream.py record\n")
        self.assertEqual(ms.recorders_on_this_k2(shell, "3-2"), "")       # a shell quoting the text is no recorder
        self.assertEqual(ms.recorders_on_this_k2(shell, None), "")
        full = "106 /usr/bin/python3 -u /x/tools/k2_stream.py record --k2 3-2 --out d\n"
        self.assertEqual(ms.recorders_on_this_k2(full, "3-2"), full.strip())

    def test_main_refuses_two_k2s_without_a_selector_before_any_child(self):
        err = io.StringIO()
        with redirect_stderr(err), patch.object(ms.subprocess, "run", side_effect=AssertionError("no child may start")):
            rc = ms.main(["--out", "/tmp/never", "--count", "1"])
        self.assertEqual(rc, 2)
        self.assertIn("2 K2s", err.getvalue())


class Remote(Fake):
    def test_k2_remote_refuses_two_k2s_without_a_selector(self):
        err = io.StringIO()
        with redirect_stderr(err):
            rc = kr.main(["ping"])
        self.assertEqual(rc, 2)
        self.assertIn("K2 selection: 2 K2s", err.getvalue())
        self.assertNotIn("cannot open K2", err.getvalue())    # mixsoak retries those for 30 s; this one fails fast

    def test_k2_remote_takes_k2_and_exports_it(self):
        a = kr.build_parser().parse_args(["--k2", "3-2", "ping"])
        self.assertEqual(a.k2, "3-2")


if __name__ == "__main__":
    unittest.main()
