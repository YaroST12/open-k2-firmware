# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""tools/ripple_scope.py: the firmware's answers (tests/fixtures/ripple_vectors.txt) and the PA1 to VBUS calibration."""
import math
import random
import sys
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))

import k2_remote as kr
import ripple_scope as rs


def cases():
    out = []
    for line in (ROOT / "tests/fixtures/ripple_vectors.txt").read_text().splitlines():
        key, _, rest = line.partition(" ")
        if key == "case":
            name, *nums = rest.split()
            out.append({"name": name, **dict(zip(("tb", "period", "vref", "w", "h"), map(int, nums)))})
        elif key == "s":
            out[-1]["s"] = [int(v) for v in rest.split()]
        elif key != "#":
            out[-1][key] = rest
    return out


class Vectors(unittest.TestCase):
    def test_the_firmwares_answers(self):
        self.assertEqual(len(cases()), 8)
        for c in cases():
            with self.subTest(c["name"]):
                st = rs.analyze(c["s"], c["period"], c["tb"])
                self.assertEqual(" ".join(str(st[k]) for k in ("lo", "hi", "mean", "win", "start", "trig", "ms", "freq")), c["shot"])
                self.assertEqual("|".join(rs.fmt(rs.readout(st, c["vref"]))), c["text"])
                peak = rs.to_mv(max(st["hi"] * 16 - st["mean"], st["mean"] - st["lo"] * 16), c["vref"])
                div = rs.auto_div(peak)
                self.assertEqual(f"{peak} {div} {rs.auto_timebase(c['tb'], st['freq'])}", c["auto"])
                cols = rs.project(c["s"], st, rs.make_row(st["mean"], div, c["vref"], c["h"]), c["w"])
                self.assertEqual(" ".join(f"{a}-{b}" for a, b in cols), c["cols"])


class FakeK2:
    """VBUS with a burst ripple, PA1 with counts_per_v of it (AC coupled: no DC, no drift), the INA with its own averages."""

    def __init__(self, counts_per_v=100.0, ripple_mv=400, hz=37.0, drift_mv_s=0.0, wander=0.0):
        self.t, self.k, self.mv, self.hz, self.drift, self.wander = 0.0, counts_per_v, ripple_mv, hz, drift_mv_s, wander
        self.rng = random.Random(1)
        self.noise = [self.rng.gauss(0, 1.5) for _ in range(4099)]
        w = 2 * math.pi * hz
        self.step = [(math.cos(w * i * 16.8e-6), math.sin(w * i * 16.8e-6)) for i in range(512)]

    def ac(self, t):
        return self.mv / 2 * math.sin(2 * math.pi * self.hz * t)

    def monotonic(self):
        return self.t

    def capture(self, _link, payload):
        assert payload == b"\x07"
        self.t += 0.03 + self.rng.random() * 0.01
        k = self.k * (1 + self.wander * self.t / 60)
        w = 2 * math.pi * self.hz * self.t
        a, b, at = k * self.mv / 2000 * math.sin(w), k * self.mv / 2000 * math.cos(w), self.rng.randrange(4099 - 512)
        s = [min(max(round(2056 + a * c + b * d + e), 0), 4095) for (c, d), e in zip(self.step, self.noise[at:at + 512])]
        return {"samples": s, "period_ns": 16800}

    def call(self, cmd, payload=b""):
        if cmd == kr.CMD_ADC_RAW:
            return mock.Mock(payload=b"\x01" + bytes(20) + b"\x00\x02" * 6 + (1489).to_bytes(2, "little"))
        assert cmd == kr.CMD_GET_STATE
        self.t += 0.004 + self.rng.random() * 0.01
        at = self.t - self.rng.random() * 0.02      # the last value of a 20 ms poll
        mean = sum(self.ac(at - i * 0.0005) for i in range(9)) / 9
        mv = round((9000 + mean + self.drift * at) / 1.25) * 1.25
        return mock.Mock(payload=bytes(8) + int(mv).to_bytes(4, "little") + bytes(12))


def run(k2, seconds="30"):
    a = kr.build_parser().parse_args(["ripple-cal", "--seconds", seconds])
    with mock.patch.object(kr, "_ripple_capture", k2.capture), mock.patch.object(kr.time, "monotonic", k2.monotonic):
        return kr.COMMANDS["ripple-cal"](k2, a)


class Calibration(unittest.TestCase):
    def test_a_known_factor_is_found(self):
        r = run(FakeK2(counts_per_v=100))
        self.assertTrue(r["calibrated"], r)
        self.assertAlmostEqual(r["counts_per_volt"], 100, delta=6)
        self.assertAlmostEqual(r["gain_num"] / r["gain_den"], 1000 / (100 * 1200 / 1489), delta=0.8)
        self.assertIn("kGainNum", kr.render("ripple-cal", r))

    def test_a_drift_of_vbus_does_not_count(self):
        r = run(FakeK2(counts_per_v=100, drift_mv_s=20))
        self.assertTrue(r["calibrated"], r)
        self.assertAlmostEqual(r["counts_per_volt"], 100, delta=8)

    def test_a_small_swing_is_refused(self):
        r = run(FakeK2(ripple_mv=100))
        self.assertFalse(r["calibrated"])
        self.assertNotIn("gain_num", r)
        self.assertRegex(kr.render("ripple-cal", r), r"NOT CALIBRATED: VBUS moved only \d+ mV")

    def test_drift_without_ripple_is_refused(self):
        r = run(FakeK2(ripple_mv=2, drift_mv_s=50))
        self.assertFalse(r["calibrated"])

    def test_clipping_disagreement_and_a_short_run_are_refused(self):
        self.assertIn("end of its range", run(FakeK2(counts_per_v=12000))["refused"][0])
        self.assertIn("disagree", " ".join(run(FakeK2(wander=2.0))["refused"]))
        self.assertIn("too few readings", run(FakeK2(), "2")["refused"][0])


if __name__ == "__main__":
    unittest.main()
