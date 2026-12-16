#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Host tests for tools/decision_audit.py."""
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import decision_audit as da  # noqa: E402


class DecisionAuditTest(unittest.TestCase):
    def test_parse_functions_tsv_filters_and_aggregates_clones(self):
        tsv = (
            "size\tkind\tname\tsource\n"
            "3000\tt\tk2::Foo::bar(int)\tsrc/ui/foo.cpp:10\n"
            "600\tt\tk2::Foo::bar(int) [clone .constprop.0]\tsrc/ui/foo.cpp:10\n"
            "9000\tt\tlfs_mount\tthird_party/littlefs/lfs.c:50\n"
            "4000\tt\t_ZN2k2L6bitmapE\t-:0\n"
        )
        with tempfile.TemporaryDirectory() as td:
            p = Path(td) / "functions.tsv"
            p.write_text(tsv)
            spots = da.parse_functions_tsv(p)
        self.assertEqual(len(spots), 1)
        self.assertEqual(spots[0].name, "k2::Foo::bar(int)")
        self.assertEqual(spots[0].flash_bytes, 3600)

    def test_extract_function_slice_respects_strings_and_braces(self):
        src = (
            "void prev_fn() { return; }\n"
            "void demo() {\n"
            '    const char* s = "not a } brace";\n'
            "    if (s[0]) {\n"
            "        return;\n"
            "    }\n"
            "}\n"
            "void next_fn() { int x = 1; }\n"
        )
        with tempfile.TemporaryDirectory() as td:
            p = Path(td) / "demo.cpp"
            p.write_text(src)
            sl = da.extract_function_slice(p, start_line=3, max_lines=50, context_before=1)
        self.assertIn("void demo()", sl)
        self.assertIn('const char* s = "not a } brace";', sl)
        self.assertNotIn("next_fn", sl)

    def test_merge_hotspots_prioritizes_chain_and_stack(self):
        spots = [
            da.Hotspot("k2::A()", flash_bytes=2000, stack_bytes=0, source_path="src/ui/a.cpp", line=10),
            da.Hotspot("k2::B()", flash_bytes=1800, stack_bytes=0, source_path="src/ui/b.cpp", line=20),
        ]
        frames = {"k2::A()": 32, "k2::B()": 320}
        inlined = {"k2::B()": [("src/ui/b.cpp", 1000), ("src/pd/helper.cpp", 800)]}
        merged = da.merge_hotspots(spots, frames, main_chain={"k2::B()"}, isr_chain=set(), inlined=inlined)
        self.assertEqual([h.name for h in merged], ["k2::B()", "k2::A()"])
        self.assertTrue(merged[0].on_main_chain)
        self.assertFalse(merged[1].on_main_chain)
        self.assertEqual(merged[0].inlined_from, [("src/pd/helper.cpp", 800)])

    def test_parse_readelf_sections_and_ram_classification(self):
        re_txt = (
            "  [ 5] .text             PROGBITS        08004404 004404 0c0000 00  AX  0   0  4\n"
            "  [ 8] .data             PROGBITS        20000000 0d0000 0003c8 00 WAX  0   0  8\n"
            "  [10] .mode_sniff       NOBITS          200003c8 0d03c8 004000 00  WA  0   0  4\n"
            "  [12] .bss              NOBITS          200043c8 0d03c8 00e6ec 00  WA  0   0  8\n"
            "  [13] .noinit           NOBITS          20012ab8 0d03c8 002a58 00  WA  0   0  8\n"
        )
        secs = da.parse_readelf_sections(re_txt)
        self.assertEqual(secs[".bss"], (0x200043C8, 0x00E6EC))
        nm_txt = (
            "20000228 000000ac t k2::flash::ram_program()\t/workspace/src/drivers/flash.cpp:35\n"
            "200003c8 00004000 b k2::dpsniff::g_buf\n"
            "20005570 00005ed8 b k2::g_ui\n"
            "20012c98 00002878 b k2::pdtrace::g_nv\n"
            "08050000 00001000 r k2::kBigTable\t/workspace/src/pd/table.cpp:12\n"
        )
        syms = da.parse_llvm_nm(nm_txt)
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            (root / "src/pd").mkdir(parents=True)
            (root / "src/pd/table.cpp").write_text("\n" * 15 + "const int kBigTable[256] = {};\n")
            ram = da.collect_ram_targets(secs, syms, root=root)
        by_name = {r.name: r for r in ram}
        self.assertNotIn("k2::flash::ram_program()", by_name)
        self.assertEqual(by_name["k2::dpsniff::g_buf"].section, "OVERLAY")
        self.assertEqual(by_name["k2::g_ui"].section, ".bss")
        self.assertTrue(by_name["k2::g_ui"].exceeds_4kb)
        self.assertEqual(by_name["k2::pdtrace::g_nv"].section, ".noinit")
        self.assertEqual(by_name["k2::kBigTable"].section, ".rodata")

    def test_collect_perf_targets_flags_zw_spill(self):
        with tempfile.TemporaryDirectory() as td:
            zw = Path(td) / "zw_hot.txt"
            zw.write_text("P 100.0 500 _ZN2k23fooEv\nH 400.0 1200 _ZN2k23barEv\n")
            entries = da.parse_zw_hot(zw)
        mangled_elf = {"_ZN2k23fooEv": (0x08005000, 500), "_ZN2k23barEv": (0x08040200, 1200)}
        syms = [
            {"addr": 0x08005000, "size": 500, "kind": "T", "name": "k2::foo()", "path": "src/pd/foo.cpp", "line": 10},
            {"addr": 0x08040200, "size": 1200, "kind": "T", "name": "k2::bar()", "path": "src/ui/bar.cpp", "line": 20},
        ]
        perf = da.collect_perf_targets(entries, mangled_elf, syms)
        self.assertEqual(perf[0].name, "k2::bar()")
        self.assertTrue(perf[0].spilled_zw)
        self.assertFalse(perf[1].spilled_zw)

    def test_parse_decision_response_and_rankings(self):
        sample = {
            "answers": {
                "duplicated_branches": {"noul": 0.88, "confidence": 0.91},
                "primary_driver": {"choice": "duplicated_branches_or_dispatch", "confidence": 0.85, "probabilities": {}},
                "flash_roi": {"score": 2.4, "confidence": 0.80, "probabilities": []},
                "stack_ram_roi": {"score": 1.2, "confidence": 0.70, "probabilities": []},
                "ram_savings_roi": {"score": 2.6, "confidence": 0.88, "probabilities": []},
                "flash_rodata_roi": {"score": 0.5, "confidence": 0.60, "probabilities": []},
                "perf_cycles_roi": {"score": 2.1, "confidence": 0.85, "probabilities": []},
                "zw_window_relief_roi": {"score": 1.8, "confidence": 0.82, "probabilities": []},
                "refactor_safety": {"score": 1.8, "confidence": 0.90, "probabilities": []},
            },
            "usage": {"totalInputTokens": 1200, "totalOutputTokens": 0},
        }
        parsed = da.parse_decision_response(sample)
        self.assertEqual(parsed["input_tokens"], 1200)
        self.assertEqual(parsed["output_tokens"], 0)
        ranked_ram = da.rank_ram_findings([
            {"name": "a", "section": ".rodata", "size_bytes": 1024, "decision": parsed},
            {"name": "b", "section": ".bss", "size_bytes": 4096, "decision": parsed},
        ])
        self.assertEqual(ranked_ram[0]["name"], "b")
        ranked_perf = da.rank_perf_findings([
            {"name": "p1", "heat": 100.0, "spilled_zw": False, "decision": parsed},
            {"name": "p2", "heat": 400.0, "spilled_zw": True, "decision": parsed},
        ])
        self.assertEqual(ranked_perf[0]["name"], "p2")


if __name__ == "__main__":
    unittest.main()
