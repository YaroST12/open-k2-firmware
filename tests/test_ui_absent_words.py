# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""One absent-value vocabulary on the value rows (k2-micro-gui: short dim lower-case words, never "Unknown" or "?")."""
import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parent.parent
SITES = {
    "src/ui/ui_connection_page.cpp": [r'K2_P\("Unknown"\)', r'K2_P\("No PD yet"\)', r': "\?"\)'],
    "src/ui/ui_emarker.cpp": [r'K2_P\("Unknown"\)'],
    "src/ui/ui_lines.cpp": [r's\.put\("\?"\)'],
    "src/pd/usb_link.cpp": [r'K2_P\("Unknown"\)'],
    "include/k2/ui/readout_fmt.hpp": [r'string_view\("\?"\)'],
}


class AbsentWords(unittest.TestCase):
    def test_no_mixed_vocabulary_on_value_rows(self):
        for path, pats in SITES.items():
            text = (ROOT / path).read_text()
            for p in pats:
                self.assertIsNone(re.search(p, text), f"{path}: {p}")


if __name__ == "__main__":
    unittest.main()
