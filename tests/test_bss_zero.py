#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""K2_BSS_INIT(v) is nothing on ARM (include/k2/core/bss_zero.hpp): the member starts at 0 whatever v says, and host
tests cannot see it. So v must be 0, or the member must be listed below with the code that writes it before its first
read. Also: the memset in StackArena::push lives only with -flifetime-dse=1."""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
USE = re.compile(r"(\w+)(?:\[[^\]]*\])*\s+K2_BSS_INIT\(((?:[^()]|\([^()]*\))*)\)")
ZERO = re.compile(r"(0[uUlL]*|0\.0?f?|false|nullptr|\{\})$")
ENUM = re.compile(r"\benum\s+(?:class\s+|struct\s+)?(\w+)?\s*(?::\s*[\w:]+\s*)?\{([^}]*)\}")

# Members left unconstructed on ARM: K2_BSS_OBJ(Type, name) and "union { Type name; };".
OBJ = re.compile(r"\bK2_BSS_OBJ\(([^;]+?),\s*(\w+)(?:\[[^\]]*\])?\)\s*;")
UNION = re.compile(r"\bunion\s*\{\s*(?:mutable\s+)?([\w:<>, +]+?)\s+(\w+)\s*;\s*\}\s*;")
UNREAD = {
    "card_": "ui_charger_test.cpp: save_card assigns Card{} first",
    "steps_": "charger_test.cpp: read below count_ only",
    "idx_": "report_card_store.hpp: read below the entry count only",
    "list_": "ui_twin.hpp: TwinPage::Entry is private; its members are zeros and a twin::Outcome (checked)",
    "slot_": "list_view.hpp: ListView::Slot is private; no default but its RowMemo (checked), init() marks every slot unpainted",
}

# member: the code that writes it before its first read.
WRITTEN_FIRST = {
    "pd_retry_": "charger_test.cpp: reset_run_state, begin_unit, build",
    "cut_index_": "charger_test.cpp: reset_run_state, begin_unit, build",
    "cut_retry_idx_": "charger_test.cpp: reset_run_state",
    "race_idx_": "charger_test.cpp: written with race_seen_, read under it",
    "cut_last_mv_": "charger_test.cpp: reset_run_state",
    "cut_v_": "charger_test.cpp: written with the verdict that waits for the cut",
    "pd_skips_recorded_": "charger_test.cpp: preview, build, restore",
    "ring_view_": "ui.cpp: the boot's ring_show",
    "hold_px_": "ui.cpp: draw_hold_card",
    "hold_left_": "ui.cpp: draw_hold_card",
    "home_boxes": "main.cpp: restore_home_boxes at boot",
    "orient_": "ui.cpp: Ui::init",
    "foot_tone_": "ui_pdspec_page.cpp, ui_twin.cpp: the start of compose_footer",
    "note_tone_": "ui_battery.cpp: written with the note",
}


def sources():
    return [p for d in ("include/k2", "src") for p in sorted((ROOT / d).rglob("*")) if p.suffix in (".hpp", ".cpp", ".h")]


def enum_values(texts):
    """{enumerator: set of values it has in any enum of the tree}"""
    out = {}
    for text in texts:
        for m in ENUM.finditer(re.sub(r"//[^\n]*|/\*.*?\*/", "", text, flags=re.S)):
            value = -1
            for item in m.group(2).split(","):
                name, _, given = (s.strip() for s in item.partition("="))
                if not re.fullmatch(r"\w+", name):
                    continue
                value = int(given, 0) if re.fullmatch(r"-?(0x[0-9a-fA-F]+|\d+)", given) else (value + 1 if not given else 1 << 40)
                out.setdefault((m.group(1) or "", name), set()).add(value)
    return out


class BssZero(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.texts = {p: p.read_text(errors="replace") for p in sources() if p.name != "bss_zero.hpp"}
        cls.enums = enum_values(cls.texts.values())
        cls.named = {}
        cls.spaces = {p: set(re.findall(r"namespace (?:k2::)?(\w+)", t)) for p, t in cls.texts.items()}

    def is_zero(self, value, enums, at):
        """v is 0: a zero literal, or an enumerator that is 0: in the nearest enum of that name above the use, else in the named
        namespace's files, else in every enum of that name in the tree."""
        value = value.strip()
        if ZERO.match(value):
            return True
        parts = value.split("::")
        key = (parts[-2], parts[-1]) if len(parts) > 1 else ("", value)
        above = [text for end, name, text in enums if end <= at and name == key[0]] if key[0] else []
        if above and key in (near := enum_values(above[-1:])):
            return near[key] == {0}
        if len(parts) > 2:
            if parts[-3] not in self.named:
                self.named[parts[-3]] = enum_values(self.texts[p] for p, names in self.spaces.items() if parts[-3] in names)
            if named := self.named[parts[-3]].get(key):
                return named == {0}
        return self.enums.get(key) == {0}

    def test_every_elided_default_is_zero_or_written_first(self):
        bad, uses, seen = [], 0, set()
        for path, text in self.texts.items():
            if "K2_BSS_INIT(" not in text:
                continue
            code = re.sub(r"//[^\n]*", "", text)
            enums = [(m.end(), m.group(1) or "", m.group(0)) for m in ENUM.finditer(code)]
            for m in USE.finditer(code):
                uses += 1
                if self.is_zero(m.group(2), enums, m.start()):
                    continue
                seen.add(m.group(1))
                if m.group(1) not in WRITTEN_FIRST:
                    bad.append(f"{path.relative_to(ROOT)}: {m.group(1)} K2_BSS_INIT({m.group(2)})")
        self.assertGreater(uses, 500)
        self.assertEqual(bad, [], "0 on the device, not the written value: use a plain '= v'")
        self.assertEqual(set(WRITTEN_FIRST) - seen, set(), "stale entries of WRITTEN_FIRST")

    def test_every_unconstructed_type_has_its_zero_default_checked(self):
        checked = {t.split("::")[-1] for t in re.findall(r"\bZERO\(([\w:<>]+)\);", (ROOT / "tests/test_bss_obj_zero.cpp").read_text())}
        used = {}
        for path, text in self.texts.items():
            code = re.sub(r"//[^\n]*", "", text)
            for m in list(OBJ.finditer(code)) + list(UNION.finditer(code)):
                alias = re.search(rf"\busing\s+{re.escape(m.group(1))}\s*=\s*std::array<\s*([\w:]+)\s*,", code)
                used.setdefault((alias or m).group(1).split("::")[-1], []).append((path.relative_to(ROOT), m.group(2)))
        self.assertGreater(len(used), 15)
        missing = [f"{p}: {name} ({t})" for t, uses in used.items() if t not in checked for p, name in uses if name not in UNREAD]
        self.assertEqual(missing, [], "add ZERO(type) to tests/test_bss_obj_zero.cpp")

    def test_every_type_cleared_by_its_constructor_is_checked(self):
        checked = {t.split("::")[-1] for t in re.findall(r"\bCLEARED\(([\w:]+)\);", (ROOT / "tests/test_bss_obj_zero.cpp").read_text())}
        used = {}
        for path, text in self.texts.items():
            for m in re.finditer(r"(\w+)\(\)[^;{}]*\{\s*zero_all\(this\)", text):
                used[m.group(1)] = str(path.relative_to(ROOT))
        self.assertEqual(sum(t.count("zero_all(this)") for t in self.texts.values()), len(used))
        self.assertGreater(len(used), 4)
        self.assertEqual({k: v for k, v in used.items() if k not in checked}, {}, "add CLEARED(type) to tests/test_bss_obj_zero.cpp")

    def test_the_arena_memset_keeps_its_flag(self):
        push = (ROOT / "include/k2/ui/page_arena.hpp").read_text()
        self.assertIn("memset", push)
        mk = (ROOT / "Makefile").read_text()
        for var in ("CFLAGS", "LDFLAGS"):
            self.assertRegex(mk, rf"(?m)^{var}\s*\+?=(?:[^\n]*\\\n)*[^\n]*-flifetime-dse=1", var)


if __name__ == "__main__":
    unittest.main()
