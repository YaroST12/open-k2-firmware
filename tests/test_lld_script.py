# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""tools/lld_script.py (the CLANG=1 link script): it must accept the tree's link.ld and fail on one it cannot rewrite, so a
link.ld edit breaks here (make test) even where the builder image has no lld."""
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TOOL = ROOT / "tools" / "lld_script.py"


def rewrite(text):
    with tempfile.TemporaryDirectory() as d:
        src, dst = Path(d) / "in.ld", Path(d) / "out.ld"
        src.write_text(text)
        r = subprocess.run([sys.executable, str(TOOL), str(src), str(dst)], capture_output=True, text=True)
        return r, (dst.read_text() if dst.exists() else "")


class LldScript(unittest.TestCase):
    def setUp(self):
        self.ld = (ROOT / "link.ld").read_text()

    def test_tree_link_ld(self):
        r, out = rewrite(self.ld)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("RAM_OVL (w)", out)
        self.assertIn("OVERLAY _sbss :", out)
        self.assertNotIn("NOCROSSREFS", out)
        overlay = out.split("OVERLAY _sbss :", 1)[1].split(".bss ALIGN(", 1)[0]
        self.assertNotIn("ALIGN(8)", overlay)
        self.assertNotIn("> RAM", overlay)
        self.assertRegex(out, r"\.bss ALIGN\(_sbss \+ MAX\(SIZEOF\(\.mode_\w+\).*\), 8\) : AT\(LOADADDR\(\.mode_\w+\) \+ SIZEOF")
        # outside the RAM_OVL line, the overlay and the .bss line the script is unchanged
        plain = "\n".join(l for l in out.splitlines() if not l.lstrip().startswith("RAM_OVL")) + "\n"
        self.assertEqual(plain.split("  OVERLAY _sbss :")[0], self.ld.split("  OVERLAY : NOCROSSREFS")[0])
        self.assertEqual(plain.split(" : AT(LOADADDR(", 1)[1].split("\n", 1)[1], self.ld.split("  .bss :\n", 1)[1])

    def test_fails_without_the_overlay(self):
        r, _ = rewrite(self.ld.replace("OVERLAY : NOCROSSREFS", "OVERLAY :"))
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("OVERLAY", r.stderr)

    def test_fails_on_another_assignment_in_the_overlay(self):
        r, _ = rewrite(self.ld.replace("*(.bss.mode_sniff)", "*(.bss.mode_sniff)\n      . = . + 4;", 1))
        self.assertNotEqual(r.returncode, 0)

    def test_fails_without_a_bss_section(self):
        r, _ = rewrite(self.ld.replace("  .bss :", "  .bss_x :"))
        self.assertNotEqual(r.returncode, 0)
        self.assertIn(".bss", r.stderr)


if __name__ == "__main__":
    unittest.main()
