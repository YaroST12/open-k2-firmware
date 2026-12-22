# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""The firmware's packed name lists as plain C++, for the tools and tests that read name tables out of the sources.

strpack::names<"?", strpack::Of<E::A, "a">, ...>(v) becomes the switch it stands for, and
constexpr auto kX = strpack::texts<"a", "b">; the array of literals.
"""
import re

_STR = r'"(?:[^"\\]|\\.)*"'
_GAP = r'(?:\s|//[^\n]*\n)*'
_OF = re.compile(r'strpack::Of<([^,"]+),\s*(' + _STR + r')>')
_NAMES = re.compile(r'return strpack::names<\s*(' + _STR + r')((?:,' + _GAP + _OF.pattern.replace("(", "(?:", 2) + _GAP + r')+)>\(([^;]*)\);')
_TEXTS = re.compile(r'constexpr auto (\w+) = strpack::texts<((?:' + _GAP + _STR + r',?' + _GAP + r')+)>;')


def expand(text: str) -> str:
    def switch(m):
        cases = "\n".join(f"    case {v.strip()}: return {s};" for v, s in _OF.findall(m[2]))
        return f"switch ({m[3]}) {{\n{cases}\n    }}\n    return {m[1]};"

    return _TEXTS.sub(lambda m: f"constexpr const char* {m[1]}[] = {{{m[2]}}};", _NAMES.sub(switch, text))


def read(path) -> str:
    return expand(path.read_text())
