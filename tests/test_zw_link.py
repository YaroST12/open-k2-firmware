# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""tools/zw_link.py: the link / place / relink loop, with a fake linker whose placement can stop linking."""
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import zw_link as zl  # noqa: E402


class Rig:
    """A fake build dir. The "linker" fails on a placement in `bad`; the "placer" maps the placement the last link had to the
    next one (`step`), as zw_place.py reads its output from the last link."""

    def __init__(self, d, start, step, bad):
        self.pins, self.fill = str(Path(d) / "zw_pins.ld"), str(Path(d) / "zw_fill.ld")
        if start is not None:
            for p in (self.pins, self.fill):
                Path(p).write_text(start)
        self.step, self.bad = step, bad
        self.links, self.log, self.linked = [], [], None

    def link(self):
        cur = Path(self.pins).read_text()
        self.links.append(cur)
        ok = cur not in self.bad
        self.linked = cur if ok else None
        return ok

    def place(self):
        nxt = self.step[self.linked]
        Path(self.pins + ".new").write_text(nxt)
        Path(self.fill + ".new").write_text(nxt)
        return True

    def run(self):
        return zl.converge(self.link, self.place, self.pins, self.fill, self.log.append)


# The placement a clean link reads settles in two relinks (fresh build: "" -> A1 -> A2, stable).
FRESH = {"": "A1", "A1": "A2", "A2": "A2"}


class ConvergeTest(unittest.TestCase):
    def rig(self, start, step, bad=()):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        return Rig(self.tmp.name, start, step, set(bad))

    def test_fresh_build_settles(self):
        r = self.rig(None, FRESH)
        self.assertTrue(r.run())
        self.assertEqual(r.links, ["", "A1", "A2"])
        self.assertFalse(Path(r.pins + ".new").exists())

    def test_the_last_relink_is_checked_too(self):
        # A name GCC numbers per link (.rodata.CSWTCH.9) that changed in the last allowed link: the pins must follow it.
        r = self.rig("OLD", {"OLD": "A1", "A1": "A2", "A2": "A3", "A3": "A3"})
        self.assertTrue(r.run())
        self.assertEqual(r.links, ["OLD", "A1", "A2", "A3"])
        self.assertEqual(r.linked, Path(r.fill).read_text())

    def test_a_placement_that_never_settles_says_so(self):
        r = self.rig("A", {"A": "B", "B": "A"})
        self.assertTrue(r.run())
        self.assertEqual(r.links, ["A", "B", "A", "B"])
        self.assertTrue(any("not stable" in m for m in r.log))
        self.assertFalse(Path(r.fill + ".new").exists())
        self.assertEqual(Path(r.fill).read_text(), "B")   # the fragments are those of the image

    def test_stable_placement_links_once(self):
        r = self.rig("A2", FRESH)
        self.assertTrue(r.run())
        self.assertEqual(r.links, ["A2"])

    def test_stale_placement_that_no_longer_links(self):
        r = self.rig("OLD", FRESH, bad={"OLD"})
        self.assertTrue(r.run())
        self.assertEqual(r.links, ["OLD", "", "A1", "A2"])

    def test_stale_placement_that_links_but_leads_to_one_that_does_not(self):
        # The 2026-12-13 gate failure: the stale placement linked, the placement read from that link overflowed the window
        # (the K2_SELFTEST=1 assert), and the loop gave up; now it starts again from a link without a placement.
        step = dict(FRESH, OLD="OVER")
        r = self.rig("OLD", step, bad={"OVER"})
        self.assertTrue(r.run())
        self.assertEqual(r.links, ["OLD", "OVER", "", "A1", "A2"])
        self.assertEqual(Path(r.pins).read_text(), "A2")
        self.assertTrue(any("does not link" in m for m in r.log))

    def test_placement_from_a_clean_link_that_does_not_link_fails(self):
        r = self.rig(None, {"": "OVER"}, bad={"OVER"})
        self.assertFalse(r.run())
        self.assertEqual(r.links, ["", "OVER"])

    def test_after_recovery_a_second_overflow_fails(self):
        r = self.rig("OLD", {"OLD": "OVER", "": "OVER"}, bad={"OVER"})
        self.assertFalse(r.run())
        self.assertEqual(r.links, ["OLD", "OVER", "", "OVER"])

    def test_a_settling_placement_that_does_not_link_fails_after_one_recovery(self):
        r = self.rig(None, FRESH, bad={"A2"})
        self.assertFalse(r.run())
        self.assertEqual(r.links, ["", "A1", "A2", "", "A1", "A2"])

    def test_link_without_placement_failing_is_an_error(self):
        r = self.rig("OLD", FRESH, bad={"OLD", ""})
        self.assertFalse(r.run())

    def test_main_runs_shell_commands(self):
        with tempfile.TemporaryDirectory() as d:
            pins, fill = Path(d) / "p.ld", Path(d) / "f.ld"
            pins.write_text("x")
            fill.write_text("x")
            rc = zl.main(["--target", "t.elf", "--pins", str(pins), "--fill", str(fill), "--link", "true",
                          "--place", f"cp {pins} {pins}.new && cp {fill} {fill}.new"])
            self.assertEqual(rc, 0)
            self.assertEqual(zl.main(["--target", "t.elf", "--pins", str(pins), "--fill", str(fill), "--link", "false",
                                      "--place", "true"]), 1)


if __name__ == "__main__":
    unittest.main()
