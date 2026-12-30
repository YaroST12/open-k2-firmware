#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""tools/asm_outline.py: which sequences move into a piece, how a site reaches it, and every case the pass must refuse."""
import os
import subprocess
import sys
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1] / "tools"
sys.path.insert(0, str(TOOLS))
import asm_memzero as am   # noqa: E402
import asm_outline as ao   # noqa: E402

VECTORS = "\t.section\t.isr_vector,\"a\"\n\t.word\t_estack\n\t.word\tReset_Handler\n\t.word\tTick_Handler\n"
LONG = ["ldr\tr3, [r4]", "str\tr3, [r5]", "ldrh\tr3, [r4, #8]", "strh\tr3, [r5, #8]"]   # 8 bytes
PUSH, POP = "push\t{r4, r5, r6, lr}", "pop\t{r4, r5, r6, pc}"


def func(name, *body, sec=None):
    lines = [x if x.startswith((".L", "@", "\t")) else "\t" + x for x in body]
    return "\n".join([f'\t.section\t{sec or ".text." + name},"ax",%progbits', "\t.align\t1", "\t.thumb_func",
                      f"\t.type\t{name}, %function", f"{name}:", *lines, f"\t.size\t{name}, .-{name}", ""])


def handler(*body):
    return func("Tick_Handler", *(body or ("bx\tlr",)))


def sizes(texts):
    return [sum(4 if x.split("\t")[1] in ("movw", "bl", "b.w", "ldrd") else 2 for x in t.split("\n")) for t in texts]


def run(*funcs, hot="", keep=(), tick=None):
    code = VECTORS + (tick or handler()) + "".join(funcs)
    out, report = ao.rewrite(code, am.code_refs(code.split("\n")), hot, keep, sizes)
    return out, report


def sites(*bodies, **kw):
    """Sites found when each body is the inside of a cold function that saves LR; three copies unless given more."""
    bodies = bodies if len(bodies) > 1 else bodies * 3
    return run(*(func(f"_ZN2k24colda{i}Ev", PUSH, *b, f"movs\tr0, #{i}", POP) for i, b in enumerate(bodies)), **kw)[1]["sites"]


def body_of(out, name):
    return out.split(f"\n{name}:\n")[1].split("\t.size")[0]


class Shapes(unittest.TestCase):
    def test_a_repeated_sequence_becomes_a_called_piece(self):
        out, report = run(*(func(f"_ZN2k21{c}Ev", PUSH, *LONG, f"movs\tr0, #{i}", POP) for i, c in enumerate("abc")))
        self.assertEqual((report["sites"], report["bodies"]), (3, 1))
        self.assertEqual(report["saved"], 3 * (8 - 4) - (8 + 2))
        piece = out.split("\tbl\t")[1].split("\n")[0]
        self.assertTrue(piece.startswith(ao.PREFIX))
        self.assertEqual(body_of(out, piece), "".join(f"\t{x}\n" for x in LONG) + "\tbx\tlr\n")
        self.assertEqual(body_of(out, "_ZN2k21aEv"), f"\t{PUSH}\n\tbl\t{piece}\n\tmovs\tr0, #0\n\t{POP}\n")

    def test_a_sequence_before_a_call_takes_the_call_along(self):
        out, report = run(*(func(f"_ZN2k21{c}Ev", PUSH, "movs\tr1, #7", "bl\t_Z1fv", f"movs\tr0, #{i}", POP)
                            for i, c in enumerate("abcd")))
        self.assertEqual(report["sites"], 4)
        self.assertIn("\tmovs\tr1, #7\n\tb.w\t_Z1fv\n", out)
        out, _ = run(*(func(f"_ZN2k21{c}Ev", PUSH, "ldr\tr3, [r0]", "ldr\tr3, [r3, #8]", "blx\tr3", f"movs\tr0, #{i}", POP)
                       for i, c in enumerate("abcd")))
        self.assertIn("\tldr\tr3, [r3, #8]\n\tbx\tr3\n", out)

    def test_a_sequence_that_ends_in_a_return_is_jumped_to(self):
        out, report = run(*(func(f"_ZN2k21{c}Ev", PUSH, f"movs\tr0, #{i}", "bl\t_Z1fv", *LONG, POP) for i, c in enumerate("abc")))
        self.assertEqual(report["sites"], 3)
        self.assertEqual(out.count("\tb.w\t" + ao.PREFIX), 3)
        self.assertIn(f"\t{LONG[-1]}\n\t{POP}\n\t.size", out)
        # a leaf's return and a tail call need no saved LR
        out, report = run(*(func(f"_ZN2k21{c}Ev", f"adds\tr0, r0, #{i}", *LONG, "bx\tlr") for i, c in enumerate("abc")),
                          *(func(f"_ZN2k21{c}Ev", f"adds\tr0, r0, #{i}", *LONG, "b\t_Z1gv") for i, c in enumerate("def")))
        self.assertEqual(report["sites"], 6)
        self.assertIn(f"\t{LONG[-1]}\n\tb.w\t_Z1gv\n", out)

    def test_a_shorter_end_enters_the_longer_piece(self):
        long = [func(f"_ZN2k21{c}Ev", PUSH, "movs\tr2, #3", *LONG, f"movs\tr0, #{i}", POP) for i, c in enumerate("abcd")]
        short = [func(f"_ZN2k21{c}Ev", PUSH, "movs\tr2, #9", *LONG, f"movs\tr0, #{i}", POP) for i, c in enumerate("e")]
        out, report = run(*long, *short)
        self.assertEqual((report["sites"], report["bodies"]), (5, 1))
        names = {x.split("\n")[0] for x in out.split("\tbl\t")[1:]}
        self.assertEqual(len(names), 2)
        for n in names:
            self.assertEqual(out.count(f"\n{n}:\n"), 1)
            self.assertEqual(out.count(f"\t.type\t{n}, %function"), 1)

    def test_an_it_block_moves_whole(self):
        block = ["cmp\tr0, r1", "ite\tcs", "movcs\tr0, #1", "movcc\tr0, #0", "strb\tr0, [r4]"]
        out, report = run(*(func(f"_ZN2k21{c}Ev", PUSH, *block, f"movs\tr2, #{i}", POP) for i, c in enumerate("abc")))
        self.assertEqual(report["sites"], 3)
        self.assertIn("\tite\tcs\n\tmovcs\tr0, #1\n\tmovcc\tr0, #0\n", out)

    def test_flags_may_be_live_across_the_edge(self):
        body = [*LONG, "cmp\tr3, #4"]
        out, report = run(*(func(f"_ZN2k21{c}Ev", PUSH, *body, "beq\t.L1" + c, f"movs\tr0, #{i}", f".L1{c}:", POP)
                            for i, c in enumerate("abc")))
        self.assertEqual(report["sites"], 3)
        self.assertIn("\tcmp\tr3, #4\n\tbx\tlr\n", out)

    def test_sp_is_read_in_a_piece(self):
        self.assertEqual(sites(["ldr\tr3, [sp, #4]", "add\tr2, sp, #8", "ldm\tsp, {r0, r1}", "str\tr3, [sp]", "cmp\tsp, r3"]), 3)

    def test_debug_lines_stay_with_the_function(self):
        body = ["\t.loc 1 2 3 view .LVU7", LONG[0], ".LVL3:", "\t.loc 1 4 3 view .LVU8", *LONG[1:]]
        out, report = run(*(func(f"_ZN2k21{c}Ev", PUSH, *body, f"movs\tr0, #{i}", POP) for i, c in enumerate("abc")))
        self.assertEqual(report["sites"], 3)
        self.assertEqual(out.count(".loc 1 2 3"), 3)
        self.assertNotIn(".loc", out.split("\t.section\t.text." + ao.PREFIX)[1])

    def test_the_output_does_not_depend_on_the_hash_seed(self):
        code = "import sys; sys.path[:0] = ['tests', 'tools']; import test_asm_outline as t; print(t.sample())"
        out = {subprocess.run([sys.executable, "-c", code], cwd=TOOLS.parent, env={**os.environ, "PYTHONHASHSEED": s},
                              capture_output=True, text=True, check=True).stdout for s in ("1", "2", "3")}
        self.assertEqual(len(out), 1)
        self.assertGreater(out.pop().count("\tbl\t" + ao.PREFIX), 5)


def sample():
    parts = [LONG, ["movs\tr1, #1", "movs\tr2, #2", "bl\t_Z1fv"], [*LONG[1:], "movs\tr6, #1"], ["movs\tr2, #2", "bl\t_Z1fv"]]
    return run(*(func(f"_ZN2k21{c}Ev", PUSH, *parts[i % 4], f"movs\tr0, #{i}", *parts[(i + 1) % 4], POP)
                 for i, c in enumerate("abcdefgh")))[0]


class Refused(unittest.TestCase):
    def test_lr_that_is_not_saved(self):
        _, report = run(*(func(f"_ZN2k21{c}Ev", *LONG, f"movs\tr0, #{i}", "bx\tlr") for i, c in enumerate("abc")))
        self.assertEqual(report["sites"], 0)
        # saved on one path only
        _, report = run(*(func(f"_ZN2k21{c}Ev", f"cbz\tr0, .L{c}", PUSH, "bl\t_Z1fv", "ldmia.w\tsp!, {r4, r5, r6, lr}", f".L{c}:", *LONG,
                               f"movs\tr0, #{i}", "bx\tlr") for i, c in enumerate("abc")))
        self.assertEqual(report["sites"], 0)

    def test_lr_that_is_read_later(self):
        self.assertEqual(sites(["mov\tlr, r2", *LONG, "adds\tr0, r0, lr"]), 0)
        self.assertEqual(sites(["mov\tlr, r2", "adds\tr0, r0, lr", *LONG]), 3)       # dead again
        self.assertEqual(sites([*LONG, "mov\tlr, r2", "adds\tr0, r0, lr"]), 3)       # a new value first
        # around a loop: the read is above
        self.assertEqual(sites(*(["mov\tlr, r2", f".L{i}:", "add\tr0, r0, lr", *LONG, f"bne\t.L{i}"] for i in range(3))), 0)

    def test_a_sequence_that_names_lr(self):
        self.assertEqual(sites(["mov\tr3, lr", "str\tr3, [r5]"]), 0)
        self.assertEqual(sites(["mov\tlr, r3", "str\tlr, [r5]"]), 0)

    def test_anything_that_moves_sp(self):
        for ins in ("add\tsp, sp, #8", "sub\tsp, sp, #8", "push\t{r3}", "pop\t{r3}", "mov\tsp, r7", "str\tr3, [sp, #-8]!", "ldr\tr3, [sp], #4",
                    "ldmia\tsp!, {r0, r1}", "stmdb\tsp!, {r0, r1}"):
            self.assertEqual(sites([ins, "movs\tr3, #4", ins]), 0, ins)
        # not in a piece that ends in a return either: only the return itself may
        out, _ = run(*(func(f"_ZN2k21{c}Ev", PUSH, f"movs\tr0, #{i}", "bl\t_Z1fv", *LONG, "add\tsp, sp, #8", POP)
                       for i, c in enumerate("abc")))
        self.assertNotIn("sp, #8", out.split("\t.section\t.text." + ao.PREFIX)[1])

    def test_a_label_something_jumps_to(self):
        split = [[*LONG[:2], f".L{i}:", *LONG[2:], f"bne\t.L{i}"] for i in range(3)]
        self.assertEqual(sites(*split), 0)
        self.assertEqual(sites([*LONG[:2], ".LVL5:", *LONG[2:]]), 3)

    def test_part_of_an_it_block_or_a_jump_in_one(self):
        self.assertEqual(sites(["it\teq", "bxeq\tr3", "it\teq", "bxeq\tr3"]), 0)
        out, _ = run(*(func(f"_ZN2k21{c}Ev", PUSH, f"cmp\tr0, #{i}", "ittt\teq", "ldreq\tr3, [r4]", "streq\tr3, [r5]", f"moveq\tr0, #{i}", POP)
                       for i, c in enumerate("abc")))
        self.assertNotIn("\tbl\t" + ao.PREFIX, out)

    def test_anything_relative_to_pc(self):
        for ins in ("ldr\tr3, .L5", "ldr\tr3, .L5+4", "adr\tr3, .L5", "ldrd\tr2, r3, .L5", "add\tr3, pc, #4", "mov\tr3, pc", "ldr\tr3, =_Z1gv"):
            self.assertEqual(sites([ins, ins, ins]), 0, ins)

    def test_what_is_no_plain_instruction(self):
        for ins in ("dsb", "cpsid\ti", "ldrex\tr3, [r0]", "strex\tr2, r3, [r0]", "vldr.32\ts0, [r0]", "msr\tprimask, r3", "svc\t0", "nop"):
            self.assertEqual(sites([ins, ins, ins, ins]), 0, ins)

    def test_control_flow_that_is_not_understood(self):
        for body in (["mov\tpc, r3"], ["ldr\tpc, [r3, r2, lsl #2]"], ["tbb\t[pc, r3]"], ["b\t.Lnowhere"], ["\t.inst\t0xde00"]):
            self.assertEqual(sites([*LONG, *body]), 0, body)

    def test_a_jump_table_is_followed(self):
        def body(i, late):
            return ["mov\tlr, r2", "tbb\t[pc, r3]", f".L{i}0:", f"\t.byte\t(.L{i}1-.L{i}0)/2", f"\t.byte\t(.L{i}2-.L{i}0)/2",
                    "\t.p2align 1", f".L{i}1:", *LONG, f"b\t.L{i}3", f".L{i}2:", "movs\tr1, #1", f".L{i}3:", late]
        self.assertEqual(sites(*(body(i, "movs\tr6, #5") for i in range(3))), 3)
        self.assertEqual(sites(*(body(i, "add\tr6, r6, lr") for i in range(3))), 0)

    def test_inline_asm_and_naked_functions(self):
        asm = ["@ 12 \"src/a.cpp\" 1", "\tdsb", "@ 0 \"\" 2"]
        self.assertEqual(sites([*asm, *LONG]), 0)
        self.assertEqual(sites(["\t@ Naked Function: prologue and epilogue provided by programmer.", *LONG]), 0)
        # the packed string's one movw stays in its place, and the function takes part
        packed = ["@ 80 \"include/k2/core/strpack.hpp\" 1", "\tmovw r1, #:lower16:_ZL1s", "@ 0 \"\" 2"]
        out, report = run(*(func(f"_ZN2k21{c}Ev", PUSH, *packed, *LONG, f"movs\tr0, #{i}", POP) for i, c in enumerate("abc")))
        self.assertEqual((report["sites"], out.count("\tmovw r1, #:lower16:_ZL1s\n@ 0")), (3, 3))
        packed[1] = "\tmovw lr, #:lower16:_ZL1s"        # and its register counts like any other write of LR
        self.assertEqual(sites([*packed, *LONG, "add\tr1, r1, lr"]), 0)

    def test_a_gain_of_nothing(self):
        self.assertEqual(sites(LONG[:2]), 0)      # 4 bytes: the call is as long
        self.assertEqual(sites(LONG, LONG), 0)    # two sites do not pay for the piece


class LeftOut(unittest.TestCase):
    """Whole functions the pass must not touch, however often their code repeats."""

    def count(self, names, sec=None, **kw):
        report = run(*(func(n, PUSH, *LONG, f"movs\tr0, #{i}", POP, sec=sec) for i, n in enumerate(names)), **kw)[1]
        return report["sites"]

    COLD = ["_ZN2k21aEv", "_ZN2k21bEv.constprop.0", "_ZN2k21cEv"]

    def test_the_hot_list_and_its_lambdas(self):
        self.assertEqual(self.count(self.COLD), 3)
        for kind in "PH":
            hot = "".join(f"{kind} 1.0 44 {n.split('.')[0]}\n" for n in self.COLD)
            self.assertEqual(self.count(self.COLD, hot=hot), 0)
        lambdas = [f"_ZZN2k21aEvENKUl{t}E_clEv" for t in "vij"]
        self.assertEqual(self.count(lambdas), 3)
        self.assertEqual(self.count(lambdas, hot="H 1.0 44 _ZN2k21aEv\n"), 0)

    def test_interrupt_and_fault_paths(self):
        chain = handler(PUSH, "bl\t_ZN2k21aEv", "movw\tr2, #:lower16:_ZN2k21cEv", POP)
        self.assertEqual(self.count(self.COLD[:1] + self.COLD[2:] * 1 + ["_ZN2k21dEv", "_ZN2k21eEv", "_ZN2k21fEv"], tick=chain), 3)
        a = func("_ZN2k21aEv", PUSH, *LONG, "bl\t_ZN2k21bEv", POP)
        b = func("_ZN2k21bEv", PUSH, *LONG, "ldr\tr0, .L9", POP, ".L9:", "\t.word\t_ZN2k21cEv")
        c = func("_ZN2k21cEv", PUSH, *LONG, "movs\tr0, #3", POP)
        self.assertEqual(run(a, b, c, tick=handler("b\t_ZN2k21aEv"))[1]["sites"], 0)

    def test_a_vector_table_must_be_there(self):
        with self.assertRaises(SystemExit):
            ao.rewrite(func("_ZN2k21aEv", *LONG), set(), "", (), sizes)

    def test_places_and_owners(self):
        self.assertEqual(self.count(self.COLD, sec=".ramfunc"), 0)
        self.assertEqual(self.count(self.COLD, sec=".text.hot.probe"), 0)
        self.assertEqual(self.count(self.COLD, sec=".cold_probe"), 0)
        self.assertEqual(self.count(["dcd_init", "tud_mount_cb", "main"]), 0)
        self.assertEqual(self.count(["lfs_dir_a", "lfs_dir_b", "lfs_dir_c"]), 3)
        self.assertEqual(self.count(["k2_reset_main", "Reset_Handler", "_ZN2k21aEv"]), 0)
        for space in ("2pd", "7fusb302", "5flash", "7systick", "5fault", "3i2c", "6fctrig"):
            self.assertEqual(self.count([f"_ZN2k2{space}1aEv", f"_ZNK2k2{space}1bEv", f"_ZZN2k2{space}1cEvENKUlvE_clEv"]), 0, space)
        self.assertEqual(self.count(["_ZN2k26pdspec1aEv", "_ZN2k26pdspec1bEv", "_ZN2k26pdspec1cEv"]), 3)   # not k2::pd

    def test_what_the_selftest_measures(self):
        self.assertEqual(self.count(self.COLD, keep={n.split(".")[0] for n in self.COLD}), 0)
        check = func("_ZN2k28selftest12_GLOBAL__N_17check_xERNS1_3OutE", PUSH, *(f"bl\t{n}" for n in self.COLD), POP)
        code = [func(n, PUSH, *LONG, f"movs\tr0, #{i}", POP) for i, n in enumerate(self.COLD)]
        report = run(check, *code, keep={"_ZN2k21aEv"})[1]
        self.assertEqual((report["sites"], report["unlisted"]), (0, ["_ZN2k21bEv", "_ZN2k21cEv"]))

    def test_the_keep_list_of_the_tree(self):
        keep = ao.read_keep((TOOLS / "outline_keep.txt").read_text())
        self.assertGreater(len(keep), 50)
        self.assertFalse([n for n in keep if " " in n or "." in n])


if __name__ == "__main__":
    unittest.main()
