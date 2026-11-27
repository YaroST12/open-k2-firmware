# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""tools/hotfill.py: map / nm parsing, the rank and the whole-level selection of the zero-wait fill."""
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import hotfill as h  # noqa: E402

MAP = """
.isr_vector     0x08003800      0x130
 *(.isr_vector)
.text           0x08004404    0x10000
 .fwid          0x08004404       0x30 /tmp/cc1.ltrans0.ltrans.o
 .text.hot.a.cpp:1
                0x08004434       0x40 /tmp/cc1.ltrans0.ltrans.o
 .text.big      0x08004500      0x100 /tmp/cc1.ltrans0.ltrans.o
 .text.small    0x08004600       0x10 /tmp/cc1.ltrans0.ltrans.o
 .text.shared   0x08004610       0x20 /tmp/cc1.ltrans0.ltrans.o
 .text._ZN2k27systick8delay_usEm
                0x08004630       0x30 /tmp/cc1.ltrans0.ltrans.o
 .text.startup.main
                0x08004660       0x20 /tmp/cc1.ltrans0.ltrans.o
 .text          0x08004680       0x40 /usr/lib/gcc/arm-none-eabi/14.2.1/thumb/libgcc.a(_udivsi3.o)
 .text.far      0x080046c0       0x10 /tmp/cc1.ltrans0.ltrans.o
 .text._ZZ3hotvENKUlvE_clEv
                0x080046d0       0x10 /tmp/cc1.ltrans0.ltrans.o
 .text.zero     0x080046e0        0x0 /tmp/cc1.ltrans0.ltrans.o
 .text._ZN2k23foo4pollEv
                0x080046e0      0x200 /tmp/cc1.ltrans0.ltrans.o
.preinit_array  0x08014404        0x0
 .text.notme    0x08014404       0x10 x.o
"""

NM = """08004434 T __hot_start
08004474 T __hot_end
08004434 00000040 T _Z3hotv
08004500 00000100 t big
08004600 00000010 t small
08004610 00000020 t shared
08004630 00000030 t _ZN2k27systick8delay_usEm
08004660 00000020 T main
08004680 00000040 T __udivsi3
080046c0 00000010 t far
080046d0 00000010 t _ZZ3hotvENKUlvE_clEv
080046e0 00000200 T _ZN2k23foo4pollEv
"""

EDGES = {"_Z3hotv": {"big", "small", "shared", "_ZN2k27systick8delay_usEm", "main", "__udivsi3", "_ZN2k23foo4pollEv"},
         "small": {"shared", "far"}, "big": {"shared"}}


class Parse(unittest.TestCase):
    def test_map_reads_the_text_section_only_with_split_lines(self):
        secs = h.parse_map(MAP)
        names = [s[0] for s in secs]
        self.assertEqual(names[:2], [".fwid", ".text.hot.a.cpp:1"])
        self.assertNotIn(".text.zero", names)
        self.assertNotIn(".text.notme", names)
        self.assertIn((".text._ZN2k27systick8delay_usEm", 0x08004630, 0x30, "/tmp/cc1.ltrans0.ltrans.o"), secs)

    def test_archive_member_pattern_for_a_generic_section(self):
        secs = {s[0] if s[0] != ".text" else "lib": s for s in h.parse_map(MAP)}
        self.assertEqual(h.pattern(secs["lib"]), "*libgcc.a:_udivsi3.o(.text)")
        self.assertEqual(h.pattern(secs[".text.big"]), "*(.text.big)")


class Rank(unittest.TestCase):
    def ranked(self):
        funcs, syms = h.parse_nm(NM)
        secs = sorted(h.parse_map(MAP), key=lambda s: (s[1], s[0]))
        return h.rank(secs, funcs, syms, EDGES)

    def test_order_lambda_first_then_distance_fanin_size_class(self):
        order = [s[0] for _, s in self.ranked()]
        # distance 1: the poll entry point first, then callees of the K2_HOT-marked _Z3hotv by size class
        # (0x10 < 0x20 < 0x40 < 0x100); "far" is at distance 2
        self.assertEqual(order, [".text._ZZ3hotvENKUlvE_clEv", ".text._ZN2k23foo4pollEv", ".text.small", ".text.shared",
                                 ".text", ".text.big", ".text.far"])

    def test_code_an_interrupt_reaches_joins_level_zero(self):
        funcs, syms = h.parse_nm(NM)
        secs = sorted(h.parse_map(MAP), key=lambda s: (s[1], s[0]))
        r = h.rank(secs, funcs, syms, dict(EDGES, SysTick_Handler={"small"}))
        # all it reaches (small calls far and shared), by size class then name; then distance 1 as before
        self.assertEqual([(k[0], s[0]) for k, s in r[:5]],
                         [(0, ".text._ZZ3hotvENKUlvE_clEv"), (0, ".text.far"), (0, ".text.small"), (0, ".text.shared"),
                          (1, ".text._ZN2k23foo4pollEv")])

    def test_delay_startup_and_hot_sections_are_never_listed(self):
        names = {s[0] for _, s in self.ranked()}
        self.assertNotIn(".text._ZN2k27systick8delay_usEm", names)
        self.assertNotIn(".text.startup.main", names)
        self.assertNotIn(".text.hot.a.cpp:1", names)

    def test_selection_keeps_whole_levels_until_the_room_is_covered(self):
        r = self.ranked()
        sel, total = h.select(r, 0x10)
        self.assertEqual([k[0] for k, _ in sel], [0])          # the lambda level alone covers 16 B
        sel, total = h.select(r, 0x11)
        self.assertEqual([k[0] for k, _ in sel], [0, 1, 1, 1, 1, 1])
        self.assertEqual(total, 0x10 + 0x200 + 0x10 + 0x20 + 0x40 + 0x100)
        self.assertEqual(len(h.select(r, 10 ** 6)[0]), len(r))


if __name__ == "__main__":
    unittest.main()
