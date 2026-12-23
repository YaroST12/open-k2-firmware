# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""tools/zw_place.py: map / nm parsing, the hot-list match and the two linker fragments."""
import pathlib
import re
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import zw_place as z  # noqa: E402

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


LIST = """# comment
P 0.0 64 _Z3hotv
H 9.0 16 small   # trailing comment
H 5.0 32 shared.lto_priv.3
H 4.0 48 _ZN2k27systick8delay_usEm
H 3.0 32 main
H 2.0 64 __udivsi3
H 1.0 8 gone
H 0.5 64 _Z3hotv
"""


class Parse(unittest.TestCase):
    def test_map_reads_the_text_section_only_with_split_lines(self):
        secs = z.parse_map(MAP)
        names = [s[0] for s in secs]
        self.assertEqual(names[:2], [".fwid", ".text.hot.a.cpp:1"])
        self.assertNotIn(".text.zero", names)
        self.assertNotIn(".text.notme", names)
        self.assertIn((".text._ZN2k27systick8delay_usEm", 0x08004630, 0x30, "/tmp/cc1.ltrans0.ltrans.o"), secs)

    def test_patterns(self):
        secs = {s[0] if s[0] != ".text" else "lib": s for s in z.parse_map(MAP)}
        self.assertEqual(z.pattern(secs["lib"]), "*libgcc.a:_udivsi3.o(.text)")
        self.assertEqual(z.pattern(secs[".text.big"]), "*(.text.big)")
        self.assertEqual(z.pattern(secs[".text.hot.a.cpp:1"]), "*(.text.hot.a.cpp?1)")
        self.assertIsNone(z.pattern((".fwid", 0, 4, "/tmp/cc1.ltrans0.ltrans.o")))

    def test_list_reads_kinds_and_skips_comments(self):
        entries = z.read_list(LIST)
        self.assertEqual(entries[0], ("P", 0.0, 64, "_Z3hotv"))
        self.assertEqual(entries[1], ("H", 9.0, 16, "small"))
        self.assertEqual(len(entries), 8)


class Resolve(unittest.TestCase):
    def run_it(self, extra=()):
        funcs, _ = z.parse_nm(NM)
        secs = sorted(z.parse_map(MAP), key=lambda s: (s[1], s[0]))
        pins, ranked, missing = z.resolve(z.read_list(LIST), secs, funcs, extra)
        return secs, [secs[i][0] for i in pins], [secs[i][0] for i in ranked], missing

    def test_pins_take_their_lambdas_and_ranked_keeps_list_order(self):
        _, pins, ranked, missing = self.run_it()
        self.assertEqual(pins, [".text.hot.a.cpp:1", ".text._ZZ3hotvENKUlvE_clEv"])
        # suffix-free match (shared.lto_priv.3), delay_us and .text.startup never placed, a pin not repeated in the fill
        self.assertEqual(ranked, [".text.small", ".text.shared", ".text"])
        self.assertEqual([m[3] for m in missing], ["_ZN2k27systick8delay_usEm", "main", "gone"])

    def test_tier0_names_join_the_pins(self):
        _, pins, ranked, _ = self.run_it(extra={"far"})
        self.assertIn(".text.far", pins)
        self.assertNotIn(".text.far", ranked)

    def test_fragment_dedupes_and_escapes(self):
        secs, _, _, _ = self.run_it()
        idx = [i for i, s in enumerate(secs) if s[0] in (".text.hot.a.cpp:1", ".text.big")]
        text = z.fragment("x", secs, idx + idx)
        self.assertEqual(text.splitlines()[1:], ["*(.text.hot.a.cpp?1)", "*(.text.big)"])


class Match(unittest.TestCase):
    """--match: the selftest image copies the shipping image's window fill, pads to the window end, then the rest."""
    REF = ("0800f000 T __hot_fill_start\n"
           "0800f000 00000010 t small\n"            # in the window: kept, in the reference's order
           "0800f010 00000200 T _ZN2k23foo4pollEv\n"
           "0803ff00 00000200 t big.isra.0\n"       # crosses 0x08040000: last, at its reference address
           "08040100 00000010 t far\n")             # past the window in the reference: not copied

    # a listed copy the reference inlines (no _ZN2k23cpyEv there), reached from a selftest check
    # and two selftest bodies, rank 01 too big for a tight slack, rank 02 small
    MAP2 = MAP.replace(".preinit_array", " .text.hot.b.cpp:2\n                0x080048e0       0x1e /tmp/cc1.ltrans0.ltrans.o\n"
                       " .text.selftest_body.02_b\n                0x08004900       0x40 /tmp/cc1.ltrans0.ltrans.o\n"
                       " .text.selftest_body.01_a\n                0x08004940      0x300 /tmp/cc1.ltrans0.ltrans.o\n"
                       ".preinit_array")
    NM2 = NM + "080048e0 0000001e t _ZN2k23cpyEv\n"
    EDGES = {"_ZN2k28selftest12_GLOBAL__N_19check_xERNS1_3OutE": ["_ZN2k23cpyEv", "small"]}

    def fill(self, syms=None, pinned=(), deadline=(), listed=True, reached=(".text._ZN2k23foo4pollEv",)):
        funcs, _ = z.parse_nm(self.NM2)
        secs = sorted(z.parse_map(self.MAP2), key=lambda s: (s[1], s[0]))
        # the copy candidate is listed (an H entry): only the profile's code is copied, no K2_HOT mark is read
        entries = z.read_list(LIST) + ([("H", 1.0, 0x1e, "_ZN2k23cpyEv")] if listed else [])
        pins, ranked, _ = z.resolve(entries, secs, funcs)
        items, n, lost, (placed, left), self.bodies, _ = z.match_fill(self.REF, secs, funcs, pins, ranked, 0x08004404,
                                                                      self.EDGES, syms, pinned, deadline,
                                                                      [i for i, s in enumerate(secs) if s[0] in reached])
        return z.fragment("x", secs, items).splitlines()[1:], n, lost, placed, left

    def test_bodies_follow_the_copies_in_rank_order_skipping_what_does_not_fit(self):
        # room 0x68 after the fill of the last link (16 B margin): the 0x20 copy, then 01_a (0x300) skipped, 02_b placed
        # (each body also needs the 28 B worst-case alignment pad: 0x84 in all)
        lines, _, _, placed, left = self.fill({"__zw_match_inside_end": 0x0803ff00 - 0x10 - 0x84})
        self.assertEqual((placed, left, self.bodies), (1, 0, (1, 1)))
        self.assertEqual(lines[2:6], ["__zw_match_inside_end = .;", "*(.text.hot.b.cpp?2)", ". = ALIGN(32);",
                                      "*(.text.selftest_body.02_b)"])

    def test_code_no_check_reaches_makes_room_for_the_bodies(self):
        # poll (0x200, not listed, not reached) goes past the window, between the markers; small is listed and stays
        lines = self.fill(reached=())[0]
        lo, hi = lines.index("__st_evict_start = .;"), lines.index("__st_evict_end = .;")
        self.assertEqual(lines[lo + 1:hi], ["*(.text._ZN2k23foo4pollEv)"])
        self.assertLess(lines.index("*(.text.small)"), lines.index("__zw_match_inside_end = .;"))
        self.assertGreater(lo, next(i for i, l in enumerate(lines) if "0x08040000" in l))
        # the choice does not depend on the slack of the link it reads: a relink keeps it
        for at in (0x08030000, 0x0803ff00 - 0x20):
            again = self.fill({"__zw_match_inside_end": at}, reached=())[0]
            self.assertEqual(again[again.index(lines[lo]):again.index(lines[hi]) + 1], lines[lo:hi + 1])

    def test_reached_code_never_leaves_the_window(self):
        lines = self.fill()[0]
        self.assertNotIn("__st_evict_start = .;", lines)
        self.assertLess(lines.index("*(.text._ZN2k23foo4pollEv)"), lines.index("__zw_match_inside_end = .;"))

    def test_every_body_in_the_slack_starts_on_a_32_byte_boundary(self):
        lines = self.fill({"__hot_fill_start": 0x0800f000})[0]
        bodies = [i for i, l in enumerate(lines) if l.startswith("*(.text.selftest_body.")]
        self.assertEqual(len(bodies), 2)
        for i in bodies:
            self.assertEqual(lines[i - 1], ". = ALIGN(32);")
        self.assertEqual(z.BODY_ALIGN, 32)

    def test_the_alignment_pad_counts_against_the_room(self):
        # 02_b is 0x40: with the 28 B worst-case pad it needs 0x5c; the copy takes 0x20 of the 0x68 first
        self.fill({"__zw_match_inside_end": 0x0803ff00 - 0x10 - 0x5c})
        self.assertEqual(self.bodies, (0, 2))
        self.fill({"__zw_match_inside_end": 0x0803ff00 - 0x10 - 0x5c - 0x20})
        self.assertEqual(self.bodies, (1, 1))

    def test_a_deadline_body_is_placed_before_a_hot_one_of_a_lower_rank(self):
        room = {"__zw_match_inside_end": 0x0803ff00 - 0x10 - 0x320 - 0x1c - 0x20}
        self.fill(room)
        self.assertEqual(self.bodies, (1, 1))
        self.assertIn("*(.text.selftest_body.01_a)", self.fill(room)[0])        # rank order: a takes the room
        lines = self.fill(room, deadline={"b"})[0]
        self.assertIn("*(.text.selftest_body.02_b)", lines)
        self.assertNotIn("*(.text.selftest_body.01_a)", lines)

    def test_an_unlisted_function_is_never_copied(self):
        _, _, _, placed, left = self.fill({"__zw_match_inside_end": 0x0803ff00 - 0x10 - 0x68}, listed=False)
        self.assertEqual((placed, left), (0, 0))

    def test_no_room_known_leaves_the_copies_out(self):
        _, _, _, placed, left = self.fill()
        self.assertEqual((placed, left), (0, 1))
        _, _, _, placed, left = self.fill({"__hot_fill_start": 0x0803ff00 - 0x210 - 0x20})
        self.assertEqual((placed, left), (0, 1))    # 0x210 of fill, 64 B margin on a fresh link: 30 B do not fit

    def test_a_fresh_link_counts_the_pins_it_has_not_placed(self):
        # pins: .text.hot.a.cpp:1 (0x40, inside NM's hot block) and the lambda (0x10, at 0x080046d0, outside it).
        # room 0x38 after 0x210 of fill and the 64 B margin, less the lambda: 0x28, the 0x20 copy fits
        base = {"__hot_fill_start": 0x0803ff00 - 0x210 - 0x40 - 0x38, "__hot_start": 0x08004434}
        _, _, _, placed, _ = self.fill(dict(base, __hot_end=0x08004474))
        self.assertEqual(placed, 1)
        base["__hot_fill_start"] += 0x10                                  # 0x18 left
        _, _, _, placed, _ = self.fill(dict(base, __hot_end=0x08004474))
        self.assertEqual(placed, 0)
        _, _, _, placed, _ = self.fill(dict(base, __hot_end=0x08004700))  # the lambda inside too: 0x28 again
        self.assertEqual(placed, 1)

    def test_reference_order_then_padding_then_the_list(self):
        lines, n, lost, placed, left = self.fill({"__hot_fill_start": 0x0800f000})
        self.assertEqual((placed, left, self.bodies), (1, 0, (2, 0)))
        self.assertEqual(lines, ["*(.text.small)", "*(.text._ZN2k23foo4pollEv)", "__zw_match_inside_end = .;",
                                 "*(.text.hot.b.cpp?2)", ". = ALIGN(32);", "*(.text.selftest_body.01_a)",
                                 ". = ALIGN(32);", "*(.text.selftest_body.02_b)",
                                 "__zw_match_end = .;   /* link.ld asserts it inside the window */",
                                 ". = MAX(., 0x3bafc);   /* 0x0803ff00 */", "*(.text.big)",
                                 ". = MAX(., 0x3bbfc);   /* 0x08040000 */", "*(.text.shared)",
                                 "*libgcc.a:_udivsi3.o(.text)"])
        self.assertEqual((n, lost), (3, 0))

    def test_the_pinned_closure_follows_the_window_on_a_boundary(self):
        secs = sorted(z.parse_map(self.MAP2), key=lambda s: (s[1], s[0]))
        names = [s[0] for s in secs]
        # .text.small sits in the window (the reference's fill): dropped; .text.shared leaves the list's overflow for the block
        lines = self.fill({"__hot_fill_start": 0x0800f000}, [names.index(".text.shared"), names.index(".text.small")])[0]
        i = lines.index(". = MAX(., 0x3bbfc);   /* 0x08040000 */")
        self.assertEqual(lines[i + 1:], [". = ALIGN(0x1000);   /* an absolute boundary */", "__st_pin_start = .;",
                                         ". = ALIGN(32);", "*(.text.shared)", "__st_pin_end = .;",
                                         "*libgcc.a:_udivsi3.o(.text)"])
        self.assertNotIn("__st_pin_start = .;", self.fill({"__hot_fill_start": 0x0800f000})[0])

    def test_a_reference_without_placement_fails(self):
        with self.assertRaises(SystemExit):
            z.match_fill("08004000 00000010 t small\n", [], [], [], [], 0)


class Pin(unittest.TestCase):
    """The deadline checks' cold closure: calls and literal words, through code only; a word counts only at a symbol's exact address."""
    MAP = """
.text           0x08004404    0x50000
 .text._ZN2k22pd4fastEv
                0x08005000       0x10 /tmp/cc1.ltrans0.ltrans.o
 .text.selftest_body.02_pd_codec
                0x08040100       0x40 /tmp/cc1.ltrans0.ltrans.o
 .text._ZN2k22pd9parse_vdmEv
                0x08040200       0x20 /tmp/cc1.ltrans0.ltrans.o
 .text._ZN2k22pd4coldEv
                0x08040300       0x10 /tmp/cc1.ltrans0.ltrans.o
 .rodata._ZN2k23tabE
                0x08040400       0x10 /tmp/cc1.ltrans0.ltrans.o
 .rodata._ZN2k24junkE
                0x08040410       0x10 /tmp/cc1.ltrans0.ltrans.o
 .text._ZN2k25otherEv
                0x08040500       0x10 /tmp/cc1.ltrans0.ltrans.o
 .text.selftest_body.05_power
                0x08040600       0x20 /tmp/cc1.ltrans0.ltrans.o
 .text._ZN2k23powEv
                0x08040700       0x10 /tmp/cc1.ltrans0.ltrans.o
"""
    CODEC = "_ZN2k28selftest12_GLOBAL__N_114check_pd_codecERNS1_3OutE"
    POWER = "_ZN2k28selftest12_GLOBAL__N_111check_powerERNS1_3OutE"
    NM = (f"08005001 00000010 t _ZN2k22pd4fastEv\n08040101 00000040 t {CODEC}\n08040201 00000020 t _ZN2k22pd9parse_vdmEv\n"
          "08040301 00000010 t _ZN2k22pd4coldEv\n08040400 00000010 t _ZN2k23tabE\n08040410 00000010 t _ZN2k24junkE\n"
          f"08040501 00000010 t _ZN2k25otherEv\n08040601 00000020 t {POWER}\n08040701 00000010 t _ZN2k23powEv\n")
    DIS = "\n".join([
        f"08040100 <{CODEC}>:",
        " 8040100:\tf000 f800 \tbl\t8005000 <_ZN2k22pd4fastEv>",
        " 8040110:\t08040201 \t.word\t0x08040201",          # an opaque() call: the Thumb address
        "",
        "08005000 <_ZN2k22pd4fastEv>:",
        " 8005000:\tf000 f800 \tb.w\t8040300 <_ZN2k22pd4coldEv>",
        "",
        "08040300 <_ZN2k22pd4coldEv>:",
        " 804030c:\t08040400 \t.word\t0x08040400",          # the table's address
        "",
        "08040410 <_ZN2k24junkE>:",
        " 8040410:\tf000 f800 \tbl\t8040500 <_ZN2k25otherEv>",   # a table read as code: never followed
        "",
        f"08040600 <{POWER}>:",
        " 8040600:\tf000 f800 \tbl\t8040700 <_ZN2k23powEv>",
    ])

    def closure(self, checks, nm=None, dis=None):
        funcs, _ = z.parse_nm(nm or self.NM)
        secs = sorted(z.parse_map(self.MAP), key=lambda s: (s[1], s[0]))
        at = {}
        for a, _, n in funcs:
            at.setdefault(a, n)
            at.setdefault(a & ~1, n)
        refs = z.code_refs(dis or self.DIS, at, z.inside_of(funcs))
        return [secs[i][0] for i in z.pin_closure(refs, secs, funcs, checks)]

    def test_a_pointer_into_a_table_pins_the_table(self):
        self.assertIn(".rodata._ZN2k23tabE", self.closure({"pd_codec"}, dis=self.DIS.replace("0x08040400", "0x08040408")))

    def test_a_word_outside_every_symbol_pins_nothing(self):
        # a biased base (tab - 4) or a loop's end pointer (tab + 8): never a guess at the neighbour, so the block cannot
        # differ with whatever the last link put next to the table
        for word in ("0x080403fc", "0x08040408"):
            dis = self.DIS.replace("0x08040400", word)
            near = self.NM.replace("08040400 00000010 t _ZN2k23tabE", "08040400 00000008 t _ZN2k23tabE")
            moved = near.replace("08040410 00000010 t _ZN2k24junkE", "08040430 00000010 t _ZN2k24junkE")
            a = self.closure({"pd_codec"}, near, dis)
            self.assertEqual(a, self.closure({"pd_codec"}, moved, dis))
            self.assertNotIn(".rodata._ZN2k24junkE", a)
            self.assertNotIn(".rodata._ZN2k23tabE", a)

    def test_deadline_closure_sorted_by_section(self):
        self.assertEqual(self.closure({"pd_codec"}), [".rodata._ZN2k23tabE", ".text._ZN2k22pd4coldEv", ".text._ZN2k22pd4fastEv",
                                                      ".text._ZN2k22pd9parse_vdmEv", ".text.selftest_body.02_pd_codec"])

    def test_other_checks_and_data_are_not_followed(self):
        self.assertNotIn(".text._ZN2k25otherEv", self.closure({"pd_codec", "power"}))
        self.assertEqual(self.closure(set()), [])
        self.assertIn(".text._ZN2k23powEv", self.closure({"power"}))


# The map lists every merged string section (.strN.M, SHF_MERGE) at the merged blob's address with its own input size, so a
# real object can share that start (gate step 12, 2026-12-15: kMsos1 read as fmt_line's strings, outside the pinned block).
MERGED_MAP = """
.text           0x08004404    0x100000
 .rodata._ZN2k26remote6detail12handle_toolsEv.str1.1
                0x080bc9f6        0x9 /tmp/cc2.ltrans0.ltrans.o
 .rodata._ZN12_GLOBAL__N_17dfu_nowEv.str1.1
                0x080bc9f6       0xea /tmp/cc2.ltrans0.ltrans.o
 .rodata.k2_webusb_msos1
                0x080bc9f6       0xb2 /tmp/cc2.ltrans0.ltrans.o
                0x080bc9f6                k2::webusb::kMsos1
 .rodata._ZN2k24rail6kStepsE
                0x080bcaa8        0x9 /tmp/cc2.ltrans0.ltrans.o
 .rodata.selftest_cold.fmt_line.str1.1
                0x080bc9f6       0xb7 /tmp/cc2.ltrans0.ltrans.o
 .rodata.lone.str1.1
                0x080bd000       0x20 /tmp/cc2.ltrans0.ltrans.o
.preinit_array  0x08104404        0x0
"""


class MergedTie(unittest.TestCase):
    def setUp(self):
        self.secs = sorted(set(z.parse_map(MERGED_MAP)), key=lambda s: (s[1], s[0]))   # as pin_closure's callers sort them
        self.of = z.section_index(self.secs)

    def name(self, addr):
        i = self.of(addr)
        return None if i is None else self.secs[i][0]

    def test_a_real_section_wins_its_start_over_merged_strings(self):
        self.assertEqual(self.name(0x080bc9f6), ".rodata.k2_webusb_msos1")
        self.assertEqual(self.name(0x080bc9f6 + 0xb1), ".rodata.k2_webusb_msos1")

    def test_merged_strings_listed_at_a_real_start_claim_nothing(self):
        # fmt_line's 0xb7 and dfu_now's 0xea would cover the bytes after kMsos1; kSteps follows it for real
        self.assertEqual(self.name(0x080bcaa8), ".rodata._ZN2k24rail6kStepsE")
        self.assertIsNone(self.name(0x080bcab8))

    def test_a_merged_section_alone_keeps_its_address(self):
        self.assertEqual(self.name(0x080bd000), ".rodata.lone.str1.1")


if __name__ == "__main__":
    unittest.main()


class Scheme(unittest.TestCase):
    """Placement comes from the profile only (2026-12-16): no code marker, no catch-all in the fill."""
    ROOT = pathlib.Path(__file__).resolve().parent.parent

    def test_the_link_script_has_no_catch_all_for_marked_code(self):
        ld = (self.ROOT / "link.ld").read_text()
        self.assertNotIn("*(.text.hot .text.hot.*)", ld)
        self.assertIn("INCLUDE zw_fill.ld", ld)

    def test_no_k2_hot_code_marker_is_left(self):
        pat = re.compile(r"\bK2_HOT\b")
        for p in list((self.ROOT / "src").rglob("*pp")) + list((self.ROOT / "include").rglob("*.h*")):
            for no, line in enumerate(p.read_text(errors="replace").splitlines(), 1):
                code = line.split("//")[0]
                if pat.search(code) and not code.lstrip().startswith(("*", "/*")):
                    self.fail(f"{p.relative_to(self.ROOT)}:{no}: K2_HOT no longer places code (tools/zw_hot.txt does)")

    def test_speed_files_name_real_sources(self):
        names = [l.split("#")[0].strip() for l in (self.ROOT / "tools/speed_files.txt").read_text().splitlines()]
        names = [n for n in names if n]
        self.assertEqual(len(names), len(set(names)))
        for n in names:
            self.assertTrue((self.ROOT / n).is_file(), n)
            self.assertTrue(n.startswith("src/") and n.endswith(".cpp"), n)

    def test_wire_deadline_rx_and_attach_helpers_stay_pinned(self):
        pins = {l.split()[3] for l in (self.ROOT / "tools/zw_hot.txt").read_text().splitlines() if l.startswith("P ")}
        for sym in ("_ZN2k27pdtrace2rxEhtSt4spanIKhLj4294967295EE", "_ZN2k27pdtrace5resetENS0_9ResetKindE",
                    "_ZN2k27pdtrace2ccENS0_7CcEventEhh", "_ZN2k27fusb3026detail11cc_switchesEbh",
                    "_ZN2k22pd6Engine12reset_sourceEv", "_ZN2k22pd11lookup_heldERKNS0_10SourceCapsEttNS0_7PdoTypeE",
                    "_ZN2k22pd4Sink6on_vdmEtSt4spanIKhLj4294967295EEm",
                    "_ZN2k27pdtrace12_GLOBAL__N_14pushENS0_4TypeESt4spanIKhLj4294967295EE", "_ZN2k25power7Average4pushEl",
                    "_ZN2k25power12_GLOBAL__N_18read_regENS0_4ChipEhRm", "lfs_dir_getread", "lfs_bd_cmp"):
            self.assertIn(sym, pins)
