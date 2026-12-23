# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""The host render drivers write their panels under $K2_DUMP. A path buffer shorter than PATH_MAX cuts the file name under
a long directory, without a word, and one frame then overwrites the next."""
import pathlib
import re
import unittest

TESTS = pathlib.Path(__file__).resolve().parent
PRINT = re.compile(r'snprintf\(\s*(\w+)\s*,\s*sizeof\s*\(?\s*\1\s*\)?\s*,\s*"%s/')


def short_buffers():
    found, bad = 0, []
    for path in sorted([*TESTS.glob("*.cpp"), *TESTS.glob("*.h")]):
        lines = path.read_text().split("\n")
        for i, line in enumerate(lines):
            for m in PRINT.finditer(line):
                found += 1
                decl = re.compile(r"\bchar\b[^;=]*?\b" + m[1] + r"\s*\[([^\]]*)\]")
                size = next((d[1] for d in map(decl.search, lines[max(0, i - 60):i + 1][::-1]) if d), None)
                if size not in ("4096", "PATH_MAX"):
                    bad.append(f"{path.name}:{i + 1}: {m[1]}[{size}]")
    return found, bad


class DumpPaths(unittest.TestCase):
    def test_no_path_buffer_is_shorter_than_path_max(self):
        found, bad = short_buffers()
        self.assertGreater(found, 40)   # the scan still sees the drivers
        self.assertEqual(bad, [])


if __name__ == "__main__":
    unittest.main()
