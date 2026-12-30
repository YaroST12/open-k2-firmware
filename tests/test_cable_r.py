# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""k2_remote cable-r: the shared vectors, the current's ramp, the words it answers with, and the wire."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))

import cable_r
import k2_remote as kr


def cases():
    for line in (Path(__file__).parent / "fixtures" / "cable_kelvin.txt").read_text().splitlines():
        if line and not line.startswith("#"):
            name, *v = line.split()
            v = [float(x) for x in v]
            st = dict(zip(("vbus_mv", "current_ma", "dp_mv", "dm_mv", "cc1_mv", "cc2_mv"), v))
            yield name, {**st, "pm_online": True, "adc_valid": bool(v[6]), "pd_valid": False}, tuple(int(x) for x in v[7:])


CASES = {name: (st, want) for name, st, want in cases()}


class Bench:
    """A clock and a K2 whose state follows it."""
    def __init__(self, state_at):
        self.t, self.state_at, self.said = 0.0, state_at, []

    def run(self, wait_s=10):
        def sleep(s):
            self.t += s
        return cable_r.measure(lambda: self.state_at(self.t), lambda: self.t, sleep, wait_s, self.said.append)


class CableR(unittest.TestCase):
    def test_vectors(self):
        self.assertGreater(len(CASES), 20)
        for name, (st, want) in CASES.items():
            m = cable_r.Meter()
            for k in range(8):
                m.add(k * 0.15, st)
            got = m.value and tuple(m.value[k] or 0 for k in ("total_mohm", "vbus_mohm", "gnd_mohm"))
            self.assertEqual(got or (0, 0, 0), want, name)

    def test_press_and_ramp(self):
        idle, full = CASES["idle_cable_in"][0], CASES["anker_240w_1m5"][0]

        def at(t):
            return idle if t < 2 else {**full, "current_ma": full["current_ma"] * min(1.0, (t - 2) / 2.5)}
        b = Bench(at)
        r = b.run()
        self.assertEqual((r["state"], b.said), ("value", ["press the button"]))
        self.assertAlmostEqual(r["total_mohm"], 91, delta=1)
        self.assertGreater(b.t, 4.3)   # not from the ramp
        self.assertRegex(cable_r.render(r), r"^cable 9\d mOhm \(VBUS \d+, GND \d+\)$")

    def test_words(self):
        r = Bench(lambda t: CASES["idle_cable_in"][0]).run(2)
        self.assertIn("press the button", cable_r.render(r))
        for name in ("supply_9v", "phone_dcp_short", "idle_no_cable", "not_usable", "phone_bc12_or_qc5"):
            self.assertIn("no kit", cable_r.render(Bench(lambda t: CASES[name][0]).run()), name)
        kit = CASES["usb4_80g"][0]
        for bad in ({"pd_valid": True}, {"pm_online": False}, {"busy": "qc-trigger"}):
            self.assertEqual(Bench(lambda t: {**kit, **bad}).run()["state"], "no kit")
        self.assertEqual(cable_r.render(Bench(lambda t: CASES["no_tap"][0]).run()), "cable 91 mOhm")

    def test_over_the_wire(self):
        u16 = lambda *v: b"".join(x.to_bytes(2, "little") for x in v)
        i32 = lambda *v: b"".join(x.to_bytes(4, "little", signed=True) for x in v)
        state = bytes([3, 0, 0, 0, 0, 3, 1, 0]) + i32(5297, -1059, -5609, 0) + u16(74, 13, 11, 32, 5000, 250) + bytes([0, 1])

        class Link:
            def call(self, cmd, payload=b""):
                assert cmd == kr.CMD_GET_STATE
                if payload:
                    raise kr.RemoteError(kr.STATUS_BAD_ARG, cmd)
                return type("R", (), {"payload": state})
        a = kr.build_parser().parse_args(["--json", "cable-r"])
        r = kr.COMMANDS[a.command](Link(), a)
        self.assertEqual((r["state"], r["total_mohm"], r["vbus_mohm"], r["gnd_mohm"]), ("value", 58, 40, 18))
        self.assertEqual(kr.render("cable-r", r), "cable 58 mOhm (VBUS 40, GND 18)")


if __name__ == "__main__":
    unittest.main()
