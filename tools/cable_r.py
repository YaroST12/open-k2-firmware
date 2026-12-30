# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Resistance of a cable in the WITRN CT003 four-wire load, from the GET_STATE fields (`k2_remote.py cable-r`).

The rules of include/k2/pd/cable_kelvin.hpp; tests/fixtures/cable_kelvin.txt holds the vectors both pass. GET_STATE's current is a
2.5 s mean, so a value needs samples that agree within 2 % over SETTLE_S: never one from the ramp after the press.
"""
import math

SETTLE_S, MIN_SAMPLES = 0.6, 4
RAMP_S = 4.0            # after the press the mean current climbs for 2.5 s: that long, "no kit" is not said yet
POLL_S = 0.15


def usable(st):
    return bool(st.get("pm_online") and st.get("adc_valid") and not st.get("pd_valid") and st.get("busy", "none") == "none")


def is_kit(st):
    v, i, dp, dm = st["vbus_mv"], abs(st["current_ma"]), st["dp_mv"], st["dm_mv"]
    return (4500 <= v <= 5500 and 450 <= i <= 1300 and 0 <= dm <= 100 and dp - dm >= 10 and dp < 3000
            and not 450 <= dp <= 750 and 46 * i <= (v - dp) * 10 <= 53 * i)


def idle(st):
    """5 V and no load with both lines at 0 V: how the kit reads with a cable in and the button up. A plain supply can look the same."""
    return 4500 <= st["vbus_mv"] <= 5500 and abs(st["current_ma"]) < 50 and st["dp_mv"] <= 20 and st["dm_mv"] <= 20


def compute(samples):
    """{total,vbus,gnd}_mohm; the legs are None when not exactly one CC line lies well between D- and D+."""
    ma = sum(abs(s["current_ma"]) for s in samples)
    drop = sum(s["dp_mv"] - s["dm_mv"] for s in samples)
    taps = [cc for cc in (sum(s[k] - s["dm_mv"] for s in samples) for k in ("cc1_mv", "cc2_mv")) if drop <= cc * 5 <= drop * 4]
    mohm = lambda mv: math.floor(mv * 1000 / ma + 0.5)
    total, gnd = mohm(drop), mohm(taps[0]) if len(taps) == 1 else None
    return {"total_mohm": total, "vbus_mohm": None if gnd is None else total - gnd, "gnd_mohm": gnd}


class Meter:
    """Feed one state at a time; `value` is the last steady result, None once a sample leaves the window."""
    def __init__(self):
        self.value, self.win = None, []

    def add(self, t, st):
        if not (usable(st) and is_kit(st)):
            self.value, self.win = None, []
            return None
        i, dp = abs(st["current_ma"]), st["dp_mv"]
        if self.win:
            i0, dp0 = abs(self.win[0][1]["current_ma"]), self.win[0][1]["dp_mv"]
            if abs(i - i0) * 50 > i0 or abs(dp - dp0) * 50 > dp0 + 400:
                self.value, self.win = None, []
        self.win.append((t, st))
        if len(self.win) >= MIN_SAMPLES and t - self.win[0][0] >= SETTLE_S:
            self.value, self.win = compute([s for _, s in self.win]), []
        return self.value


def measure(read, clock, sleep, wait_s, say=lambda text: None):
    """Poll read() until a value, "no kit", or wait_s with the button up ("press the button")."""
    m, end, load_t, asked = Meter(), clock() + wait_s, None, False
    while True:
        t, st = clock(), read()
        out = {k: st.get(k) for k in ("vbus_mv", "current_ma", "dp_mv", "dm_mv", "cc1_mv", "cc2_mv")}
        if "dp_mv" not in st or not usable(st):
            return {"state": "no kit", **out}
        value = m.add(t, st)
        if value:
            return {"state": "value", **value, **out}
        if idle(st):
            load_t = None
            if t >= end:
                return {"state": "press the button", **out}
            if not asked:
                say("press the button")
                asked = True
        else:   # a load, or lines that float: the ramp gets its time, then this is not the kit
            load_t = t if load_t is None else load_t
            if t - load_t >= RAMP_S:
                return {"state": "no kit", **out}
        sleep(POLL_S)


def render(r):
    if r["state"] == "value":
        legs = "" if r["gnd_mohm"] is None else f" (VBUS {r['vbus_mohm']}, GND {r['gnd_mohm']})"
        return f"cable {r['total_mohm']} mOhm{legs}"
    if r["state"] == "press the button":
        return "press the button: 5 V, no load. Cable in the CT003 first"
    return "no kit: this is not a CT003 load with a cable in it"
