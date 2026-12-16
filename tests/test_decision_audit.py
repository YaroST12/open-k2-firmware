#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Host tests for tools/decision_audit.py."""
import json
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
            "// header\n"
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
            sl = da.extract_function_slice(p, start_line=2, max_lines=50, context_before=1)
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

    def test_parse_decision_response_and_rank(self):
        sample = {
            "answers": {
                "duplicated_branches": {"noul": 0.88, "confidence": 0.91},
                "primary_driver": {
                    "choice": "duplicated_branches_or_dispatch",
                    "confidence": 0.85,
                    "probabilities": {"duplicated_branches_or_dispatch": 0.85},
                },
                "flash_roi": {"score": 2.4, "confidence": 0.80, "probabilities": [0.05, 0.1, 0.35, 0.5]},
                "stack_ram_roi": {"score": 1.2, "confidence": 0.70, "probabilities": []},
                "refactor_safety": {"score": 1.8, "confidence": 0.90, "probabilities": []},
            },
            "usage": {"totalInputTokens": 1200, "totalOutputTokens": 0},
        }
        parsed = da.parse_decision_response(sample)
        self.assertEqual(parsed["input_tokens"], 1200)
        self.assertEqual(parsed["output_tokens"], 0)
        self.assertAlmostEqual(parsed["answers"]["flash_roi"]["value"], 2.4)

        ranked = da.rank_findings(
            [
                {
                    "name": "k2::Small()",
                    "source_path": "src/ui/s.cpp",
                    "line": 1,
                    "flash_bytes": 900,
                    "stack_bytes": 32,
                    "on_main_chain": False,
                    "on_isr_chain": False,
                    "decision": {"answers": {"flash_roi": {"value": 0.5}, "stack_ram_roi": {"value": 0.2}, "refactor_safety": {"value": 1.0}}},
                },
                {
                    "name": "k2::Big()",
                    "source_path": "src/ui/b.cpp",
                    "line": 2,
                    "flash_bytes": 5000,
                    "stack_bytes": 200,
                    "on_main_chain": True,
                    "on_isr_chain": False,
                    "decision": parsed,
                },
            ]
        )
        self.assertEqual(ranked[0]["name"], "k2::Big()")
        md = da.format_markdown_report(ranked, "gemini-decision-2")
        self.assertIn("duplicated_branches=0.88", md)
        self.assertIn("k2::Big()", md)


if __name__ == "__main__":
    unittest.main()
