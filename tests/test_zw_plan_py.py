# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""tools/zw_plan.py: heat per input section, the window plan and the linker script it writes (no ELF needed)."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))

import zw_plan

# (name, address, size, file) as zw_place.parse_map returns them, address-sorted
SECS = [
    (".text.hot.kit.cpp:12", 0x08004440, 0x100, "a.o"),
    (".rodata.hot.text.cpp:3", 0x08004540, 0x40, "a.o"),
    (".text.cold_a", 0x08030000, 0x200, "a.o"),
    (".text.cold_b", 0x08030200, 0x80, "a.o"),
    (".text._ZN2k27systick8delay_usEm", 0x08030280, 0x40, "a.o"),
    (".text.slow_hot", 0x08050000, 0x40, "a.o"),
    (".text.bank2", 0x08090000, 0x40, "a.o"),
]


class Heat(unittest.TestCase):
    def test_normalised_by_zone_and_idle(self):
        addrs = [0x08004450, 0x08004450, 0x08050010, 0x08050010, 0x08090000, 0x08004460, 0x20000100]
        h, n, idle, outside = zw_plan.heat(SECS, addrs, 2.0, 4.0, {0x08004460})
        self.assertEqual(n[0], 2)
        self.assertAlmostEqual(h[5], 1.0)    # two bank-1 samples at 2x = one window-speed sample
        self.assertAlmostEqual(h[6], 0.25)
        self.assertEqual((idle, outside), (1, 1))

    def test_plan_keeps_must_then_densest_within_budget(self):
        h = {0: 10.0, 5: 4.0, 2: 1.0}
        kept, used = zw_plan.plan(SECS, h, 0x100 + 0x40 + 0x40)
        self.assertEqual(sorted(kept), [0, 1, 5])   # the K2_HOT_DATA table always, then kit (0.04/B), slow_hot (0.06/B) fit
        self.assertEqual(used, 0x180)

    def test_pattern_escapes_colons(self):
        self.assertEqual(zw_plan.ld_pattern(SECS[0]), "*(.text.hot.kit.cpp?12)")


class Ld(unittest.TestCase):
    LINK = ("    __hot_start = .;\n    /* K2_HOT_BLOCK_BEGIN: x */\n    *(.text.hot .text.hot.*)\n    /* K2_HOT_BLOCK_END */\n"
            "    __hot_end = .;\n    /* K2_HOT_FILL_BEGIN: y */\n    INCLUDE hotfill.ld\n    /* K2_HOT_FILL_END */\n    *(.text*)\n")

    def test_kept_block_and_unsampled_padding(self):
        text = zw_plan.emit_ld(self.LINK, SECS, [0, 1], {0: 3.0, 5: 1.0}, 0x08020000, 0x08040000)
        self.assertIn("*(.text.hot.kit.cpp?12)", text)
        self.assertIn('ASSERT(__zw_kept_end <= 0x08020000', text)
        self.assertNotIn("INCLUDE hotfill.ld", text)
        fill = text.split("K2_HOT_FILL_BEGIN")[1]
        pad, past = fill.split('__zw_pad_end = .;')
        self.assertIn("*(.text.bank2)", pad)       # never sampled and already past today's window
        self.assertNotIn("cold_a", pad)             # today's window code: as padding it would stay fast
        self.assertNotIn("slow_hot", pad)         # sampled: it must stay past the window ...
        self.assertIn("*(.text.slow_hot)", past)  # ... right after it, where a smaller window's fill would put it
        self.assertNotIn("delay_us", fill)        # timed at wait-state speed
        self.assertIn("*(.text*)", text)


if __name__ == "__main__":
    unittest.main()
