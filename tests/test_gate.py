# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Tests for the pure checks in tools/gate.py (no docker, no device)."""
import os
import subprocess
import sys
import unittest
import unittest.mock
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import gate as g

OBJDUMP = """build/open_k2.elf:     file format elf32-littlearm

Sections:
Idx Name          Size      VMA       LMA       File off  Algn
  0 .isr_vector   00000130  08003800  08003800  00003800  2**2
                  CONTENTS, ALLOC, LOAD, READONLY, DATA
  1 .meta_version 00000004  08004000  08004000  00004000  2**2
  2 .meta_model   00000008  08004010  08004010  00004010  2**0
  3 .meta_commit  00000004  08004400  08004400  00004400  2**2
  4 .text         00014544  08004404  08004404  00004404  2**2
  9 .bss          00004a9c  20000100  08018a54  00020100  2**3
"""
NM = """0800b4ec T Reset_Handler
0800ef2c T USB_LP_CAN1_RX0_IRQHandler
08003800 R g_pfnVectors
08004010 R k2_model_signature
20003000 B _snoinit
"""
SIZE = "   text\t   data\t    bss\t    dec\t    hex\tfilename\n  83848\t      8\t  20128\t 103984\t  19630\tbuild/open_k2.elf\n"


NM_STACK = """20015f4c B _ebss
20015f80 B _sguard
20016000 B _eguard
20017ac0 A _psp_top
20018000 R _estack
"""


class StackBudget(unittest.TestCase):
    SYM = g.parse_symbols(NM_STACK)      # the branch layout: 128 B guard, PSP 6848 B, MSP 1344 B

    def check(self, main=5472, isr=304, fault=800, **sym):
        return g.check_stack({**self.SYM, **sym}, main, isr, fault)

    def test_parse_symbols(self):
        self.assertEqual(self.SYM["_psp_top"], 0x20017AC0)
        self.assertEqual(g.parse_symbols(NM)["Reset_Handler"], 0x0800B4EC)
        self.assertEqual(g.parse_symbols("         U extern\nzz T bad\n"), {})    # no address / not hex

    def test_current_layout_passes(self):
        self.assertEqual(self.check(), [])

    def test_psp_margin_is_exact(self):
        # PSP 6848 B: depth + 104 B exception frame + 1024 B margin
        self.assertEqual(self.check(main=6848 - 104 - 1024), [])
        errs = self.check(main=6848 - 104 - 1024 + 1)
        self.assertEqual(len(errs), 1)
        self.assertIn("short by 1", errs[0])

    def test_depth_over_the_stack_fails(self):
        # the pre-guard layout: one 4.5 KB stack, and the Charger page alone went past it
        errs = self.check(main=7000)
        self.assertEqual(len(errs), 1)
        self.assertIn("PSP stack 6848", errs[0])

    def test_msp_margin(self):
        # MSP 1344 B: nested ISRs + the fault's frame + the [FAULT] handler + 64 B margin
        self.assertEqual(self.check(fault=1344 - 64 - 104 - 304), [])
        errs = self.check(fault=1344 - 64 - 104 - 304 + 1)
        self.assertEqual(len(errs), 1)
        self.assertIn("short by 1", errs[0])
        self.assertEqual(len(self.check(isr=1400)), 1)

    def test_fault_inside_the_nested_isrs_needs_the_sum(self):
        # 2026-11-27 numbers: 692 B nested ISRs and an 804 B fault path each fit 1344 B alone, not stacked
        errs = self.check(isr=692, fault=804)
        self.assertEqual(len(errs), 1)
        self.assertIn("short by 320", errs[0])

    def test_old_layout_fails(self):
        # beb4c04: 2300 B left above .bss, no split stacks, no guard symbols
        errs = g.check_stack({"_ebss": 0x20017704, "_sguard": 0x20017704, "_eguard": 0x20017B08,
                              "_psp_top": 0x20018000, "_estack": 0x20018000}, 3000, 300, 0)
        self.assertTrue(any("only 2300 bytes" in e for e in errs), errs)
        self.assertTrue(any("PSP stack" in e for e in errs), errs)

    def test_noinit_counts_as_static_ram(self):
        # .noinit sits between .bss and the guard: the guard must clear it and the floor counts it
        self.assertEqual(self.check(_enoinit=0x20015F80), [])
        errs = self.check(_enoinit=0x20015FC0)
        self.assertTrue(any("out of order" in e for e in errs), errs)
        errs = g.check_stack({"_ebss": 0x20000800, "_enoinit": 0x20016800, "_sguard": 0x20016800,
                              "_eguard": 0x20016880, "_psp_top": 0x20017AC0, "_estack": 0x20018000}, 1, 1, 1)
        self.assertTrue(any("only 6144 bytes" in e for e in errs), errs)

    def test_missing_symbols_are_an_error(self):
        errs = g.check_stack({"_ebss": 0x20015F4C}, 1, 1, 1)
        self.assertEqual(len(errs), 1)
        self.assertIn("_psp_top", errs[0])

    def test_guard_must_be_an_mpu_region(self):
        bad = self.check(_sguard=0x20015F40)          # 192 B: not a power of two
        self.assertTrue(any("MPU region" in e for e in bad), bad)
        unaligned = self.check(_sguard=0x20015F90, _eguard=0x20016010)   # 128 B but not 128-aligned
        self.assertTrue(any("MPU region" in e for e in unaligned), unaligned)

    def test_out_of_order_is_an_error(self):
        errs = self.check(_psp_top=0x20015000)
        self.assertTrue(any("out of order" in e for e in errs), errs)

    def test_estack_must_be_ram_top(self):
        self.assertTrue(any("top of the mapped RAM" in e for e in self.check(_estack=0x20018100)))


THREE_TIERS = (
    (0, ("EXTI15_10_IRQHandler", "TMR7_GLOBAL_IRQHandler", "EXTI2_IRQHandler", "EXTI9_5_IRQHandler")),
    (4, ("USB_HP_CAN1_TX_IRQHandler", "USB_LP_CAN1_RX0_IRQHandler", "USBWakeUp_IRQHandler")),
    (8, ("SysTick_Handler",)),
)


class NestedIsrDepth(unittest.TestCase):
    def test_sum_of_max_per_tier(self):
        import stack_depth as sd
        isr_map = {
            "EXTI2_IRQHandler": (388, []),
            "EXTI9_5_IRQHandler": (388, []),
            "EXTI15_10_IRQHandler": (156, []),
            "TMR7_GLOBAL_IRQHandler": (104, []),
            "USB_LP_CAN1_RX0_IRQHandler": (304, []),
            "USB_HP_CAN1_TX_IRQHandler": (304, []),
            "USBWakeUp_IRQHandler": (104, []),
            "SysTick_Handler": (132, []),
        }
        self.assertEqual(sd.nested_isr_depth(isr_map, THREE_TIERS), 388 + 304 + 132)
        # the tree's own tiers: SysTick shares tier 0
        self.assertEqual(sd.nested_isr_depth(isr_map), 388 + 304)

    def test_missing_tier_or_handler(self):
        import stack_depth as sd
        self.assertEqual(sd.nested_isr_depth({"SysTick_Handler": (132, [])}, THREE_TIERS), 132)
        self.assertEqual(sd.nested_isr_depth({}, THREE_TIERS), 0)


IRQN = """typedef enum {
    EXTI2_IRQn            = 8,
    USBFS_L_CAN1_RX0_IRQn = 20,
    EXTI15_10_IRQn        = 40,
    TMR7_GLOBAL_IRQn      = 55,
} IRQn_Type;
"""
VECTORS = """    v.fill(Default_Handler);
    v[0] = Reset_Handler;
    v[2] = HardFault_Handler;
    v[13] = PendSV_Handler;
    v[14] = SysTick_Handler;
    v[kExceptions - 1 + 20] = USB_LP_CAN1_RX0_IRQHandler;  // IRQ 20
    v[kExceptions - 1 + 8] = EXTI2_IRQHandler;
    v[kExceptions - 1 + 40] = EXTI15_10_IRQHandler;
"""


class IrqTiers(unittest.TestCase):
    def tiers(self, text):
        import stack_depth as sd
        return sd.irq_tiers({"src/core/main.cpp": text}, IRQN, VECTORS)

    def test_writes_map_through_the_irq_number_to_the_handler(self):
        tiers, vectored, errs = self.tiers("k2_set_priority_grouping(0);\nNVIC_SetPriority(EXTI15_10_IRQn, 0);\n"
                                           "NVIC_SetPriority(USBFS_L_CAN1_RX0_IRQn, 4u);\nk2_set_systick_priority(0);\n"
                                           "// NVIC_SetPriority(EXTI2_IRQn, 9); a comment is no write\n")
        self.assertEqual(errs, [])
        self.assertEqual(tiers, ((0, ("EXTI15_10_IRQHandler", "SysTick_Handler")), (4, ("USB_LP_CAN1_RX0_IRQHandler",))))
        self.assertEqual(vectored, ["EXTI15_10_IRQHandler", "EXTI2_IRQHandler", "PendSV_Handler", "SysTick_Handler",
                                    "USB_LP_CAN1_RX0_IRQHandler"])

    def test_writes_it_cannot_map_fail(self):
        _, _, errs = self.tiers("NVIC_SetPriority(USB_IRQn, 1);\nNVIC_SetPriority(TMR7_GLOBAL_IRQn, 1);\n"
                                "NVIC_SetPriority(EXTI2_IRQn, kTier);\nreg::nvic().IP[19] = 0x40;\n"
                                "K2_SCB_SHPR3 = 0;\nk2_set_priority_grouping(5);\nNVIC_SetPriority(EXTI2_IRQn, 16);\n")
        self.assertEqual([e.split(":")[1] for e in errs], ["1", "2", "3", "4", "5", "6", "7"])
        self.assertIn("not in the IRQn_Type enum", errs[0])
        self.assertIn("no handler in the vector table", errs[1])
        self.assertIn("cannot map", errs[2])
        self.assertIn("sub-priorities", errs[5])
        self.assertIn("4 implemented bits", errs[6])

    def test_two_priorities_for_one_handler_fail(self):
        tiers, _, errs = self.tiers("NVIC_SetPriority(EXTI2_IRQn, 0);\nNVIC_SetPriority(EXTI2_IRQn, 4);\n")
        self.assertEqual(len(errs), 1)
        self.assertIn("elsewhere 0", errs[0])

    def test_the_tree_parses_and_the_timebase_reader_shares_systicks_tier(self):
        import stack_depth as sd
        tiers, vectored, errs = sd.source_tiers()
        self.assertEqual(errs, [])
        prio = {h: p for p, hs in tiers for h in hs}
        self.assertEqual(prio["SysTick_Handler"], prio["EXTI15_10_IRQHandler"])   # the INT_N micros() stamp
        self.assertEqual(sorted(h for h in vectored if h not in prio), ["DebugMon_Handler", "PendSV_Handler",
                                                                          "SVC_Handler"])


class CheckTiers(unittest.TestCase):
    @staticmethod
    def graph(direct, indirect=None):
        from types import SimpleNamespace
        return SimpleNamespace(frame={n: 8 for n in direct}, direct=direct, indirect=indirect or {}, dm={})

    def test_clean(self):
        import stack_depth as sd
        g = self.graph({"SysTick_Handler": ["k2::systick::tick()"], "EXTI15_10_IRQHandler": ["k2::systick::micros()"],
                        "k2::systick::micros()": [], "k2::systick::tick()": []})
        self.assertEqual(sd.check_tiers(g, ((0, ("EXTI15_10_IRQHandler", "SysTick_Handler")),),
                                        ["EXTI15_10_IRQHandler", "SVC_Handler", "SysTick_Handler"]), [])

    def test_missing_handler_and_untiered_handler_fail(self):
        import stack_depth as sd
        g = self.graph({"SysTick_Handler": [], "EXTI2_IRQHandler": []})
        errs = sd.check_tiers(g, ((0, ("SysTick_Handler", "TMR7_GLOBAL_IRQHandler")),),
                              ["EXTI2_IRQHandler", "SysTick_Handler", "TMR7_GLOBAL_IRQHandler"])
        self.assertEqual(len(errs), 2)
        self.assertIn("TMR7_GLOBAL_IRQHandler has a priority but no call-graph entry", errs[0])
        self.assertIn("EXTI2_IRQHandler is in the vector table with no priority write", errs[1])

    def test_a_timebase_reader_that_preempts_systick_fails(self):
        import stack_depth as sd
        g = self.graph({"SysTick_Handler": [], "EXTI15_10_IRQHandler": ["__indirect_call"], "k2::hook()": ["k2::systick::sample()"],
                        "k2::systick::sample()": [], "USB_LP_CAN1_RX0_IRQHandler": []},
                       {"EXTI15_10_IRQHandler": [("k2::hook()", (), "")]})
        tiers = ((0, ("EXTI15_10_IRQHandler",)), (4, ("USB_LP_CAN1_RX0_IRQHandler",)), (8, ("SysTick_Handler",)))
        errs = sd.check_tiers(g, tiers, [])
        self.assertEqual(len(errs), 1)
        self.assertIn("EXTI15_10_IRQHandler (priority 0) reads the SysTick time base", errs[0])


class Invariants(unittest.TestCase):
    def test_good_elf(self):
        self.assertEqual(g.check_invariants(OBJDUMP, NM), [])

    def test_moved_section(self):
        bad = OBJDUMP.replace("08004404  08004404", "08004408  08004408")
        errs = g.check_invariants(bad, NM)
        self.assertEqual(len(errs), 1)
        self.assertIn(".text", errs[0])

    def test_missing_symbol_and_mangled(self):
        errs = g.check_invariants(OBJDUMP, NM.replace("g_pfnVectors", "_ZL11g_pfnVectors"))
        self.assertTrue(any("g_pfnVectors" in e for e in errs))

    def test_missing_section(self):
        errs = g.check_invariants(OBJDUMP.replace(".meta_model", ".meta_modex"), NM)
        self.assertTrue(any(".meta_model" in e for e in errs))

    def test_noinit_in_bootloader_ram(self):
        # 2026-12-12: .noinit at 0x200003C8 sat in the RAM the bootloader zeroes on every reset (below 0x20000660)
        errs = g.check_invariants(OBJDUMP, NM.replace("20003000 B _snoinit", "200003c8 B _snoinit"))
        self.assertEqual(len(errs), 1)
        self.assertIn(".noinit", errs[0])
        self.assertEqual(g.check_invariants(OBJDUMP, NM.replace("20003000", "20000660")), [])

    def test_noinit_symbol_missing(self):
        errs = g.check_invariants(OBJDUMP, NM.replace("20003000 B _snoinit\n", ""))
        self.assertTrue(any("_snoinit" in e for e in errs), errs)


class MapCheck(unittest.TestCase):
    def test_clean(self):
        self.assertEqual(g.check_map("Archive member included\nlibc.a(lib_a-memcpy.o)\n"), [])

    def test_forbidden(self):
        errs = g.check_map("libc.a(lib_a-mallocr.o)\n.text._Znwj\n__cxa_atexit\n")
        self.assertEqual(len(errs), 3)

    def test_lwip_pool_allocators_are_not_libc_malloc(self):
        # lwIP's mem_malloc/memp_malloc carve static arrays; only libc's malloc is forbidden.
        text = " .text.mem_malloc\n .text.memp_malloc\n .text.memp_malloc_pool\n"
        self.assertEqual(g.check_map(text), [])
        self.assertEqual(len(g.check_map(" .text.malloc\n")), 1)
        self.assertEqual(len(g.check_map("libc.a(libc_a-mallocr.o)\n")), 1)

    def test_discarded_section_ignored(self):
        text = "Discarded input sections\n .text.malloc\n .text.__aeabi_uldivmod\nLinker script and memory map\n .text.main\n"
        self.assertEqual(g.check_map(text), [])

    def test_forbidden_64bit_divmod_helpers(self):
        text = (
            "libgcc.a(_udivmoddi4.o)\n"
            " .text.__aeabi_ldivmod\n"
            "               0x08001234        __aeabi_uldivmod\n"
        )
        errs = g.check_map(text)
        self.assertEqual(len(errs), 3)
        self.assertTrue(any("_udivmoddi4" in e for e in errs), errs)
        self.assertTrue(any("__aeabi_ldivmod" in e for e in errs), errs)
        self.assertTrue(any("__aeabi_uldivmod" in e for e in errs), errs)

    def test_64bit_divmod_identifiers_do_not_false_positive(self):
        text = " .text.my_udivmoddi4_test\n .text.custom__aeabi_ldivmod_stub\n"
        self.assertEqual(g.check_map(text), [])


class Size(unittest.TestCase):
    def test_parse(self):
        self.assertEqual(g.parse_size(SIZE), {"text": 83848, "data": 8, "bss": 20128})

    def test_baseline_roundtrip(self):
        self.assertEqual(g.parse_baseline("# c\ntext=1 data=2 bss=3\n"), {"text": 1, "data": 2, "bss": 3})


class BuildOwnership(unittest.TestCase):
    def test_own_files_are_fine(self):
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / "sub").mkdir()
            (Path(d) / "sub" / "a.o").write_text("x")
            self.assertEqual(g.foreign_owned(Path(d), os.getuid()), [])

    def test_missing_dir_is_fine(self):
        self.assertEqual(g.foreign_owned(Path("/nonexistent-k2-build"), 1000), [])

    def test_other_owner_detected(self):
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / "a.o").write_text("x")
            found = g.foreign_owned(Path(d), os.getuid() + 1)
            self.assertIn(Path(d) / "a.o", found)

    def test_fix_runs_chown_via_docker_only_when_needed(self):
        calls = []
        msgs = []
        g.ensure_build_owned(Path("/b"), 1000, 1000, owned=lambda p, u: [], chown=calls.append, say=msgs.append)
        self.assertEqual(calls, [])
        g.ensure_build_owned(Path("/b"), 1000, 1000, owned=lambda p, u: [Path("/b/x.o"), Path("/b/y.o")],
                             chown=calls.append, say=msgs.append)
        self.assertEqual(calls, [Path("/b")])
        self.assertIn("not owned by uid 1000", msgs[0])
        self.assertIn("2", msgs[0])


class SanitizeLog(unittest.TestCase):
    def test_clean_log_passes(self):
        self.assertEqual(g.sanitize_errors("test_a: 12 passed\nmake: Leaving directory\n"), [])

    def test_src_report_and_failed_target_fail(self):
        log = ("src/ui/ui.cpp:1:2: runtime error: negation of -2147483648\n"
               "third_party/lwip/src/core/pbuf.c:9: runtime error: misaligned address\n"
               "make: *** [Makefile:293: host-asan/run/test_x.ok] Error 1\n")
        errs = g.sanitize_errors(log)
        self.assertEqual(len(errs), 2)
        self.assertIn("src/ui/ui.cpp", errs[0])
        self.assertIn("test_x", errs[1])

    def test_address_and_leak_reports_fail(self):
        log = ("==12==ERROR: AddressSanitizer: global-buffer-overflow on address 0x1\n"
               "==13==ERROR: LeakSanitizer: detected memory leaks\n")
        self.assertEqual(len(g.sanitize_errors(log)), 2)


class SanitizeStep(unittest.TestCase):
    @staticmethod
    def done(name, rc=0, n=262):
        """The closing line tools/static_check.sh appends to a pass's log."""
        return f"[sanitize] {name}: docker exit {rc}, {n} tests passed\n"

    @classmethod
    def clean(cls, name):
        # A warm incremental run prints no per-test result, so the closing line is all the log carries.
        return cls.done(name)

    def test_verdict_tags_the_pass_and_needs_the_closing_line(self):
        self.assertEqual(g.sanitize_verdict("gcc", self.clean("gcc")), [])
        errs = g.sanitize_verdict("clang", "src/x.cpp:1:2: runtime error: shift\n" + self.clean("clang"))
        self.assertEqual(len(errs), 1)
        self.assertTrue(errs[0].startswith("[clang] "))
        # a log without the closing line (docker never ran, the script died) is a failure, not a pass
        empty = g.sanitize_verdict("gcc", "docker: command not found\n")
        self.assertEqual(len(empty), 1)
        self.assertIn("did not finish", empty[0])
        # the closing line of the other pass does not count
        self.assertIn("did not finish", g.sanitize_verdict("gcc", self.clean("clang"))[0])

    def test_verdict_fails_when_no_test_passed(self):
        errs = g.sanitize_verdict("clang", self.done("clang", 0, 0))
        self.assertEqual(len(errs), 1)
        self.assertIn("no test passed", errs[0])

    def test_verdict_fails_on_a_docker_exit_without_a_report(self):
        errs = g.sanitize_verdict("gcc", self.done("gcc", 2, 262))
        self.assertEqual(len(errs), 1)
        self.assertIn("docker run exited 2 without a report", errs[0])
        # with a report in the log the report is the finding, not the exit code
        errs = g.sanitize_verdict("gcc", "src/x.cpp:1:2: runtime error: shift\n" + self.done("gcc", 2, 262))
        self.assertEqual(len(errs), 1)
        self.assertIn("runtime error", errs[0])

    def test_strings_guard_runs_after_ids_and_before_tests(self):
        names = [fn.__name__ for _, fn in g.STEPS]
        self.assertEqual(names.index("step_strings"), names.index("step_ids") + 1)
        self.assertLess(names.index("step_strings"), names.index("step_tests"))

    def test_strings_guard_fails_on_the_checker_findings(self):
        import types
        old = g.run
        calls = []
        g.run = lambda cmd, **kw: calls.append(cmd) or types.SimpleNamespace(
            returncode=1, stdout="", stderr='src/x.cpp:3: error: plain text literal: wrap it in K2_P(...): "hello"')
        try:
            with self.assertRaises(g.GateError) as e:
                g.step_strings()
        finally:
            g.run = old
        self.assertIn("tools/check_strings.py", calls[0])
        self.assertIn("src/x.cpp:3", str(e.exception))

    def test_quirk_guards_run_on_quick_and_full_gates_before_the_tests(self):
        names = [fn.__name__ for _, fn in g.STEPS]
        self.assertIn("step_quirkguards", names)
        self.assertLess(names.index("step_quirkguards"), names.index("step_tests"))
        self.assertNotIn(g.step_quirkguards, g.CI_STEPS)   # a doc check: the image-only CI runner skips it, as doc links

    def test_quirk_guards_fail_on_the_checker_findings(self):
        import types
        old = g.run
        calls = []
        g.run = lambda cmd, **kw: calls.append(cmd) or types.SimpleNamespace(
            returncode=1, stdout="", stderr="docs/features/CHARGER_QUIRKS.md:20 pattern table row 'x': tests/test_a.cpp defines no function t")
        try:
            with self.assertRaises(g.GateError) as e:
                g.step_quirkguards()
        finally:
            g.run = old
        self.assertIn("tools/check_quirk_guards.py", calls[0])
        self.assertIn("defines no function t", str(e.exception))

    def test_ci_runs_only_the_image_steps(self):
        names = [fn.__name__ for _, fn in g.STEPS if fn in g.CI_STEPS]
        self.assertEqual(names, ["step_build", "step_invariants", "step_stack", "step_map", "step_hot", "step_boot", "step_size"])
        for host_side in (g.step_tests, g.step_sanitize, g.step_perf, g.step_static):
            self.assertNotIn(host_side, g.CI_STEPS)

    def test_boot_step_fails_when_the_emulator_does(self):
        import types
        old, reply = g.run, {}
        g.run = lambda cmd, **kw: types.SimpleNamespace(**reply)
        try:
            for out, want in (("boot: CPU exception 3 at main+0x4", "does not boot"),
                              ("ModuleNotFoundError: No module named 'unicorn'", "make docker-image")):
                reply.update(returncode=1, stdout="", stderr=out)
                with self.assertRaises(g.GateError) as e:
                    g.step_boot()
                self.assertIn(want, str(e.exception))
            reply.update(returncode=0, stdout="boot: main loop and USB reached", stderr="")
            g.step_boot()
        finally:
            g.run = old

    def test_perf_only_runs_the_perf_step(self):
        ran = []
        old = (g.PERF_ONLY, g.step_perf, g.sys.argv)
        try:
            g.PERF_ONLY, g.step_perf, g.sys.argv = True, lambda: ran.append(1), ["gate.py", "--perf-only"]
            self.assertEqual(g.main(), 0)
        finally:
            g.PERF_ONLY, g.step_perf, g.sys.argv = old
        self.assertEqual(ran, [1])          # not a quiet no-op outside the hard gate

    def test_perf_skip_fails_only_under_perf_check(self):
        old = (g.PERF_ONLY, g.NO_HOT_BLOCK, g.perf_gate.perf_check, g.perf_gate.image_version, list(g.SKIPPED))
        g.perf_gate.perf_check = lambda built: "no device: no K2 answered on the CDC port"
        g.perf_gate.image_version = lambda: "1.0.1-105-aaaa1111"
        g.NO_HOT_BLOCK = False
        try:
            g.PERF_ONLY = True
            with self.assertRaises(g.GateError) as cm:
                g.step_perf()
            self.assertIn("no device", str(cm.exception))
            g.PERF_ONLY = False                 # the hard gate keeps its quiet skip
            del g.SKIPPED[:]
            g.step_perf()
            self.assertEqual(len(g.SKIPPED), 1)
        finally:
            (g.PERF_ONLY, g.NO_HOT_BLOCK, g.perf_gate.perf_check, g.perf_gate.image_version) = old[:4]
            g.SKIPPED[:] = old[4]

    def test_gate_runs_clang_by_default(self):
        names = [fn.__name__ for _, fn in g.STEPS]
        self.assertIn("step_sanitize", names)
        self.assertLess(names.index("step_tests"), names.index("step_sanitize"))
        self.assertLess(names.index("step_sanitize"), names.index("step_size"))
        self.assertNotIn("step_static", names)          # --static / --hard is the slow report-only set
        self.assertEqual(g.SANITIZE_PASSES, ("clang",))


    def _step(self, logs):
        """step_sanitize with static_check.sh faked: `logs` maps pass name -> log text (None: no log written)."""
        import tempfile, types
        with tempfile.TemporaryDirectory() as d:
            root = Path(d)
            (root / "build/static").mkdir(parents=True)
            for name, text in logs.items():
                if text is not None:
                    (root / f"build/static/sanitize-{name}.log").write_text(text)
            old = g.ROOT, g.run
            g.ROOT, g.run = root, lambda cmd, **kw: types.SimpleNamespace(returncode=0, stdout="", stderr="")
            try:
                g.step_sanitize()
            finally:
                g.ROOT, g.run = old

    def test_step_passes_when_clang_log_is_clean(self):
        self._step({"clang": self.clean("clang")})

    def test_step_fails_on_a_clang_report(self):
        with self.assertRaises(g.GateError) as cm:
            self._step({"clang": "tests/t.cpp:5:1: runtime error: implicit conversion\n" + self.clean("clang")})
        self.assertIn("[clang]", str(cm.exception))

    def test_step_fails_when_a_log_is_missing(self):
        with self.assertRaises(g.GateError) as cm:
            self._step({"clang": None})
        self.assertIn("[clang]", str(cm.exception))

    def test_script_runs_both_compilers_in_docker_and_all_leaves_sanitizers_out(self):
        text = (Path(g.__file__).resolve().parent / "static_check.sh").read_text()
        self.assertIn('docker run --rm --init --name "k2-san-$1-$$" --user', text)   # stops with its client, killable by name
        self.assertIn('timeout -k 30 "${K2_SAN_TIMEOUT:-3600}" make', text)          # hang guard inside the container
        self.assertIn("trap stop_sanitize INT TERM HUP", text)
        self.assertIn('docker kill "k2-san-gcc-$$" "k2-san-clang-$$"', text)
        self.assertNotRegex(text, r"docker run --rm (?!--init)")                     # every container gets an init
        self.assertIn("sanitize_pass gcc g++ gcc", text)
        self.assertIn("sanitize_pass clang clang++ clang", text)
        self.assertIn("-fsanitize-ignorelist=tools/sanitize_ignorelist.txt", text)
        self.assertNotIn("host-asan", text)
        # the closing line the verdict reads, in the exact form sanitize_verdict matches
        self.assertIn('echo "[sanitize] $1: docker exit $rc, ', text)
        self.assertIn(" tests passed\" >>", text)
        all_line = next(l for l in text.splitlines() if l.strip().startswith("all)"))
        self.assertNotIn("sanitize", all_line)


class Lanes(unittest.TestCase):
    """run_steps: independent steps run at the same time, the variants after the build, one failure stops them all."""

    def run_steps(self, steps, lanes, build=None):
        import contextlib
        import io
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            failed = g.run_steps([(fn.__name__, fn) for fn in steps], lanes, build)
        return failed, out.getvalue()

    def test_lanes_run_at_the_same_time_and_each_keeps_its_output_together(self):
        import threading
        a_in, b_in = threading.Event(), threading.Event()

        def a():
            print("a first")
            a_in.set()
            if not b_in.wait(5):
                raise g.GateError("b never ran beside a")
            print("a second")

        def b():
            print("b first")
            b_in.set()
            if not a_in.wait(5):
                raise g.GateError("a never ran beside b")
            print("b second")

        failed, out = self.run_steps([a, b], {a: "one", b: "two"})
        self.assertIsNone(failed)
        for name, n in (("a", 1), ("b", 2)):
            self.assertRegex(out, rf"== gate {n}/2: {name}\n{name} first\n{name} second\n  \(\d+ s\)\n")

    def test_variants_wait_for_the_build_and_serial_steps_run_last(self):
        import time
        order = []

        def build():
            time.sleep(0.2)
            order.append("build")

        def variant():
            order.append("variant")

        def other():
            order.append("other")

        def device():
            order.append("device")

        failed, _ = self.run_steps([build, device, variant, other], {variant: "variants", other: "x", device: None}, build)
        self.assertIsNone(failed)
        self.assertEqual(order, ["other", "build", "variant", "device"])

    def test_a_failure_stops_the_other_lanes_and_their_children(self):
        import threading
        import time
        started = threading.Event()
        ran = []
        marker = f"k2gate-lane-{os.getpid()}"

        def slow():
            started.set()
            g.run(["bash", "-c", f"exec -a {marker} sleep 60"])
            ran.append("after the child")

        def bad():
            started.wait(5)
            time.sleep(0.3)
            raise g.GateError("broken")

        def never():
            ran.append("never")

        t0 = time.monotonic()
        failed, out = self.run_steps([slow, bad, never], {slow: "one", bad: "two", never: "two"})
        self.assertLess(time.monotonic() - t0, 20)
        self.assertEqual((failed[0], failed[1], str(failed[2])), (2, "bad", "broken"))
        self.assertEqual(ran, [])
        left = subprocess.run(["ps", "-eo", "args"], capture_output=True, text=True).stdout.split("\n")
        self.assertEqual([l for l in left if l.startswith(marker)], [])
        self.assertEqual(g.run(["true"]).returncode, 0)      # the stop flag is cleared for the next run

    def test_the_gate_puts_every_long_step_in_its_own_lane(self):
        lane = {fn: g.LANES.get(fn, "image") for _, fn in g.STEPS}
        self.assertEqual(lane[g.step_build], "image")
        self.assertEqual({lane[g.step_tests], lane[g.step_sanitize], lane[g.step_selftest_variant]},
                         {"tests", "sanitize", "variants"})
        self.assertEqual(lane[g.step_nowebusb_variant], "variants")
        for fn in (g.step_web_tests, g.step_perf, g.step_static):   # wall-clock waits, a device, a report: alone, at the end
            self.assertIsNone(g.LANES[fn])


class StopRun(unittest.TestCase):
    def test_a_stopped_gate_takes_its_whole_process_group_down(self):
        """run() is what every step calls: a signal while it waits must leave no child (or grandchild) behind."""
        import signal as sg
        import threading
        import time
        marker = f"k2gate-stop-{os.getpid()}"
        old = sg.signal(sg.SIGTERM, g._stop)
        self.addCleanup(sg.signal, sg.SIGTERM, old)
        threading.Timer(0.5, lambda: os.kill(os.getpid(), sg.SIGTERM)).start()
        with self.assertRaises(KeyboardInterrupt):
            g.run(["bash", "-c", f"exec -a {marker} sleep 60 & bash -c 'exec -a {marker} sleep 60'; wait"])
        time.sleep(0.3)
        left = subprocess.run(["ps", "-eo", "args"], capture_output=True, text=True).stdout.split("\n")
        self.assertEqual([l for l in left if l.startswith(marker)], [])


NM_HOT = """08003800 R g_pfnVectors
08004434 T __hot_start
0801694c T __hot_end
0803ffe0 t some_cold_function
"""


class TwoGates(unittest.TestCase):
    """make gate-quick against make gate: which steps, and whether the tests run wide."""

    def chosen(self, **flags):
        seen = []
        env = {k: v for k, v in os.environ.items() if k != "K2_TEST_FULL"}
        with unittest.mock.patch.multiple(g, **{**dict(QUICK=False, CI=False, HARD=False), **flags}, run=lambda *a, **k: None, record_passing_gate=lambda: None,
                                          run_steps=lambda steps: seen.append(([fn for _, fn in steps], os.environ.get("K2_TEST_FULL")))), \
             unittest.mock.patch.dict(os.environ, env, clear=True), \
             unittest.mock.patch.object(sys, "argv", ["gate.py"]), unittest.mock.patch("builtins.print"):
            self.assertEqual(g.main(), 0)
        return seen[0]

    def test_the_quick_gate_leaves_out_only_the_listed_steps(self):
        full, wide = self.chosen()
        quick, narrow = self.chosen(QUICK=True)
        self.assertEqual((wide, narrow), ("1", None))
        self.assertEqual([fn for fn in full if fn not in quick], [fn for fn in full if fn in g.FULL_ONLY])
        self.assertEqual({fn.__name__ for fn in g.FULL_ONLY},
                         {"step_sanitize", "step_perf", "step_selftest_variant", "step_nowebusb_variant"})
        for fn in (g.step_build, g.step_invariants, g.step_stack, g.step_map, g.step_hot, g.step_boot, g.step_ids, g.step_strings,
                   g.step_doclinks, g.step_quirkguards, g.step_tests, g.step_web_tests, g.step_size):
            self.assertIn(fn, quick)

    def test_the_ci_run_leaves_the_tests_alone(self):
        steps, wide = self.chosen(CI=True)
        self.assertEqual((set(steps), wide), (set(g.CI_STEPS), None))


class HotBlock(unittest.TestCase):
    def test_reports_size_and_headroom(self):
        info, errs = g.check_hot(NM_HOT)
        self.assertEqual(errs, [])
        self.assertIn("75032", info[0])          # 0x0801694c - 0x08004434
        self.assertIn("169652", info[0])         # 0x08040000 - 0x0801694c

    def test_block_past_the_fast_window_fails(self):
        errs = g.check_hot(NM_HOT.replace("0801694c T __hot_end", "08040004 T __hot_end"))[1]
        self.assertEqual(len(errs), 1)
        self.assertIn("0x08040004", errs[0])

    def test_missing_symbols_fail(self):
        self.assertEqual(len(g.check_hot("08003800 R g_pfnVectors\n")[1]), 1)

    def test_lambda_of_a_hot_function_in_slow_flash_fails(self):
        nm = NM_HOT + """08005000 T _ZN2k27ctsweep9summarizeESt4spanIKsLj4294967295EEjS3_j
08092b36 t _ZZN2k27ctsweep9summarizeESt4spanIKsLj4294967295EEjS3_jENKUljE0_clEj
08006000 t _ZN2k27cable_r8fmt_mohmESt4spanIcLj4294967295EEm.isra.0
0809cf1e t _ZZN2k27cable_r8fmt_mohmESt4spanIcLj4294967295EEmENKUlmE_clEm.isra.0
08099000 t _ZZZN2k27cable_r8fmt_mohmESt4spanIcLj4294967295EEmENKUlmE_clEmENKUlvE_clEv
080a29e4 t _ZZN2k27ctsweep9summarizeESt4spanIKsLj4294967295EEjS3_jE10kBoxTitles
200001ec t _ZZN2k27ctsweep9summarizeESt4spanIKsLj4294967295EEjS3_jE5first
"""
        errs = g.check_hot(nm)[1]
        self.assertEqual(len(errs), 1)
        self.assertIn("3 lambdas", errs[0])
        self.assertIn("0x08092b36", errs[0])
        self.assertIn("_ZZN2k27cable_r8fmt_mohmESt4spanIcLj4294967295EEmENKUlmE_clEm", errs[0])
        self.assertIn("_ZZZN2k27cable_r8fmt_mohm", errs[0])     # nested: its enclosing lambda belongs in the block

    def test_selftest_measured_is_the_closure_of_the_checks(self):
        edges = {"_ZN2k28selftest12_GLOBAL__N_19check_fooERNS1_3OutE": ["_ZN2k21aEv", "_ZN2k28selftest3refEv"],
                 "_ZN2k21aEv": ["_ZN2k21bEv.isra.0"], "_ZN2k21bEv.isra.0": [], "_ZN2k21cEv": ["_ZN2k21dEv"]}
        self.assertEqual(g.selftest_measured(edges), {"_ZN2k21aEv", "_ZN2k21bEv"})

    def test_selftest_placement_compares_sides_of_measured_functions(self):
        ship = "0803ff00 00000040 t a\n08040000 00000010 t b.isra.0\n0803f000 00000010 t c\n08000000 00000010 t z\n"
        st = "0803ffe0 00000040 t a\n08040010 00000010 t b\n08050000 00000010 t c\n08050000 00000010 t d\n"
        info, errs = g.check_selftest_placement(ship, st, {"a", "b", "c", "d"})
        self.assertEqual(len(errs), 2)      # a: zero-wait -> across the end; c: zero-wait -> wait-state; b same side
        self.assertIn("a: zero-wait in the shipping image, across the window end at 0x0803ffe0 in the selftest image", errs[0])
        self.assertIn("c: zero-wait", errs[1])
        self.assertIn("3 measured functions out of line in both images, 2 on another side", info[0])
        self.assertIn("1 out of line only in the selftest image", info[0])
        info, errs = g.check_selftest_placement(ship + "08050000 00000010 t CSWTCH.1\n08060000 00000010 t CSWTCH.2\n",
                                                st + "08000000 00000010 t _ZN2k28selftest3fooEv\n08050000 00000010 t CSWTCH.1\n",
                                                None)
        self.assertEqual(len(errs), 2)
        self.assertIn("4 functions out of line in both images", info[0])

        moved = g.check_selftest_placement("0803ffe0 00000040 t a\n", "0803ffe8 00000040 t a\n", None)[1]
        self.assertEqual(len(moved), 1)     # the crossing function keeps its address too

    def test_selftest_bodies_by_side(self):
        nm = ("0803f90c 000001d4 t _ZN2k28selftest12_GLOBAL__N_114check_fc_protoERNS1_3OutE\n"
              "0805f170 00000140 t _ZN2k28selftest12_GLOBAL__N_117check_readout_fmtERNS1_3OutE\n"
              "0803f8f4 00000018 t _ZN2k28selftest12_GLOBAL__N_18fnv_stepEmm\n")
        self.assertEqual(g.selftest_bodies(nm), (["fc_proto"], ["readout_fmt"]))

    HOT_SYMS = "08004434 T __hot_start\n08005000 T __hot_end\n"

    def test_a_pin_outside_the_hot_block_is_fatal(self):
        nm = self.HOT_SYMS + "08004500 00000040 t _ZN2k23fooEv\n08060001 00000010 t _ZN2k23barEv\n"
        errs, _ = g.list_errors(nm, "P 5.0 64 _ZN2k23fooEv\nP 1.0 16 _ZN2k23barEv\n")
        self.assertEqual(len(errs), 1)
        self.assertIn("1 P-listed", errs[0])
        self.assertIn("_ZN2k23barEv", errs[0])
        self.assertEqual(g.list_errors(nm, "P 5.0 64 _ZN2k23fooEv\n")[0], [])

    def test_a_pin_that_matches_no_function_is_fatal(self):
        nm = self.HOT_SYMS + "08004500 00000040 t _ZN2k23fooEv\n"
        errs, _ = g.list_errors(nm, "P 5.0 64 _ZN2k23fooEv\nP 0.0 16 _ZN2k23oldEv\nH 1.0 16 _ZN2k24old2Ev\n")
        self.assertEqual(len(errs), 1)
        self.assertIn("_ZN2k23oldEv", errs[0])
        self.assertNotIn("old2", errs[0])                  # a sampled name is only stale

    def test_a_sampled_function_past_the_window_is_fatal_and_named(self):
        nm = (self.HOT_SYMS + "08010001 00000020 t _ZN2k23hotEv\n0803fff1 00000020 t _ZN2k23edgeEv\n"
              "08050001 00000030 t _ZN2k23lateEv.isra.0\n08051001 00000010 t _ZN2k23lateEv.cold\n")
        lst = "H 9.0 32 _ZN2k23hotEv\nH 0.5 32 _ZN2k23edgeEv\nH 1.5 48 _ZN2k23lateEv\n"
        errs, _ = g.list_errors(nm, lst)
        self.assertEqual(len(errs), 1)
        self.assertIn("2 H-listed", errs[0])               # edge crosses the window end, late lies past it
        self.assertIn("heat 1.5 _ZN2k23lateEv", errs[0])
        self.assertNotIn("_ZN2k23hotEv", errs[0])
        self.assertNotIn(".cold", errs[0])                 # a cold part of a split function is never judged
        self.assertEqual(g.list_errors(nm, "H 9.0 32 _ZN2k23hotEv\n")[0], [])

    def test_delay_loops_are_never_placed_by_design(self):
        nm = self.HOT_SYMS + "08064201 00000080 t _ZN2k27systick8delay_msEm\n"
        self.assertEqual(g.list_errors(nm, "H 78.0 128 _ZN2k27systick8delay_msEm\n")[0], [])

    def test_unlisted_code_past_the_window_is_info_not_an_error(self):
        nm = self.HOT_SYMS + "08050001 00000300 t _ZN2k23newEv\n08050501 00000100 t _ZN2k24new2Ev\n"
        errs, info = g.list_errors(nm, "H 1.0 16 _ZN2k23oldEv\n")
        self.assertEqual(errs, [])
        self.assertIn("2 k2 functions (1024 B)", info[0])
        self.assertIn("_ZN2k23newEv 768 B", info[0])

    BODY = "_ZN2k28selftest12_GLOBAL__N_1{}check_{}ERNS1_3OutE"
    FNV = "_ZN2k28selftest12_GLOBAL__N_18fnv_stepEmm"
    CLASSES = {"pd_sink": "deadline", "pd_codec": "deadline", "ufcs_codec": "deadline", "systick": "hot"}

    def body(self, addr, size, check, digits="14"):
        return f"{addr + 0x08000000:08x} {size:08x} t " + self.BODY.format(digits, check) + "\n"

    def test_bodies_and_helpers_in_the_window_pass(self):
        st = ("08004434 T __hot_start\n08010b4c T __hot_end\n0803fa64 T __zw_match_inside_end\n"
              f"0803fa65 00000018 t {self.FNV}\n" + self.body(0x3fa7d, 0x398, "pd_sink", "13") +
              self.body(0x3fe15, 0x10c, "ufcs_codec", "16") + self.body(0x43301, 0x494, "adc_calc") + "0803ff20 T __zw_match_end\n")
        info, errs = g.body_window_errors("", st, self.CLASSES, {})
        self.assertEqual(errs, [])
        self.assertIn("fnv_step, pd_sink, ufcs_codec", info[0])      # adc_calc is a cold check: not judged

    def test_a_hot_body_or_a_timed_helper_past_the_window_fails(self):
        st = self.body(0x643c8, 0x1d8, "systick") + "0806000d 0000002c t _ZN2k28selftest12_GLOBAL__N_15timedEPFbRNS1_3OutEES3_bRb\n"
        errs = g.body_window_errors("", st, self.CLASSES, {})[1]
        self.assertEqual(len(errs), 1)
        self.assertIn("systick 472 B", errs[0])
        self.assertIn("timed 44 B", errs[0])

    def test_moved_functions_are_left_out_unless_a_check_reaches_them(self):
        ship, st = "0803f000 00000010 t a\n0803f010 00000010 t b\n", "08043000 00000010 t a\n08043010 00000010 t b\n"
        self.assertEqual(len(g.check_selftest_placement(ship, st, None)[1]), 2)
        self.assertEqual(g.check_selftest_placement(ship, st, None, {"a", "b"})[1], [])
        nm = st + "08043000 T __st_evict_start\n08043020 T __st_evict_end\n"
        check = "_ZN2k28selftest12_GLOBAL__N_19check_xERNS1_3OutE"
        self.assertEqual(g.selftest_evicted(nm, "", "", {check: []}), ({"a", "b"}, []))
        moved, errs = g.selftest_evicted(nm, "", "", {check: ["b"]})
        self.assertEqual(moved, {"a", "b"})
        self.assertEqual(len(errs), 1)
        self.assertIn("b: moved past the window", errs[0])
        self.assertEqual(g.selftest_evicted(st, "", "", {}), (set(), []))

    def test_bodies_in_the_window_must_start_32_aligned(self):
        st = (self.body(0x3fa80, 0x398, "pd_sink", "13") + self.body(0x3fe15, 0x10c, "ufcs_codec", "16") +
              self.body(0x3fd25, 0x20, "systick", "15") + self.body(0x43301, 0x494, "pd_codec") +
              self.body(0x3ff01, 0x20, "adc_calc"))     # a cold check, or one past the window, is not judged
        errs = g.body_alignment_errors(st, self.CLASSES, {})
        self.assertEqual(len(errs), 2)
        self.assertIn("ufcs_codec", errs[0] + errs[1])
        self.assertIn("systick", errs[0] + errs[1])
        self.assertEqual(g.body_alignment_errors(self.body(0x3fe20, 0x10c, "ufcs_codec", "16"), self.CLASSES, {}), [])

    def test_a_body_past_the_window_says_how_short_and_what_crowds_it(self):
        st = ("08004434 T __hot_start\n08010b4c T __hot_end\n08010000 00000100 t kRdHot\n0803fa64 T __zw_match_inside_end\n"
              f"0803fa65 00000018 t {self.FNV}\n" + self.body(0x3fa7d, 0x398, "pd_sink", "13") + self.body(0x3fe15, 0x7c, "old_hot") +
              self.body(0x43781, 0x10c, "ufcs_codec", "16") + "0803ff20 T __zw_match_end\n0803ff85 000006d0 t _ZN2k22Ui9draw_slotEj\n")
        info, errs = g.body_window_errors("", st, self.CLASSES, {})
        self.assertEqual(len(errs), 1)
        self.assertIn("ufcs_codec 268 B", errs[0])
        self.assertIn("100 B of slack free", errs[0])
        self.assertIn("kRdHot 256 B", errs[0])             # only in the selftest image's hot block
        self.assertIn("old_hot 124 B", errs[0])            # another body holding slack
        self.assertNotIn("pd_sink 920", errs[0].split("Crowding")[0])

    def test_selftest_slow_checks_names_wait_state_copies_of_inlined_code(self):
        src = '{"pd_codec", check_pd_codec, 0x1u, false},\n{"fmt_line", check_fmt_line, 0x2u, false},\n'
        edges = {"_ZN2k28selftest12_GLOBAL__N_114check_pd_codecERNS1_3OutE": ["dec", "hot_inl", "cold_inl"],
                 "_ZN2k28selftest12_GLOBAL__N_114check_fmt_lineERNS1_3OutE": ["fmt"]}
        ship = "08050000 00000010 t dec\n08050000 00000010 t fmt\n"
        st = ("08050000 00000010 t dec\n08050000 00000010 t fmt\n0803f000 00000010 t hot_inl\n"
              "08060000 00000010 t cold_inl.isra.0\n")
        self.assertEqual(g.selftest_slow_checks(edges, src, ship, st), {"pd_codec": ["cold_inl"]})
    def test_fill_is_reported_never_failed(self):
        info, errs = g.check_hot(NM_HOT.replace("0801694c T __hot_end", "0801694c T __hot_end\n0801694c T __hot_fill_start\n"
                                                "08050000 T __hot_fill_end\n080b0000 T _etext"))
        self.assertEqual(errs, [])
        self.assertIn("zero-wait fill 169652 B (65536 B more past the window)", info[1])
        self.assertIn("100.0 %", info[1])
        self.assertEqual(len(info), 2)
        info, errs = g.check_hot(NM_HOT.replace("0801694c T __hot_end", "0801694c T __hot_end\n0801694c T __hot_fill_start\n"
                                                "08030000 T __hot_fill_end\n080b0000 T _etext"))
        self.assertEqual(errs, [])
        self.assertIn("unranked 65536 B, free 0 B", info[1])
        self.assertIn("WARNING (info only): 65536 B", info[2])
        self.assertIn("WARNING (info only): no zero-wait fill", g.check_hot(NM_HOT)[0][1])

    def test_lambdas_of_cold_functions_and_placed_lambdas_pass(self):
        nm = NM_HOT + """08005000 T _ZN2k27ctsweep9summarizeESt4spanIKsLj4294967295EEjS3_j
08005100 t _ZZN2k27ctsweep9summarizeESt4spanIKsLj4294967295EEjS3_jENKUljE0_clEj
08060000 T _ZN2k24menu4openEv
08060100 t _ZZN2k24menu4openEvENKUlvE_clEv
"""
        self.assertEqual(g.check_hot(nm)[1], [])

    def test_hot_list_coverage_counts_kept_bytes_samples_and_drift(self):
        nm = ("08004435 0000004c t _ZN2k23i2c4pollEv\n08010001 00000010 t _ZN2k23lcd4fillEv.isra.0\n"
              "08050001 00000020 t _ZN2k24menu4openEv\n08060001 00000008 t _ZN2k25pinned4tickEv\n")
        lst = ("# header\nP 6.0 76 _ZN2k23i2c4pollEv\nP 0.0 8 _ZN2k25pinned4tickEv\nH 2.0 16 _ZN2k23lcd4fillEv\n"
               "H 1.0 32 _ZN2k24menu4openEv\nH 1.0 4 _ZN2k23old4goneEv\n")
        info = g.list_coverage(nm, lst)
        self.assertIn("5 names, 4 matched; 92 B kept in the window, 40 B past it; 80.0 % of the profile's samples", info[0])
        self.assertIn("1 hot-list names match nothing (10.0 %", info[1])
        self.assertIn("1 pins lie past the window", info[2])


import contextlib
import json
import re
import tempfile

import perf_gate as pg

# `selftest` output as the shell prints it (CRLF, the shell's own `err:` echo line first, a FAIL's want= row), numbers
# from the hot-text device runs; the header carries the build (fw=) since the perf step needs it.
ROWS = [("scale_div", 59172, "1/1"), ("adc_calc", 41540, "1/1"), ("power_calc", 17403, "2/2"), ("readout_fmt", 17579, "1/1"),
        ("buttons", 3354, "1/1"), ("one_euro", 15826, "1/1"), ("blend565", 18420, "1/1"), ("ws_fast", 20100, "1/1"),
        ("ws_slow", 61020, "0/1")]


def selftest_text(fw="1.0.1-105-aaaa1111", rows=ROWS, hot=1, fail=(), skip=(), summary=True, scale=None):
    out = ["err: unknown command (help)", f"math selftest (arch=m4f opt=Os math_errno=off hot={hot} fw={fw}):"]
    total = 0
    for name, cyc, zw in rows:
        cyc = int(cyc * scale.get(name, 1.0)) if scale else cyc
        if name in skip:
            out.append(f"  [SKIP] {name:12}")
            continue
        total += cyc
        out.append(f"  [{'FAIL' if name in fail else 'PASS'}] {name:12} sum=0x7EF9EC51  cyc={cyc} zw={zw}")
        if name in fail:
            out.append("         want=0x00000001")
    n = len(rows) - len(skip)
    if summary:
        out.append(f"{'FAIL' if fail else 'PASS'} {n - len(fail)}/{n} checks"
                   + (f" ({len(skip)} skipped)" if skip else "") + f", total_cyc={total}")
    return "\r\n".join(out) + "\r\n"


def seeded_baseline(version="1.0.1-105-aaaa1111", extra=None, classes=None):
    """Every ROWS check hot (the canaries canary) unless `classes` says otherwise."""
    runs = [pg.parse_selftest(selftest_text(fw=version)) for _ in range(3)]
    prev = {"classes": {n: "canary" if n.startswith("ws_") else "hot" for n, _, _ in ROWS}}
    prev["classes"].update(classes or {})
    b = pg.make_baseline(runs, version, prev=prev)
    b["checks"].update(extra or {})
    return b


@contextlib.contextmanager
def no_lock():
    yield


@contextlib.contextmanager
def busy_lock():
    raise pg.DeviceBusy("held by pid 4242: k2_remote.py")
    yield


class PerfParse(unittest.TestCase):
    def test_header_rows_and_summary(self):
        r = pg.parse_selftest(selftest_text())
        self.assertEqual((r["fw"], r["hot"], r["arch"]), ("1.0.1-105-aaaa1111", 1, "m4f"))
        self.assertEqual(r["order"][0], "scale_div")
        self.assertEqual(r["checks"]["ws_slow"], {"status": "PASS", "sum": "7EF9EC51", "cyc": 61020, "zw": 0, "zw_n": 1})
        self.assertEqual(r["summary"]["passed"], 9)
        self.assertEqual(r["summary"]["total"], 9)

    def test_fail_skip_and_missing_summary(self):
        r = pg.parse_selftest(selftest_text(fail=("adc_calc",), skip=("one_euro",), summary=False))
        self.assertEqual(r["checks"]["adc_calc"]["status"], "FAIL")
        self.assertEqual(r["checks"]["one_euro"], {"status": "SKIP", "sum": None, "cyc": None, "zw": None, "zw_n": None})
        self.assertIsNone(r["summary"])
        r = pg.parse_selftest(selftest_text(skip=("one_euro",)))
        self.assertEqual(r["summary"]["skipped"], 1)

    def test_old_header_has_no_version(self):
        r = pg.parse_selftest("math selftest (arch=m4f opt=Os math_errno=off):\r\n  [PASS] scale_div   sum=0x1  cyc=5 zw=1\r\n")
        self.assertIsNone(r["fw"])

    def test_merge_takes_minimum_and_worst_zw(self):
        a = pg.parse_selftest(selftest_text(scale={"adc_calc": 1.0}))
        b = pg.parse_selftest(selftest_text(scale={"adc_calc": 1.1}))
        c = pg.parse_selftest(selftest_text(rows=[("adc_calc", 41000, 0)]))
        m = pg.merge_runs([a, b, c])["adc_calc"]
        self.assertEqual((m["cyc"], m["cyc_max"], m["zw"]), (41000, 45694, 0))


class PerfCompare(unittest.TestCase):
    def runs(self, **kw):
        return [pg.parse_selftest(selftest_text(**kw)) for _ in range(3)]

    def test_pass_when_identical(self):
        errs, notes, info = pg.compare(seeded_baseline(), self.runs())
        self.assertEqual((errs, notes), ([], []))
        self.assertEqual(len(info), len(ROWS))

    def test_pass_within_tolerance(self):
        # 2 % of 59172 is 1184 cycles; 3354 cycles gets the 50-cycle floor, so +40 is inside it
        errs, notes, _ = pg.compare(seeded_baseline(), self.runs(scale={"scale_div": 1.01, "buttons": 1.0119}))
        self.assertEqual((errs, notes), ([], []))

    def test_regression_fails(self):
        errs, _, info = pg.compare(seeded_baseline(), self.runs(scale={"adc_calc": 1.10}))
        self.assertEqual(len(errs), 1)
        self.assertIn("adc_calc: slower than the baseline", errs[0])
        self.assertTrue(any("SLOWER" in l and "adc_calc" in l for l in info))

    def test_small_check_regression_uses_the_cycle_floor(self):
        errs, _, _ = pg.compare(seeded_baseline(), self.runs(scale={"buttons": 1.05}))   # +167 > 67, tol is 67
        self.assertEqual(len(errs), 1)
        self.assertIn("buttons", errs[0])

    def test_improvement_is_a_notice_not_a_failure(self):
        errs, notes, _ = pg.compare(seeded_baseline(), self.runs(scale={"blend565": 0.8}))
        self.assertEqual(errs, [])
        self.assertEqual(len(notes), 1)
        self.assertIn("make perf-baseline", notes[0])

    def test_zw_drop_fails(self):
        rows = [(n, c, "1/2" if n == "power_calc" else z) for n, c, z in ROWS]
        errs, _, _ = pg.compare(seeded_baseline(), self.runs(rows=rows))
        self.assertEqual(len(errs), 1)
        self.assertIn("power_calc: zw 2/2 -> 1/2", errs[0])

    def test_zw_count_change_is_a_notice_and_the_old_flag_is_not_compared(self):
        rows = [(n, c, "1/3" if n == "power_calc" else z) for n, c, z in ROWS]
        errs, notes, _ = pg.compare(seeded_baseline(), self.runs(rows=rows))
        self.assertEqual(errs, [])
        self.assertTrue(any("power_calc: names 3 functions, the baseline 2" in n for n in notes))
        base = seeded_baseline()
        for e in base["checks"].values():
            e.pop("zw_n")
        rows = [(n, c, "0/1") for n, c, z in ROWS]
        self.assertEqual(pg.compare(base, self.runs(rows=rows))[0], [])

    def test_zw_zero_in_the_baseline_may_stay_zero(self):
        errs, _, _ = pg.compare(seeded_baseline(), self.runs())     # ws_slow is 0 on purpose
        self.assertEqual(errs, [])

    def test_fail_line_fails(self):
        errs, _, _ = pg.compare(seeded_baseline(), self.runs(fail=("one_euro",)))
        self.assertTrue(any("one_euro: FAIL" in e for e in errs))
        self.assertTrue(any("selftest reports FAIL" in e for e in errs))

    def test_unfinished_run_fails(self):
        errs, _, _ = pg.compare(seeded_baseline(), self.runs(summary=False))
        self.assertEqual(len([e for e in errs if "did not finish" in e]), 3)

    def test_skipped_or_missing_check_fails(self):
        errs, _, _ = pg.compare(seeded_baseline(), self.runs(skip=("adc_calc",)))
        self.assertTrue(any("adc_calc: SKIP" in e for e in errs))
        errs, _, _ = pg.compare(seeded_baseline(extra={"gone": {"cyc": 100, "zw": 1}}), self.runs())
        self.assertTrue(any("gone: missing" in e for e in errs))

    def test_new_check_is_a_notice(self):
        base = seeded_baseline()
        del base["checks"]["blend565"]
        errs, notes, _ = pg.compare(base, self.runs())
        self.assertEqual(errs, [])
        self.assertTrue(any("blend565: not in the baseline" in n for n in notes))


class PerfClasses(unittest.TestCase):
    """Judging by class (tools/perf_baseline.json `classes`, docs/dev/MATH_SELFTEST.md)."""
    def runs(self, **kw):
        return [pg.parse_selftest(selftest_text(**kw)) for _ in range(3)]

    def test_deadline_has_the_tight_tolerance(self):
        # 1.5 % of 41540: inside the hot 2 %, past the deadline 1 % (416 cycles)
        errs, _, _ = pg.compare(seeded_baseline(), self.runs(scale={"adc_calc": 1.015}))
        self.assertEqual(errs, [])
        errs, _, info = pg.compare(seeded_baseline(classes={"adc_calc": "deadline"}), self.runs(scale={"adc_calc": 1.015}))
        self.assertEqual(len(errs), 1)
        self.assertIn("adc_calc: slower than the baseline", errs[0])
        self.assertIn("deadline", errs[0])
        self.assertTrue(any("adc_calc" in l and "tol 416, deadline" in l for l in info))
        self.assertEqual(pg.tolerance({"cyc": 1000}, "deadline"), 25)

    def test_deadline_must_be_fully_zero_wait_even_when_the_baseline_was_not(self):
        rows = [(n, c, "1/2" if n == "power_calc" else z) for n, c, z in ROWS]
        base = pg.make_baseline(self.runs(rows=rows), "v", prev={"classes": {"power_calc": "deadline"}})
        errs, _, _ = pg.compare(base, self.runs(rows=rows))
        self.assertEqual(len(errs), 1)
        self.assertIn("power_calc: deadline check at zw 1/2", errs[0])
        base["classes"]["power_calc"] = "hot"                       # hot: the same count as the baseline is fine
        self.assertEqual(pg.compare(base, self.runs(rows=rows))[0], [])

    def test_cold_never_fails_on_cycles_or_zw(self):
        rows = [(n, c, "0/1" if n == "scale_div" else z) for n, c, z in ROWS]
        base = seeded_baseline(classes={"scale_div": "cold"})
        errs, notes, info = pg.compare(base, self.runs(rows=rows, scale={"scale_div": 1.5}))
        self.assertEqual((errs, notes), ([], []))
        self.assertTrue(any("scale_div" in l and "cold: info" in l and "zw 0/1" in l for l in info))

    def test_cold_gross_change_is_a_notice(self):
        base = seeded_baseline(classes={"scale_div": "cold"})
        for s in (2.5, 0.4):
            errs, notes, info = pg.compare(base, self.runs(scale={"scale_div": s}))
            self.assertEqual(errs, [])
            self.assertEqual(len(notes), 1)
            self.assertIn("scale_div: cold check moved past 2x", notes[0])
            self.assertTrue(any("scale_div" in l and "MOVED" in l for l in info))

    def test_cold_still_fails_on_a_fail_line_or_a_missing_row(self):
        base = seeded_baseline(classes={"one_euro": "cold"})
        errs, _, _ = pg.compare(base, self.runs(fail=("one_euro",)))
        self.assertTrue(any("one_euro: FAIL" in e for e in errs))
        errs, _, _ = pg.compare(base, self.runs(rows=[r for r in ROWS if r[0] != "one_euro"]))
        self.assertTrue(any("one_euro: missing" in e for e in errs))

    def test_no_class_is_judged_hot_with_a_notice(self):
        base = seeded_baseline()
        del base["classes"]["adc_calc"]
        errs, notes, _ = pg.compare(base, self.runs(scale={"adc_calc": 1.10}))
        self.assertTrue(any("adc_calc: slower" in e for e in errs))
        self.assertTrue(any("adc_calc: no class in the baseline, judged as hot" in n for n in notes))
        base["classes"]["blend565"] = "lukewarm"                   # an unknown class: the same
        notes = pg.compare(base, self.runs())[1]
        self.assertTrue(any("blend565: no class" in n for n in notes))

    def test_io_cycles_are_info_but_zw_must_hold(self):
        base = seeded_baseline(classes={"power_calc": "io"})
        errs, notes, info = pg.compare(base, self.runs(scale={"power_calc": 1.5}))
        self.assertEqual((errs, notes), ([], []))
        self.assertTrue(any("power_calc" in l and "io: info" in l for l in info))
        rows = [(n, c, "1/2" if n == "power_calc" else z) for n, c, z in ROWS]
        errs, _, _ = pg.compare(base, self.runs(rows=rows))
        self.assertEqual(len(errs), 1)
        self.assertIn("power_calc: zw 2/2 -> 1/2", errs[0])

    def test_deadline_gaps_lower_the_bar_by_their_count(self):
        rows = [(n, c, "1/2" if n == "power_calc" else z) for n, c, z in ROWS]
        base = pg.make_baseline(self.runs(rows=rows), "v", prev={"classes": {"power_calc": "deadline"},
                                                                 "zw_gaps": {"power_calc": ["pd::parse_vdm"]}})
        self.assertEqual(pg.compare(base, self.runs(rows=rows))[0], [])
        rows = [(n, c, "0/2" if n == "power_calc" else z) for n, c, z in ROWS]
        errs = pg.compare(base, self.runs(rows=rows))[0]
        self.assertTrue(any("deadline check at zw 0/2" in e and "1 accepted gap(s) (pd::parse_vdm)" in e for e in errs))

    def test_refresh_keeps_the_classes_and_gaps(self):
        b = seeded_baseline(classes={"adc_calc": "deadline", "gone": "cold"})
        b["zw_gaps"] = {"adc_calc": ["x"]}
        b["accepted"] = ["v1: adc_calc +5 %, more work"]
        again = pg.make_baseline(self.runs(), "v2", prev=b)
        self.assertEqual((again["classes"], again["zw_gaps"], again["accepted"]), (b["classes"], b["zw_gaps"], b["accepted"]))
        self.assertEqual((pg.make_baseline(self.runs(), "v")["classes"], pg.make_baseline(self.runs(), "v")["zw_gaps"]), ({}, {}))


class SelftestPins(unittest.TestCase):
    """The deadline checks' cold closure lies in the pinned block, which starts on a boundary (g.check_selftest_pins)."""
    MAP = """
.text           0x08004404    0x50000
 .text.selftest_body.02_pd_codec
                0x08041000       0x40 /tmp/cc1.ltrans0.ltrans.o
 .text._ZN2k22pd9parse_vdmEv
                0x08041040       0x20 /tmp/cc1.ltrans0.ltrans.o
 .text._ZN2k22pd4fastEv
                0x08005000       0x10 /tmp/cc1.ltrans0.ltrans.o
"""
    CODEC = "_ZN2k28selftest12_GLOBAL__N_114check_pd_codecERNS1_3OutE"
    NM = (f"08041001 00000040 t {CODEC}\n08041041 00000020 t _ZN2k22pd9parse_vdmEv\n08005001 00000010 t _ZN2k22pd4fastEv\n")
    DIS = "\n".join([f"08041000 <{CODEC}>:", " 8041000:\tf000 f800 \tbl\t8005000 <_ZN2k22pd4fastEv>",
                     " 8041010:\t08041041 \t.word\t0x08041041"])

    def pins(self, lo, hi, map_text=MAP):
        syms = (f"{lo:08x} T __st_pin_start\n{hi:08x} T __st_pin_end\n" if lo else "")
        return g.check_selftest_pins(self.DIS, self.NM + syms, map_text, {"pd_codec"})

    def test_inside_the_block_passes_and_the_window_is_left_out(self):
        info, errs = self.pins(0x08041000, 0x08041060)
        self.assertEqual(errs, [])
        self.assertIn("2 sections, 96 B at 0x08041000, 0 outside it", info[0])

    def test_outside_misaligned_or_missing_fails(self):
        errs = self.pins(0x08041000, 0x08041040)[1]
        self.assertEqual(len(errs), 1)
        self.assertIn(".text._ZN2k22pd9parse_vdmEv: past the window but outside", errs[0])
        self.assertIn("not on a 0x1000 boundary", self.pins(0x08041001, 0x08041060)[1][0])
        self.assertIn("no pinned block", self.pins(0, 0)[1][0])


class SelftestEntries(unittest.TestCase):
    """The selftest calls only what ships out of line, at the shipping size (g.selftest_entries / selftest_entry_faults)."""
    CHECK = "_ZN2k28selftest12_GLOBAL__N_118check_pd_codecERNS1_3OutE"
    READELF = "\n".join([
        "Symbol table '.symtab' contains 6 entries:",
        "   Num:    Value  Size Type    Bind   Vis      Ndx Name",
        f"     1: 08001001   120 FUNC    LOCAL  DEFAULT    2 {CHECK}",
        "     2: 08002001    40 FUNC    LOCAL  DEFAULT    2 _ZN2k28selftest12_GLOBAL__N_18run_textEv",
        "     3: 08003001    64 FUNC    LOCAL  DEFAULT    2 _ZN2k22pd10decode_pdoEm",
        "     4: 08004001    90 FUNC    LOCAL  DEFAULT    2 _ZN2k22pd9parse_vdmEv",
        "     5: 08005000    16 OBJECT  LOCAL  DEFAULT    2 kColors.2",
        "     6: 08006001    30 FUNC    LOCAL  DEFAULT    2 _ZN2k22pd8inlined_Ev",
    ])
    DISASM = "\n".join([
        f"08001000 <{CHECK}>:",
        " 8001000:\tf000 f800 \tbl\t8002000 <_ZN2k28selftest12_GLOBAL__N_18run_textEv>",
        " 8001004:\t4b01      \tldr\tr3, [pc, #4]",
        " 8001010:\t08003001 \t.word\t0x08003001",
        " 8001014:\t08005000 \t.word\t0x08005000",
        "",
        "08002000 <_ZN2k28selftest12_GLOBAL__N_18run_textEv>:",
        " 8002000:\tf000 f800 \tbl\t8004000 <_ZN2k22pd9parse_vdmEv>",
        " 8002004:\tf000 f800 \tb.w\t8006000 <_ZN2k22pd8inlined_Ev>",
    ])

    def test_calls_words_and_helpers_are_followed_data_is_not(self):
        at, size = g.elf_funcs(self.READELF)
        self.assertNotIn(0x08005000, at)                            # an OBJECT is no entry point
        self.assertEqual(size["_ZN2k22pd10decode_pdoEm"], 64)
        e = g.selftest_entries(self.DISASM, at)
        self.assertEqual(e, {"pd_codec": ["_ZN2k22pd10decode_pdoEm", "_ZN2k22pd8inlined_Ev", "_ZN2k22pd9parse_vdmEv"]})

    def test_faults_are_missing_or_resized_functions(self):
        at, size = g.elf_funcs(self.READELF)
        e = g.selftest_entries(self.DISASM, at)
        ship = {"_ZN2k22pd10decode_pdoEm": 64, "_ZN2k22pd9parse_vdmEv": 80}
        f = g.selftest_entry_faults(e, size, ship)
        self.assertEqual(f, {"pd_codec": [("_ZN2k22pd8inlined_Ev", "not out of line in the shipping image"),
                                          ("_ZN2k22pd9parse_vdmEv", "80 B in the shipping image, 90 B here")]})
        ship.update({"_ZN2k22pd8inlined_Ev": 30, "_ZN2k22pd9parse_vdmEv": 90})
        self.assertEqual(g.selftest_entry_faults(e, size, ship), {})


class PerfSlowMarks(unittest.TestCase):
    def test_marks_follow_the_notes_of_the_same_image(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "ws.json"
            p.write_text(json.dumps({"version": "1.0.0-1-abc", "checks": {"pd_codec": ["a", "b"]}}))
            self.assertEqual(pg.slow_checks("1.0.0-1-abc", p), {"pd_codec": ["a", "b"]})
            self.assertEqual(pg.slow_checks("1.0.0-2-def", p), {})
            self.assertEqual(pg.slow_checks("x", Path(d) / "none.json"), {})
        lines = pg.mark_slow(["  pd_codec      100 cyc", "  fmt_line      200 cyc"], {"pd_codec": ["a", "b"]})
        self.assertIn("[may read slow: 2 functions inlined in shipping", lines[0])
        self.assertNotIn("read slow", lines[1])


class PerfBaselineFile(unittest.TestCase):
    def test_tolerance_follows_the_spread(self):
        runs = [pg.parse_selftest(selftest_text(scale={"adc_calc": s})) for s in (1.0, 1.1, 1.0, 1.0, 1.0)]
        b = pg.make_baseline(runs, "v")
        self.assertEqual(b["checks"]["adc_calc"]["cyc"], 41540)
        self.assertEqual(b["checks"]["adc_calc"]["tol"], 2 * 4154)     # twice the spread, above the 2 % floor
        self.assertNotIn("tol", b["checks"]["scale_div"])               # no spread: the default rule applies
        self.assertEqual((b["status"], b["version"], b["hot"], b["runs"]), ("seeded", "v", 1, 5))

    def test_per_check_tol_wins(self):
        self.assertEqual(pg.tolerance({"cyc": 100000, "tol": 7}), 7)
        self.assertEqual(pg.tolerance({"cyc": 100000}), 2000)
        self.assertEqual(pg.tolerance({"cyc": 1000}), 50)

    def test_the_committed_file_parses_and_is_consistent(self):
        b = pg.load_baseline()
        self.assertIn(b["status"], ("seeded", "unseeded"))
        if b["status"] == "seeded":
            self.assertTrue(b["checks"] and b["version"])
            for name, e in b["checks"].items():
                self.assertGreater(e["cyc"], 0, name)

    def test_every_check_has_a_class_that_matches_its_body_section(self):
        # The class (tools/perf_baseline.json) and the body's section (src/core/math_selftest.cpp) are set together: a
        # deadline or hot check ranks for the zero-wait slack (K2_ST_BODY), a cold or io one never does (K2_ST_COLD), a
        # canary keeps its own probe section. Accepted zw gaps belong to deadline checks only.
        src = (Path(pg.ROOT) / "src/core/math_selftest.cpp").read_text()
        classes = pg.load_baseline()["classes"]
        cases = dict(re.findall(r'\{"(\w+)", (check_\w+),', src))
        self.assertTrue(cases)
        for name, fn in cases.items():
            self.assertIn(classes.get(name), pg.CLASSES, name)
            m = re.search(r"(K2_ST_BODY|K2_ST_COLD)\(\"[^\"]*\"\) bool " + fn + r"\(", src)
            want = {"deadline": "K2_ST_BODY", "hot": "K2_ST_BODY", "cold": "K2_ST_COLD", "io": "K2_ST_COLD"}.get(classes[name])
            self.assertEqual(m.group(1) if m else None, want, name)
        self.assertEqual(set(classes) - set(cases), set())         # no class for a check that no longer exists
        for name, gaps in pg.load_baseline().get("zw_gaps", {}).items():
            self.assertEqual(classes.get(name), "deadline", name)
            body = re.search(r"bool " + cases[name] + r"\(Out& o\) \{\n(.*?)\n\}\n", src, re.S).group(1)
            for gap in gaps:                                        # a gap the check stopped naming would lower the bar
                self.assertIn(f"touch(o, &{gap});", body, f"{name}: {gap}")
        ranks = re.findall(r'K2_ST_BODY\("(\d+)_\w+"\) bool check_', src)
        self.assertEqual(len(ranks), len(set(ranks)))               # one rank per check body (its helpers may share it)

    def test_image_version_from_the_fwid_record(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / "img.bin"
            p.write_bytes(bytes(3076) + b"K2FW" + b"1.0.1-105-aaaa1111".ljust(44, b"\0") + b"code")
            self.assertEqual(pg.image_version(p), "1.0.1-105-aaaa1111")
            p.write_bytes(bytes(3076) + b"XXXX" + bytes(44))
            self.assertIsNone(pg.image_version(p))
            self.assertIsNone(pg.image_version(Path(d) / "missing.bin"))


class PerfStep(unittest.TestCase):
    """perf_check end to end with a fake serial runner and lock: what the gate prints and returns."""
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.path = Path(self.tmp.name) / "perf_baseline.json"
        self.log = []

    def seed(self, b):
        self.path.write_text(json.dumps(b))

    def check(self, built, runner, lock=no_lock):
        return pg.perf_check(built, self.path, say=self.log.append, runner=runner, lock=lock)

    def test_pass(self):
        self.seed(seeded_baseline())
        calls = []
        def runner():
            calls.append(1)
            return selftest_text()
        self.assertIsNone(self.check("1.0.1-105-aaaa1111", runner))
        self.assertEqual(len(calls), pg.GATE_RUNS)          # the probe is run 1

    def test_regression_raises(self):
        self.seed(seeded_baseline())
        with self.assertRaises(pg.PerfError) as cm:
            self.check("1.0.1-105-aaaa1111", lambda: selftest_text(scale={"adc_calc": 1.2}))
        self.assertIn("adc_calc", str(cm.exception))

    def test_zw_drop_raises(self):
        self.seed(seeded_baseline())
        rows = [(n, c, "0/1") for n, c, z in ROWS]
        with self.assertRaises(pg.PerfError) as cm:
            self.check("1.0.1-105-aaaa1111", lambda: selftest_text(rows=rows))
        self.assertIn("zw 1/1 -> 0/1", str(cm.exception))

    def test_fail_line_raises(self):
        self.seed(seeded_baseline())
        with self.assertRaises(pg.PerfError) as cm:
            self.check("1.0.1-105-aaaa1111", lambda: selftest_text(fail=("buttons",)))
        self.assertIn("buttons: FAIL", str(cm.exception))

    def test_skip_on_version_mismatch(self):
        self.seed(seeded_baseline())
        calls = []
        def runner():
            calls.append(1)
            return selftest_text(fw="1.0.1-104-bbbb2222", scale={"adc_calc": 3.0})   # slow, but another build
        reason = self.check("1.0.1-105-aaaa1111", runner)
        self.assertIn("1.0.1-104-bbbb2222", reason)
        self.assertIn("1.0.1-105-aaaa1111", reason)
        self.assertEqual(len(calls), 1)                      # one probe, no measuring
        self.assertTrue(any("SKIPPED" in l for l in self.log))

    def test_skip_on_no_device(self):
        self.seed(seeded_baseline())
        def runner():
            raise pg.PerfError("cannot open /dev/ttyACM0: no such file")
        reason = self.check("1.0.1-105-aaaa1111", runner)
        self.assertTrue(reason.startswith("no device"))
        self.assertIsNone(pg.probe_device(port="/nonexistent/ttyACM9")[0])

    def test_skip_when_the_shell_has_no_selftest_header(self):
        self.seed(seeded_baseline())
        self.assertIn("no device", self.check("v", lambda: "err: unknown command (help)\r\n"))

    def test_skip_when_the_build_has_no_selftest_hint_to_build_it(self):
        self.seed(seeded_baseline())
        calls = []
        def runner():
            calls.append(1)
            return "err: selftest not available\r\n"
        reason = self.check("v", runner)
        self.assertNotIn("no device", reason)
        self.assertIn("K2_SELFTEST=1", reason)
        self.assertEqual(len(calls), 1)
        self.assertTrue(any("SKIPPED" in l and "K2_SELFTEST=1" in l for l in self.log))
        self.assertTrue(pg.finished("err: selftest not available\r\n"))     # the serial read stops at once, not after 15 s
        self.assertFalse(pg.finished("math selftest (arch=m4f):\r\n"))

    def test_skip_when_unseeded_and_the_device_is_left_alone(self):
        self.seed(pg.UNSEEDED)
        def runner():
            raise AssertionError("touched the device")
        reason = self.check("v", runner, lock=busy_lock)
        self.assertIn("unseeded", reason)
        self.assertTrue(any("SKIPPED (unseeded" in l for l in self.log))

    def test_missing_baseline_file_counts_as_unseeded(self):
        self.assertIn("unseeded", self.check("v", lambda: ""))

    def test_skip_when_another_tool_holds_the_device(self):
        self.seed(seeded_baseline())
        reason = self.check("v", lambda: selftest_text(), lock=busy_lock)
        self.assertIn("device busy", reason)

    def test_baseline_refresh_writes_the_file(self):
        self.seed(pg.UNSEEDED)
        b = pg.perf_baseline("1.0.1-105-aaaa1111", self.path, say=self.log.append, runner=selftest_text, lock=no_lock)
        self.assertEqual(json.loads(self.path.read_text())["version"], "1.0.1-105-aaaa1111")
        self.assertEqual(b["runs"], pg.BASELINE_RUNS)
        self.assertIsNone(self.check("1.0.1-105-aaaa1111", selftest_text))     # and it then passes

    def test_baseline_subset_keeps_the_other_checks(self):
        self.seed(seeded_baseline())
        before = json.loads(self.path.read_text())
        runner = lambda: selftest_text(scale={"adc_calc": 1.5})
        pg.perf_baseline("1.0.1-105-aaaa1111", self.path, say=self.log.append, runner=runner, lock=no_lock, only=["adc_calc"])
        after = json.loads(self.path.read_text())
        self.assertGreater(after["checks"]["adc_calc"]["cyc"], before["checks"]["adc_calc"]["cyc"])
        self.assertEqual(after["checks"]["adc_calc"]["fw"], "1.0.1-105-aaaa1111")
        for name, entry in before["checks"].items():
            if name != "adc_calc":
                self.assertEqual(after["checks"][name], entry)
        self.assertEqual((after["version"], after["classes"]), (before["version"], before["classes"]))
        with self.assertRaises(pg.PerfError):
            pg.perf_baseline("1.0.1-105-aaaa1111", self.path, say=print, runner=selftest_text, lock=no_lock, only=["nope"])
        self.assertEqual(pg.checks_arg(["--baseline", "--checks=a,b"]), ["a", "b"])
        self.assertIsNone(pg.checks_arg(["--baseline"]))

    def test_baseline_refresh_refuses_another_build_and_failing_runs(self):
        with self.assertRaises(pg.PerfError):
            pg.perf_baseline("1.0.1-106-cccc3333", self.path, say=print, runner=selftest_text, lock=no_lock)
        with self.assertRaises(pg.PerfError):
            pg.perf_baseline(None, self.path, say=print, runner=lambda: selftest_text(fail=("adc_calc",)), lock=no_lock)
        self.assertFalse(self.path.exists())


class GateSkips(unittest.TestCase):
    def test_hot_step_is_skipped_for_the_no_placement_image(self):
        before = len(g.SKIPPED)
        old = g.NO_HOT_BLOCK
        g.NO_HOT_BLOCK = True
        try:
            g.step_hot()                       # must not touch the ELF / docker
        finally:
            g.NO_HOT_BLOCK = old
        self.assertEqual(len(g.SKIPPED), before + 1)
        g.SKIPPED.pop()


class ImageFree(unittest.TestCase):
    # .data loads at _sidata; the image ends after its bytes. 2028 B free is the measured compat-trim build.
    SYM = {"_sidata": 0x080CA478, "_sdata": 0x20000000, "_edata": 0x2000039C}

    def test_free_is_app_end_minus_image_end(self):
        line, warn, err = g.image_free(self.SYM)
        self.assertEqual(line, "  image free 2028 B (to 0x080CB000)")
        self.assertTrue(warn)
        self.assertFalse(err)

    def test_thresholds(self):
        at = lambda free: g.image_free({**self.SYM, "_sidata": g.APP_END - 0x39C - free})[1:]
        self.assertEqual(at(4096), (False, False))
        self.assertEqual(at(4095), (True, False))
        self.assertEqual(at(512), (True, False))
        self.assertEqual(at(511), (False, True))

    def test_missing_symbols_are_an_error(self):
        self.assertTrue(g.image_free({})[2])


class MovingBaseline(unittest.TestCase):
    NOW = {"text": 812364, "data": 4, "bss": 111264, "free": 2068}

    def test_last_gate_round_trip(self):
        self.assertEqual(g.parse_last_gate(g.format_last_gate(self.NOW)), self.NOW)
        self.assertIsNone(g.parse_last_gate("text=1\n"))           # a partial record is no baseline

    def test_last_gate_path_per_branch(self):
        self.assertEqual(g.last_gate_path(Path("/s"), "k2/compat-trim"), Path("/s/last-gate-k2-compat-trim.txt"))

    def test_deltas_and_the_1024_b_step_warning(self):
        last = {**self.NOW, "text": self.NOW["text"] - 1024, "free": 3092}
        lines, warn = g.moving_report(self.NOW, last, None)
        self.assertFalse(warn)
        self.assertIn("  vs last passing gate: text +1024 B, data +0 B, bss +0 B, image free 3092 -> 2068 B", lines)
        self.assertIn("  vs HEAD~1: no size_track snapshot", lines)
        lines, warn = g.moving_report(self.NOW, {**last, "text": last["text"] - 1}, None)
        self.assertTrue(warn)

    def test_parent_snapshot_delta(self):
        parent = {"meta": {"version": "1.3.0-937-272482c9"}, "totals": {"free": 2184}}
        lines, warn = g.moving_report(self.NOW, None, parent)
        self.assertFalse(warn)
        self.assertIn("  vs last passing gate: none on this branch yet", lines)
        self.assertIn("  vs HEAD~1 (1.3.0-937-272482c9): image +116 B, image free 2184 -> 2068 B", lines)

    def test_a_passing_gate_records_and_snapshots(self):
        import tempfile
        calls = []
        old = (g.SIZE_NOW, g.size_store, g.current_branch, g.run)
        with tempfile.TemporaryDirectory() as d:
            try:
                g.SIZE_NOW, g.size_store, g.current_branch = self.NOW, (lambda: Path(d)), (lambda: "k2/x")
                g.run = lambda cmd, **kw: calls.append(cmd) or subprocess.CompletedProcess(cmd, 0, "snapshot ok\n", "")
                g.record_passing_gate()
                self.assertEqual(g.parse_last_gate((Path(d) / "last-gate-k2-x.txt").read_text()), self.NOW)
                self.assertEqual(calls[0][-1], "snap")
                with unittest.mock.patch.object(g, "QUICK", True):     # the baseline moves, the snapshot is the full gate's
                    g.record_passing_gate()
                self.assertEqual(len(calls), 1)
            finally:
                g.SIZE_NOW, g.size_store, g.current_branch, g.run = old

    def test_release_reference_never_warns(self):
        lines = g.release_report(self.NOW, {"text": 700000, "data": 4, "bss": 100000})
        self.assertEqual(lines[0], "  release reference (tools/size_baseline.txt): text 812364 (+112364), data 4 (+0), bss 111264 (+11264)")


if __name__ == "__main__":
    unittest.main()
