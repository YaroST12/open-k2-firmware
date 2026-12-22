#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Host tests for tools/decision_audit.py."""
import os
import subprocess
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

    def test_selftest_fill_ld_and_layout_diff(self):
        ld_txt = (
            "*(.text.hot.systick)\n"
            "__zw_match_inside_end = .;\n"
            "*(.text.hot.copy1)\n"
            "*(.text.selftest_body.00_fnv_step)\n"
            "*(.text.selftest_body.01_pd_sink)\n"
            "*(.text.selftest_body.04_systick)\n"
            "__zw_match_end = .;\n"
            "*(.text.selftest_body.02_pd_codec)\n"
            "*(.text.selftest_body.03_ufcs_codec)\n"
        )
        with tempfile.TemporaryDirectory() as td:
            p = Path(td) / "zw_fill.ld"
            p.write_text(ld_txt)
            info = da.parse_selftest_fill_ld(p)
        self.assertEqual(info["copies_zw"], 1)
        self.assertEqual(info["bodies_zw"], ["00_fnv_step", "01_pd_sink", "04_systick"])
        self.assertEqual(info["bodies_cold"], ["02_pd_codec", "03_ufcs_codec"])

        prev = {
            "bodies_zw": ["00_fnv_step", "01_pd_sink", "03_ufcs_codec"],
            "bodies_cold": ["02_pd_codec", "04_systick"],
            "room_slack_bytes": 1800,
            "st_pin_start": 0x08040000,
        }
        cur = {
            "bodies_zw": info["bodies_zw"],
            "bodies_cold": info["bodies_cold"],
            "room_slack_bytes": 1300,
            "st_pin_start": 0x08041000,
        }
        alerts = da.diff_layouts(prev, cur)
        joined = "\n".join(alerts)
        self.assertIn("03_ufcs_codec` moved ZW -> cold", joined)
        self.assertIn("04_systick` moved cold -> ZW", joined)
        self.assertIn("-500 B", joined)
        self.assertIn("0x08041000", joined)

    def test_collect_zw_occupants_and_parse_perf_log(self):
        zw = [{"kind": "H", "heat": 10.0, "bytes": 5000, "mangled": "_ZN2k210big_setupEv"}]
        mangled_elf = {"_ZN2k210big_setupEv": (0x08020000, 5000)}
        syms = [
            {"addr": 0x08020000, "size": 5000, "kind": "t", "name": "k2::big_setup()", "path": "src/ui/big.cpp", "line": 10},
            {"addr": 0x08005000, "size": 700, "kind": "t", "name": "k2::hot_wire()", "path": "src/pd/wire.cpp", "line": 20},
        ]
        occ = da.collect_zw_occupants(zw, mangled_elf, syms)
        self.assertEqual(occ[0].name, "k2::big_setup()")
        self.assertEqual(occ[0].elf_bytes, 5000)

        log = "- ufcs_codec: +41 % (23,357 -> 33,021 cycles)\n- result_rows: +6.8 %\n- pd_codec -25 % and systick -30 %\n"
        st_layout = {
            "room_slack_bytes": 1308,
            "unused_slack_bytes": 240,
            "bodies_zw": ["01_pd_sink", "04_systick"],
            "bodies_cold": ["03_ufcs_codec"],
            "check_bodies": {"ufcs_codec": {"addr": 0x080437A0, "size": 268, "in_zw": False}},
        }
        cases = da.parse_perf_log(log, st_layout, ["BODY FLIP"])
        by_name = {c.check_name: c for c in cases}
        self.assertAlmostEqual(by_name["ufcs_codec"].delta_pct, 41.0)
        self.assertIn("WAIT-STATE_COLD", by_name["ufcs_codec"].body_status)
        self.assertAlmostEqual(by_name["result_rows"].delta_pct, 6.8)
        self.assertAlmostEqual(by_name["pd_codec"].delta_pct, -25.0)

    def test_parse_ld_body_before_inside_end_is_not_cold(self):
        ld_txt = "*(.text.selftest_body.00_early)\n__zw_match_inside_end = .;\n*(.text.selftest_body.01_late)\n__zw_match_end = .;\n*(.text.selftest_body.02_cold)\n"
        with tempfile.TemporaryDirectory() as td:
            p = Path(td) / "zw_fill.ld"
            p.write_text(ld_txt)
            info = da.parse_selftest_fill_ld(p)
        self.assertEqual(info["bodies_inside"], ["00_early"])
        self.assertEqual(info["bodies_zw"], ["00_early", "01_late"])
        self.assertEqual(info["bodies_cold"], ["02_cold"])

    def test_room_ends_at_crossing_function_minus_margin(self):
        import unittest.mock as um
        ship = [
            {"addr": 0x0803FF84, "size": 0x200, "kind": "T", "name": "k2::Ui::draw_slot()", "path": "src/ui/x.cpp", "line": 1},
            {"addr": 0x08004434, "size": 0, "kind": "T", "name": "__hot_start", "path": "", "line": 0},
        ]
        inside_end = 0x0803FAE4
        st = [{"addr": inside_end, "size": 0, "kind": "T", "name": "__zw_match_inside_end", "path": "", "line": 0},
              {"addr": 0x08040010, "size": 600, "kind": "t", "name": "k2::selftest::(anonymous namespace)::check_pd_sink(Out&)", "path": "", "line": 0},
              {"addr": 0x08040300, "size": 612, "kind": "t", "name": "k2::selftest::(anonymous namespace)::check_ufcs_codec(Out&)", "path": "", "line": 0}]
        with tempfile.TemporaryDirectory() as td:
            d = Path(td)
            (d / "open_k2.elf").write_bytes(b"")
            (d / "zw_fill.ld").write_text("__zw_match_inside_end = .;\n__zw_match_end = .;\n*(.text.selftest_body.01_pd_sink)\n*(.text.selftest_body.03_ufcs_codec)\n")
            with um.patch.object(da, "run_host_elf_tools", return_value=({}, st, {})):
                lay = da.collect_selftest_layout(d, {}, ship)
        self.assertEqual(lay["room_slack_bytes"], 0x0803FF84 - inside_end - 16)
        self.assertEqual(lay["room_slack_bytes"], 1168)
        self.assertEqual(lay["bodies_cold_need_bytes"], 1212)
        self.assertEqual(lay["room_miss_bytes"], 44)

    def test_describe_build_dir_flags_foreign_version(self):
        import unittest.mock as um
        with tempfile.TemporaryDirectory() as td:
            root = Path(td) / "wt"
            (root / "build").mkdir(parents=True)
            other = Path(td) / "main" / "build"
            other.mkdir(parents=True)
            class R:  # noqa: D401
                stdout = "2f4e6a71\n"
            with um.patch.object(da.subprocess, "run", return_value=R()), \
                 um.patch("perf_gate.image_version", return_value="1.0.0-435-26b245ac"):
                info = da.describe_build_dir(other, root)
                note = "\n".join(da.format_build_note("shipping", info))
                info_ok = da.describe_build_dir(root / "build", root)
            self.assertFalse(info["matches_head"])
            self.assertTrue(info["outside_tree"])
            self.assertIn("WARNING", note)
            self.assertIn("1.0.0-435-26b245ac", note)
            self.assertFalse(info_ok["outside_tree"])
            with um.patch.object(da.subprocess, "run", return_value=R()), \
                 um.patch("perf_gate.image_version", return_value="1.0.0-435-2f4e6a71"):
                self.assertTrue(da.describe_build_dir(root / "build", root)["matches_head"])

    def _repo(self, td):
        """A git repository with one image source and a build dir; returns (root, git, commit hash of HEAD)."""
        root = Path(td)
        def git(*args):
            return subprocess.run(["git", "-c", "user.name=t", "-c", "user.email=t@t", *args], cwd=root, check=True, capture_output=True, text=True).stdout.strip()
        git("init", "-q")
        for p, t in (("src/a.cpp", "1"), ("other/a.txt", "1")):
            (root / p).parent.mkdir(exist_ok=True)
            (root / p).write_text(t)
        git("add", "src", "other")
        git("commit", "-qm", "one")
        (root / "build").mkdir()
        (root / "build" / "open_k2.elf").write_text("")
        return root, git, lambda: git("rev-parse", "--short=8", "HEAD")

    def test_stale_reason(self):
        with tempfile.TemporaryDirectory() as td:
            root, git, head = self._repo(td)
            b, first = root / "build", head()
            ver = f"1.0.0-1-{first}"
            self.assertEqual(da.stale_reason(b, ver, first, root), "")
            (root / "other/a.txt").write_text("2")
            git("commit", "-qam", "other")
            self.assertEqual(da.stale_reason(b, ver, first, root), "")          # not in the image
            (root / "src/a.cpp").write_text("2")
            self.assertIn("src/a.cpp", da.stale_reason(b, ver, first, root))     # an uncommitted edit counts
            git("commit", "-qam", "src")
            self.assertIn("2 commits behind HEAD, 1 image source", da.stale_reason(b, ver, first, root))
            os.utime(root / "src/a.cpp", (1, 1))
            self.assertEqual(da.stale_reason(b, ver + "-dirty", first, root), "")   # built after the last edit
            os.utime(root / "src/a.cpp", (2**32, 2**32))
            self.assertIn("src/a.cpp", da.stale_reason(b, ver + "-dirty", first, root))
            self.assertIn("not in this repository", da.stale_reason(b, "1.0.0-1-0123abcd", "0123abcd", root))
            self.assertIn("names no commit", da.stale_reason(b, None, "", root))
            self.assertIn("no image", da.stale_reason(root / "none", ver, first, root))

    def test_stale_build_is_refused(self):
        import contextlib
        import io
        import unittest.mock as um
        info = {"path": "p", "version": "v", "head": "h", "matches_head": False, "outside_tree": False, "stale": "image v is 9 commits behind"}
        err = io.StringIO()
        with um.patch.object(da, "describe_build_dir", return_value=info), um.patch.object(da, "latest_functions_tsv", return_value=None), \
             um.patch.object(da, "run_host_elf_tools", side_effect=AssertionError("audited")), \
             contextlib.redirect_stderr(err), contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(da.main(["--dry-run"]), 5)
            with self.assertRaises(AssertionError):   # --allow-stale goes on to the image
                da.main(["--dry-run", "--allow-stale"])
        self.assertIn("REFUSED", err.getvalue())
        self.assertIn("9 commits behind", err.getvalue())

    def test_size_report_of_the_same_image_only(self):
        with tempfile.TemporaryDirectory() as td:
            for n, v in (("a", "1.0.0-1-aaaaaaaa"), ("b", "1.0.0-2-bbbbbbbb"), ("c", None)):
                d = Path(td) / "runs/size" / n
                d.mkdir(parents=True)
                (d / "functions.tsv").write_text("")
                if v:
                    (d / "image.txt").write_text(v + "\n")
            self.assertEqual(da.latest_functions_tsv(Path(td), "1.0.0-1-aaaaaaaa").parent.name, "a")
            self.assertIsNone(da.latest_functions_tsv(Path(td), "1.0.0-3-cccccccc"))
            self.assertIsNotNone(da.latest_functions_tsv(Path(td)))

    def test_zw_occupant_placed_by_and_payload(self):
        zw = [{"kind": "P", "heat": 50.0, "bytes": 900, "mangled": "_ZN2k25listedEv"}]
        mangled_elf = {"_ZN2k25listedEv": (0x08010000, 900)}
        syms = [
            {"addr": 0x08010000, "size": 900, "kind": "t", "name": "k2::listed()", "path": "src/a.cpp", "line": 1},
            {"addr": 0x08011000, "size": 900, "kind": "t", "name": "k2::catchall()", "path": "src/b.cpp", "line": 1},
        ]
        occ = {o.name: o for o in da.collect_zw_occupants(zw, mangled_elf, syms)}
        self.assertIn("zw_hot.txt P line", occ["k2::listed()"].placed_by)
        self.assertIn("moves nothing", occ["k2::listed()"].placed_by)
        self.assertIn("K2_HOT catch-all", occ["k2::catchall()"].placed_by)
        pl = da.build_zw_payload(occ["k2::listed()"], da.ROOT, window_start=0x08004434)
        self.assertIn("Placed by: zw_hot.txt P line", pl)
        self.assertIn("0x08004434..0x08040000", pl)
        self.assertNotIn("0x08004404", pl)
        q = da.ZW_EVICT_QUESTIONS["safe_to_drop_k2_hot_or_pin"]["instructions"]
        self.assertIn("moves nothing", q)

    def test_parse_perf_log_failed_lines_and_table(self):
        log = (
            "  pd_sink       33021 cyc (baseline    23357, +9664, +41.4 %, tol 50, deadline) 3/3  SLOWER\n"
            "  systick         100 cyc (baseline      100, +0, +0.0 %, tol 5, other) 1/1\n"
            "PERF FAILED: pd_sink: slower than the baseline: 33021 cyc vs 23357 (+9664, +41.4 %, tolerance 50, deadline)\n"
            "PERF FAILED: ufcs_codec: slower than the baseline: 2000 cyc vs 1000 (+1000, +100.0 %, tolerance 50, other)\n"
            "result_rows: zw 3/3 -> 2/3, a function slipped out of the zero-wait flash window\n"
        )
        cases = {c.check_name: c for c in da.parse_perf_log(log, {}, [])}
        self.assertAlmostEqual(cases["pd_sink"].delta_pct, 41.4)
        self.assertAlmostEqual(cases["ufcs_codec"].delta_pct, 100.0)
        self.assertIn("result_rows", cases)
        self.assertNotIn("systick", cases)

    def test_run_dirs_do_not_overwrite_and_latest_follows(self):
        import datetime as dt
        now = dt.datetime(2026, 12, 16, 10, 0, 0)
        with tempfile.TemporaryDirectory() as td:
            out = Path(td)
            r1 = da.make_run_dir(out, "zw", now)
            (r1 / "report.md").write_text("one")
            da.point_latest(out, r1)
            r2 = da.make_run_dir(out, "zw", now)  # same second and label
            (r2 / "report.md").write_text("two")
            da.point_latest(out, r2)
            r3 = da.make_run_dir(out, "flash+ram", now)
            self.assertEqual(r1.name, "20261216-100000-zw")
            self.assertNotEqual(r1, r2)
            self.assertEqual((r1 / "report.md").read_text(), "one")
            self.assertEqual((out / "latest" / "report.md").read_text(), "two")
            self.assertTrue(r3.is_dir())

    def test_live_run_writes_last_layout_only_with_save_layout(self):
        import unittest.mock as um
        layout = {"room_slack_bytes": 1168}
        def run(extra, out):
            with um.patch.object(da, "run_host_elf_tools", return_value=({}, [], {})), \
                 um.patch.object(da, "collect_stack_info", return_value={"frames": [], "main_chain": [], "isr_chain": []}), \
                 um.patch.object(da, "collect_system_telemetry", return_value={}), \
                 um.patch.object(da, "collect_selftest_layout", return_value=layout), \
                 um.patch.object(da, "format_telemetry_section", return_value=[]), \
                 um.patch.object(da, "format_markdown_report", return_value="md"), \
                 um.patch.object(da, "describe_build_dir", return_value={"path": "p", "version": "v", "head": "h", "matches_head": True, "outside_tree": False}), \
                 um.patch.object(da, "collect_ram_targets", return_value=[]), \
                 um.patch.object(da, "latest_functions_tsv", return_value=None), \
                 um.patch.dict(da.os.environ, {"GEMINI_API_KEY": "x"}):
                return da.main(["--domains", "zw", "--out", str(out)] + extra)
        with tempfile.TemporaryDirectory() as td:
            out = Path(td)
            self.assertEqual(run([], out), 0)
            self.assertFalse((out / "last-layout.json").exists())
            runs = [p for p in out.iterdir() if p.is_dir() and not p.is_symlink()]
            self.assertEqual(len(runs), 1)
            self.assertTrue((runs[0] / "layout.json").is_file())
            self.assertEqual(run(["--save-layout"], out), 0)
            self.assertTrue((out / "last-layout.json").is_file())

    def test_flash_image_end_counts_data_load_image(self):
        secs = {".text": (0x08003800, 798380), ".data": (0x20000000, 968)}
        text_end = 0x08003800 + 798380
        bounds = {"_sidata": text_end, "_sdata": 0x20000000, "_edata": 0x20000000 + 968}
        self.assertEqual(da.flash_image_end(secs, bounds), text_end + 968)
        self.assertEqual(da.flash_image_end({".text": (0x08003800, 100)}, {}), 0x08003800 + 100)
        syms = [{"addr": v, "size": 0, "kind": "D", "name": k, "path": "", "line": 0} for k, v in bounds.items()]
        tel = da.collect_system_telemetry({".text": (0x08003800, 798380)}, syms, {}, {}, [], Path("/nonexistent"))
        self.assertEqual(tel["flash"]["image_used"], 798380 + 968)
        self.assertEqual(tel["flash"]["image_free"], da.FLASH_END - (text_end + 968))

    def test_empty_perf_log_warns_and_exits_nonzero(self):
        import contextlib
        import io
        import unittest.mock as um
        def run(extra, log, out):
            err = io.StringIO()
            with um.patch.object(da, "run_host_elf_tools", return_value=({}, [], {})), \
                 um.patch.object(da, "collect_stack_info", return_value={"frames": [], "main_chain": [], "isr_chain": []}), \
                 um.patch.object(da, "collect_system_telemetry", return_value={}), \
                 um.patch.object(da, "collect_selftest_layout", return_value={}), \
                 um.patch.object(da, "format_telemetry_section", return_value=[]), \
                 um.patch.object(da, "describe_build_dir", return_value={"path": "p", "version": "v", "head": "h", "matches_head": True, "outside_tree": False}), \
                 um.patch.object(da, "collect_ram_targets", return_value=[]), \
                 um.patch.object(da, "latest_functions_tsv", return_value=None), \
                 um.patch.dict(da.os.environ, {"GEMINI_API_KEY": "x"}), \
                 contextlib.redirect_stderr(err), contextlib.redirect_stdout(io.StringIO()):
                rc = da.main(["--perf-log", str(log), "--out", str(out)] + extra)
            return rc, err.getvalue()
        with tempfile.TemporaryDirectory() as td:
            log = Path(td) / "perf.txt"
            log.write_text("PERF CHECK DONE\n")
            rc, err = run([], log, Path(td) / "out")
            self.assertEqual(rc, 4)
            self.assertIn("parsed 0 checks", err)
            md = next((Path(td) / "out").glob("*/report.md")).read_text()
            self.assertIn("parsed 0 checks", md)
            rc, err = run(["--dry-run"], log, Path(td) / "out2")
            self.assertEqual(rc, 0)
            self.assertIn("parsed 0 checks", err)

    # ---- code-vs-placement classifier (synthetic disassembly) ----

    BODY = "_ZN2k28selftest12_GLOBAL__N_19check_fooERNS1_3OutE"

    def _img(self, body_at, helper_at, helper_insn="adds\tr0, #0x1", ver="1.4.2-1-aaaaaaaa", marker=0x08041000):
        """A check body that calls helper and loads a pool word naming a flash table; helper_insn varies the code."""
        dis = (
            f"{body_at:08x} <{self.BODY}>:\n"
            f" {body_at:x}:\tpush\t{{r4, lr}}\n"
            f" {body_at + 2:x}:\tbl\t0x{helper_at:x} <helper>\n"
            f" {body_at + 6:x}:\tldr\tr0, [pc, #0x4]\t@ 0x{body_at + 12:x} <{self.BODY}+0xc>\n"
            f" {body_at + 8:x}:\tpop\t{{r4, pc}}\n"
            f" {body_at + 12:x}: 00 51 00 08  \t.word\t0x08005100\n"
            f"\n{helper_at:08x} <helper>:\n"
            f" {helper_at:x}:\t{helper_insn}\n"
            f" {helper_at + 2:x}:\tbx\tlr\n"
        )
        nm = (
            f"{body_at:08x} 00000010 t {self.BODY}\n"
            f"{helper_at:08x} 00000004 t helper\n"
            "08005100 00000010 r kTable\n"
            f"{marker:08x} 00000000 T __st_pin_start\n"
            f"{marker + 0x1000:08x} 00000000 T __st_pin_end\n"
        )
        return da.build_image(dis, nm, ver)

    def test_classifier_placement_when_body_leaves_window(self):
        base = self._img(0x0803FE00, 0x08005000)
        cur = self._img(0x08041100, 0x08005000, ver="1.4.2-2-bbbbbbbb")
        v = da.classify_check(base, cur, "foo")
        self.assertEqual(v["verdict"], "placement")
        self.assertEqual(v["placement_strength"], "side/pin")
        self.assertEqual(v["code_changes"], [])
        mv = {m["name"]: m for m in v["moved"]}
        self.assertTrue(mv[self.BODY]["is_body"])
        self.assertEqual((mv[self.BODY]["base"]["side"], mv[self.BODY]["cur"]["side"]), ("zw", "wait"))
        self.assertTrue(mv[self.BODY]["cur"]["in_pin"])
        text = "\n".join(da.format_verdict_lines(v))
        self.assertIn("verdict: placement (side/pin)", text)
        self.assertIn("body: zw@0x0803FE00 (16 B, mod32 0) -> wait/pin+0x100@0x08041100 (16 B, mod32 0)", text)

    def test_classifier_code_when_callee_instruction_differs(self):
        base = self._img(0x0803FE00, 0x08005000)
        cur = self._img(0x0803FE00, 0x08005000, helper_insn="adds\tr0, #0x2")
        v = da.classify_check(base, cur, "foo")
        self.assertEqual(v["verdict"], "code")
        self.assertEqual([c["name"] for c in v["code_changes"]], ["helper"])

    def test_classifier_both_and_unchanged(self):
        base = self._img(0x0803FE00, 0x08005000)
        self.assertEqual(da.classify_check(base, self._img(0x0803FE00, 0x08005000), "foo")["verdict"], "unchanged")
        both = da.classify_check(base, self._img(0x08041100, 0x08005000, helper_insn="adds\tr0, #0x2"), "foo")
        self.assertEqual(both["verdict"], "both")
        self.assertEqual(da.classify_check(base, base, "nope")["verdict"], "unknown")

    def test_classifier_ignores_address_shifts_in_normalised_code(self):
        # same code with every address moved by 0x40 (flash table and callee included): not a code change
        base = self._img(0x0803FE00, 0x08005000)
        dis = (
            f"0803fe40 <{self.BODY}>:\n 803fe40:\tpush\t{{r4, lr}}\n 803fe42:\tbl\t0x8005040 <helper>\n"
            f" 803fe46:\tldr\tr0, [pc, #0x4]\t@ 0x803fe4c <{self.BODY}+0xc>\n 803fe48:\tpop\t{{r4, pc}}\n"
            " 803fe4c: 40 51 00 08  \t.word\t0x08005140\n\n08005040 <helper>:\n 8005040:\tadds\tr0, #0x1\n 8005042:\tbx\tlr\n"
        )
        nm = (f"0803fe40 00000010 t {self.BODY}\n08005040 00000004 t helper\n08005140 00000010 r kTable2\n"
              "08041000 00000000 T __st_pin_start\n08042000 00000000 T __st_pin_end\n")
        cur = da.build_image(dis, nm, "1.4.2-2-bbbbbbbb")
        v = da.classify_check(base, cur, "foo")
        self.assertEqual(v["code_changes"], [])
        self.assertEqual(v["verdict"], "unchanged")  # 0x40 is whole flash lines: no placement change either

    def test_inline_evidence_from_size_track_snapshots(self):
        import gzip
        import json as js
        with tempfile.TemporaryDirectory() as td:
            d = Path(td)
            for ver, n in (("1.4.2-1-aaaaaaaa", 3), ("1.4.2-2-bbbbbbbb", 5)):
                with gzip.open(d / f"{ver}_cfg.json.gz", "wt") as f:
                    js.dump({"inline": {"k2::Cb::push()": {"copies": n, "bytes": 10, "hosts": {"k2::host()": n}}}}, f)
            lines = da.inline_evidence("1.4.2-1-aaaaaaaa", "1.4.2-2-bbbbbbbb", ["_Z4hostv"], {"_Z4hostv": "k2::host()"}, d)
            self.assertEqual(lines, ["k2::host(): inlined k2::Cb::push() copies 3 -> 5"])
            self.assertIn("unavailable", da.inline_evidence("1.4.2-1-aaaaaaaa", "1.4.2-9-cccccccc", ["x"], {}, d)[0])

    def test_perf_triage_payload_carries_verdict(self):
        base = self._img(0x0803FE00, 0x08005000)
        cur = self._img(0x08041100, 0x08005000)
        case = da.PerfRegressionCase("foo", 41.0, "ln", "body", False, "ctx", verdict=da.classify_check(base, cur, "foo"))
        pl = da.build_perf_triage_payload(case)
        self.assertIn("DETERMINISTIC VERDICT", pl)
        self.assertIn("verdict: placement", pl)
        sec = "\n".join(da.format_verdict_section([{"delta_pct": 41.0, **case.verdict}]))
        self.assertIn("**foo** (+41.0 %): verdict: placement", sec)

    def _tbl_img(self, tbl_at, ro_at, extra_before=False):
        """Check body in the window; its tables sit in the pinned block (__st_pin_start 0x08041000) at the given addresses."""
        body = 0x0803FE00
        dis = (
            f"{body:08x} <{self.BODY}>:\n"
            f" {body:x}:\tpush\t{{r4, lr}}\n"
            f" {body + 2:x}:\tldr\tr0, [pc, #0x4]\t@ 0x{body + 8:x} <{self.BODY}+0x8>\n"
            f" {body + 4:x}:\tldr\tr1, [pc, #0x4]\t@ 0x{body + 12:x} <{self.BODY}+0xc>\n"
            f" {body + 6:x}:\tpop\t{{r4, pc}}\n"
            f" {body + 8:x}: 00 00 00 00  \t.word\t0x{tbl_at:08x}\n"
            f" {body + 12:x}: 00 00 00 00  \t.word\t0x{ro_at:08x}\n"
            f"\n{tbl_at:08x} <_ZZ5checkE4kTbl>:\n {tbl_at:x}:\tmovs\tr0, r1\n"
        )
        nm = (f"{body:08x} 00000010 t {self.BODY}\n{tbl_at:08x} 00000002 t _ZZ5checkE4kTbl\n{ro_at:08x} 00000040 r kRo\n"
              "08041000 00000000 T __st_pin_start\n08044000 00000000 T __st_pin_end\n")
        return da.build_image(dis, nm, "1.4.2-1-aaaaaaaa")

    def test_classifier_data_placement_in_pinned_block(self):
        base = self._tbl_img(0x08042100, 0x08042200)
        cur = self._tbl_img(0x080420E0, 0x080421E0)   # the pinned block holds 0x20 less before them: same code
        v = da.classify_check(base, cur, "foo")
        self.assertEqual(v["code_changes"], [])
        self.assertEqual(v["verdict"], "placement")
        self.assertEqual(v["placement_strength"], "data")
        self.assertEqual(sorted(m["name"] for m in v["moved"]), ["_ZZ5checkE4kTbl", "kRo"])
        self.assertTrue(all(m["kinds"] == ["pinoff"] and m["data"] for m in v["moved"]))
        text = "\n".join(da.format_verdict_lines(v))
        self.assertIn("verdict: placement (data)", text)
        self.assertIn("pinned block: 2 objects (0 code, 2 data) shifted by -0x20", text)
        self.assertIn("wait/pin+0x1100@0x08042100 (2 B, mod32 0) -> wait/pin+0x10e0@0x080420E0", text)
        self.assertEqual(da.classify_check(base, self._tbl_img(0x08042100, 0x08042200), "foo")["verdict"], "unchanged")


if __name__ == "__main__":
    unittest.main()
