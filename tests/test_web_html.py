# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Dashboard markup rules from the UI consistency audit (tools/web/k2.html)."""
import pathlib
import re
import unittest

ROOT = pathlib.Path(__file__).resolve().parent.parent
HTML = (ROOT / "tools" / "web" / "k2.html").read_text()


class DashboardMarkup(unittest.TestCase):
    def test_webusb_button_is_hidden_while_connected(self):
        # the other transport is offered only while offline
        self.assertRegex(HTML, r"\.k-shell:not\(\.k-offline\) \.k-mast \.k-conn:has\(#connect-usb\) \{ display: none; \}")

    def test_charger_test_units_are_kit_squares(self):
        # the Test units boxes use the kit's square marker (.k-chk with a hidden input and an <i> square), not a native checkbox
        m = re.search(r'P\.TEST_DEFAULT_UNITS\.forEach\(function \(u\) \{(.*?)\n  \}\);', HTML, re.S)
        self.assertIsNotNone(m)
        self.assertIn('className = "k-chk"', m.group(1))
        self.assertIn('el("i")', m.group(1))

    def test_ports_are_named_top_and_bottom(self):
        self.assertNotIn("top plug", HTML.lower())


if __name__ == "__main__":
    unittest.main()
