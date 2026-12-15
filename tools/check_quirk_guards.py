#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Quirk guard check (make gate step "quirk guards").

docs/features/CHARGER_QUIRKS.md has two tables whose rows must each name what guards them: the pattern table (header
"| Pattern |") and the conflict table (header "| Constraint |"). Each has a Guard column. A Guard cell holds host-test
citations, a rerun setup, or a reason there is no test:

    `tests/test_x.cpp: test_a, test_b`; `tests/test_y.py: test_c`; rerun: <charger, port, flow>
    none: <reason>

Fails when:
1. a table is missing, has no rows, or has no Guard column;
2. a row has no Guard cell, an empty one, or one with neither a citation nor "none: <reason>";
3. a citation names a file that is not a test of the default host pass (make test), or a malformed citation;
4. a cited test function is not defined in the cited file;
5. a cited test exists but the test binary never runs it: C/C++ not reachable from main() (calls followed through the
   file's own functions, comments and strings ignored), or its definition or a call on the way sits under an #if;
   Python not a method of a unittest.TestCase class (make test runs unittest discover).
Exit 1 with one line per problem; prints the counts on success."""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DOC = "docs/features/CHARGER_QUIRKS.md"
TABLES = (("pattern table", "Pattern"), ("conflict table", "Constraint"))
CITE = re.compile(r"^(tests/[A-Za-z0-9_./-]+): ([A-Za-z_]\w*(?:, [A-Za-z_]\w*)*)$")
NONE = re.compile(r"^none: \S.{2,}")


def read(path):
    with open(path, encoding="utf-8") as f:
        return f.read()


def split_row(line):
    """The cells of a Markdown table row; a | inside a code span or escaped as \\| does not split."""
    cells, cur, code, i = [], "", False, 0
    s = line.strip()
    if s.startswith("|"):
        s = s[1:]
    while i < len(s):
        ch = s[i]
        if ch == "\\" and i + 1 < len(s) and s[i + 1] == "|":
            cur += "|"
            i += 2
            continue
        if ch == "`":
            code = not code
        if ch == "|" and not code:
            cells.append(cur.strip())
            cur = ""
        else:
            cur += ch
        i += 1
    if cur.strip():
        cells.append(cur.strip())
    return cells


def tables(text):
    """{first header word: (header cells, [(line number, cells)])} for every table in the doc."""
    out, lines, i = {}, text.split("\n"), 0
    while i < len(lines):
        if lines[i].startswith("|") and i + 1 < len(lines) and re.match(r"^\|[\s|:-]+\|\s*$", lines[i + 1]):
            head = split_row(lines[i])
            rows, j = [], i + 2
            while j < len(lines) and lines[j].startswith("|"):
                rows.append((j + 1, split_row(lines[j])))
                j += 1
            out.setdefault(head[0], (head, rows))
            i = j
        else:
            i += 1
    return out


def strip_code(src):
    """C/C++ source with comments and string/char literals blanked; line breaks kept, so line numbers hold."""
    out, i, n = [], 0, len(src)
    while i < n:
        c, d = src[i], src[i + 1] if i + 1 < n else ""
        if c == "/" and d == "/":
            while i < n and src[i] != "\n":
                i += 1
        elif c == "/" and d == "*":
            j = src.find("*/", i + 2)
            j = n if j < 0 else j + 2
            out.append(re.sub(r"[^\n]", " ", src[i:j]))
            i = j
        elif c == '"' or (c == "'" and not (i and (src[i - 1].isalnum() or src[i - 1] == "_"))):
            j = i + 1
            while j < n and src[j] != c and src[j] != "\n":
                j += 2 if src[j] == "\\" else 1
            out.append(c + " " * (min(j, n) - i - 1) + (c if j < n else ""))
            i = j + 1
        else:
            out.append(c)
            i += 1
    return "".join(out)


DEF = re.compile(r"^(?!(?:return|else|if|for|while|switch|case|do|using|namespace|struct|class|enum|typedef|template)\b)"
                 r"[A-Za-z_][\w:<>,&*\[\] ]*?[\s&*](\w+)\s*\(", re.M)


def functions(code):
    """{name: (first line, body text, [lines under an #if])} of every function defined at column 0, body to the matching brace."""
    lines = code.split("\n")
    guarded = set()        # line numbers inside an #if / #ifdef / #ifndef region
    depth = 0
    for k, l in enumerate(lines, 1):
        t = l.strip()
        if re.match(r"#\s*if(n?def)?\b", t):
            depth += 1
        elif re.match(r"#\s*endif\b", t):
            depth = max(0, depth - 1)
        elif depth:
            guarded.add(k)
    offs = [0]
    for l in lines:
        offs.append(offs[-1] + len(l) + 1)
    line_of = lambda pos: next(k for k in range(len(offs)) if offs[k] > pos)
    out = {}
    for m in DEF.finditer(code):
        open_at = code.find("{", m.end())
        semi = code.find(";", m.end())
        if open_at < 0 or (0 <= semi < open_at):
            continue           # a declaration, not a definition
        deep, k = 0, open_at
        while k < len(code):
            if code[k] == "{":
                deep += 1
            elif code[k] == "}":
                deep -= 1
                if deep == 0:
                    break
            k += 1
        first = line_of(m.start())
        out.setdefault(m.group(1), (first, code[open_at:k + 1], line_of(open_at)))
    return out, guarded


def reachable(funcs, guarded):
    """Names main() reaches through the file's own functions, with the calls under an #if left out."""
    seen, todo = set(), ["main"]
    while todo:
        f = todo.pop()
        if f in seen or f not in funcs:
            continue
        seen.add(f)
        _, body, body_line = funcs[f]
        for ln, text in enumerate(body.split("\n"), body_line):
            if ln in guarded:
                continue
            for c in re.findall(r"\b(\w+)\s*\(", text):
                if c in funcs and c not in seen:
                    todo.append(c)
    return seen


def default_tests(root, makefile):
    """The test sources of the default make test pass: tests/test_*.c and tests/test_*.cpp minus the Makefile's filter-outs."""
    out = set()
    for f in os.listdir(os.path.join(root, "tests")):
        if re.fullmatch(r"test_\w+\.(c|cpp|py)", f):
            out.add("tests/" + f)
    for m in re.finditer(r"^TEST_(?:CXX_)?SRCS\s*:=\s*\$\(filter-out ([^,]+),", makefile, re.M):
        out -= set(m.group(1).split())
    return out


class Checker:
    def __init__(self, root=ROOT):
        self.root = root
        self.cache = {}
        mk = os.path.join(root, "Makefile")
        self.default = default_tests(root, read(mk)) if os.path.exists(mk) else set()

    def cpp(self, path):
        if path not in self.cache:
            code = strip_code(read(os.path.join(self.root, path)))
            funcs, guarded = functions(code)
            self.cache[path] = (funcs, guarded, reachable(funcs, guarded))
        return self.cache[path]

    def py(self, path):
        if path not in self.cache:
            src = read(os.path.join(self.root, path))
            methods, cls_ok = set(), False
            for l in src.split("\n"):
                m = re.match(r"class \w+\(([^)]*)\)", l)
                if m:
                    cls_ok = "TestCase" in m.group(1)
                elif re.match(r"\S", l):
                    cls_ok = False
                d = re.match(r"    def (test_\w+)\(self", l)
                if d and cls_ok:
                    methods.add(d.group(1))
            defs = set(re.findall(r"^\s*def (\w+)\(", src, re.M))
            self.cache[path] = (defs, methods)
        return self.cache[path]

    def cite(self, where, path, name):
        if path not in self.default:
            why = "no such file" if not os.path.exists(os.path.join(self.root, path)) else "not a test of the default make test pass"
            return f"{where}: {path}: {why}"
        if path.endswith(".py"):
            defs, methods = self.py(path)
            if name not in defs:
                return f"{where}: {path} defines no {name}"
            if name not in methods:
                return f"{where}: {path}: {name} is not a test_ method of a unittest.TestCase class: make test never runs it"
            return None
        funcs, guarded, live = self.cpp(path)
        if name == "main":
            return f"{where}: {path}: cite the test function, not main()"
        if name not in funcs:
            return f"{where}: {path} defines no function {name}"
        if funcs[name][0] in guarded:
            return f"{where}: {path}: {name} is defined under an #if: not in the default test pass"
        if name not in live:
            return f"{where}: {path}: {name} exists but main() never calls it: the test binary does not run it"
        return None

    def cell(self, where, text):
        """Problems with one Guard cell, and the number of tests it cites."""
        if not text.strip():
            return [f"{where}: empty Guard cell"], 0
        errs, n = [], 0
        for span in re.findall(r"`([^`]*)`", text):
            if not span.startswith("tests/"):
                continue
            m = CITE.match(span)
            if not m:
                errs.append(f"{where}: malformed citation `{span}` (want `tests/<file>: name, name`)")
                continue
            if not re.search(r"\.(c|cpp|py)$", m.group(1)):
                errs.append(f"{where}: {m.group(1)}: only C, C++ and Python tests can be cited")
                continue
            for name in m.group(2).split(", "):
                n += 1
                e = self.cite(where, m.group(1), name)
                if e:
                    errs.append(e)
        if not n and not errs and not NONE.match(text.strip()):
            errs.append(f"{where}: Guard cell cites no test and does not start with \"none: <reason>\"")
        return errs, n

    def run(self, text):
        errs, counts = [], {}
        found = tables(text)
        for label, word in TABLES:
            if word not in found:
                errs.append(f"{DOC}: no {label} (a table whose header starts with \"| {word} |\")")
                continue
            head, rows = found[word]
            col = next((k for k, h in enumerate(head) if h.startswith("Guard")), None)
            if col is None:
                errs.append(f"{DOC}: the {label} has no Guard column")
                continue
            if not rows:
                errs.append(f"{DOC}: the {label} has no rows")
                continue
            cited = none = 0
            for ln, cells in rows:
                key = (re.match(r"`([^`]*)`", cells[0]) or re.match(r"(.{0,50})", cells[0])).group(1) if cells else "?"
                where = f"{DOC}:{ln} {label} row {key!r}"
                if len(cells) <= col:
                    errs.append(f"{where}: no Guard cell")
                    continue
                e, n = self.cell(where, cells[col])
                errs += e
                cited += n > 0
                none += n == 0
            counts[label] = (len(rows), cited, none)
        return errs, counts


def main(argv=None):
    path = os.path.join(ROOT, DOC)
    errs, counts = Checker(ROOT).run(read(path))
    if errs:
        print("\n".join(errs), file=sys.stderr)
        return 1
    print("; ".join(f"{label}: {r} rows, {c} with tests, {n} none" for label, (r, c, n) in counts.items()))
    return 0


if __name__ == "__main__":
    sys.exit(main())
