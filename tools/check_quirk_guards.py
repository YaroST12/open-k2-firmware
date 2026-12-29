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
5. a cited test exists but the test binary never runs it: C/C++ not reachable from main() (uses followed through the
   file's own functions, comments and strings ignored, #if branches judged with the host build's -D macros from the
   Makefile: a branch the default pass drops does not count); Python not a method of a unittest.TestCase class;
6. any test_* function of a C/C++ test in the default pass, cited or not, that its main() never reaches, unless
   tools/check_quirk_guards_allow.txt lists it with the flags of the pass that runs it (checked under those flags).
Exit 1 with one line per problem; prints the counts on success."""
import bisect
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
ALLOW = "tools/check_quirk_guards_allow.txt"


def host_macros(makefile, extra=None):
    """The -D macros of the host test build (HOST_CXXFLAGS), each $(VAR) resolved through the Makefile's "VAR ?= value"
    defaults; extra overrides by macro name (the flag passes, e.g. {"K2_OPPO_PROBE": "1"}). Value: an int, or None when not
    a number."""
    defaults = {}
    for m in re.finditer(r"^(\w+)\s*\?=\s*(.*?)\s*$", makefile, re.M):
        defaults.setdefault(m.group(1), m.group(2))

    def resolve(v, depth=0):
        m = re.fullmatch(r"\$\((\w+)\)", v)
        return resolve(defaults.get(m.group(1), ""), depth + 1) if m and depth < 8 else v

    flags = re.search(r"^HOST_CXXFLAGS\s*=\s*(.*)$", makefile, re.M)
    raw = {n: resolve(v) if v else "1" for n, v in re.findall(r"-D(\w+)(?:=(\S+))?", flags.group(1) if flags else "")}
    raw.update(extra or {})
    return {n: int(v) if re.fullmatch(r"-?\d+", v) else None for n, v in raw.items()}


def _and(a, b):
    return False if a is False or b is False else (True if a and b else None)


def _not(a):
    return None if a is None else not a


def _or(a, b):
    return True if a is True or b is True else (False if a is False and b is False else None)


def condition(expr, macros):
    """An #if expression under the host macros: True, False, or None when it names a macro the host flags do not set
    (a header may define it: the branch is kept, never judged dropped)."""
    unknown = []

    def defined(m):
        if m.group(1) in macros:
            return "1"
        unknown.append(m.group(1))
        return "0"

    e = re.sub(r"\bdefined\s*\(?\s*(\w+)\s*\)?", defined, expr)

    def ident(m):
        v = macros.get(m.group(0))
        if v is None:
            unknown.append(m.group(0))
            return "0"
        return str(v)

    e = re.sub(r"\b[A-Za-z_]\w*\b", ident, e)
    if unknown:
        return None
    e = e.replace("&&", " and ").replace("||", " or ")
    e = re.sub(r"!(?!=)", " not ", e)
    try:
        return bool(eval(e, {"__builtins__": {}}, {}))
    except Exception:
        return None


def kept_lines(code, macros):
    """Per line (1-based; index 0 unused): False when the preprocessor drops it under these macros, else True or None."""
    out, stack, state = [True], [], True
    for l in code.split("\n"):
        m = re.match(r"\s*#\s*(if|ifdef|ifndef|elif|else|endif)\b(.*)", l)
        if m:
            kind, rest = m.group(1), m.group(2).strip()
            if kind == "if":
                c = condition(rest, macros)
                stack.append([state, c, c])
            elif kind in ("ifdef", "ifndef"):
                c = condition(f"defined({rest.split()[0] if rest else 'x'})", macros)
                c = c if kind == "ifdef" else _not(c)
                stack.append([state, c, c])
            elif kind == "elif" and stack:
                taken = stack[-1][1]
                c = False if taken is True else _and(_not(taken), condition(rest, macros))
                stack[-1][1], stack[-1][2] = _or(taken, c), c
            elif kind == "else" and stack:
                stack[-1][2] = _not(stack[-1][1])
                stack[-1][1] = True
            elif kind == "endif" and stack:
                stack.pop()
            out.append(stack[-1][0] if stack else True)   # the directive line itself
            state = _and(stack[-1][0], stack[-1][2]) if stack else True
            continue
        out.append(state)
    return out


class Unit:
    """One test source under one set of host macros: its functions, which main() runs, which only a dropped branch defines."""

    def __init__(self, code, macros):
        kept = kept_lines(code, macros)
        offs = [0]
        for l in code.split("\n"):
            offs.append(offs[-1] + len(l) + 1)
        line_of = lambda pos: bisect.bisect_right(offs, pos)
        self.funcs, self.dropped, spans = {}, set(), []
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
            first, body_line, last = line_of(m.start()), line_of(open_at), line_of(k)
            spans.append((first, last))
            if kept[first] is False:
                self.dropped.add(m.group(1))
            else:
                self.funcs.setdefault(m.group(1), (first, code[open_at:k + 1], body_line))
        self.dropped -= set(self.funcs)
        inside = set()
        for a, b in spans:
            inside.update(range(a, b + 1))
        # A function named at file scope without a call (a table of test pointers) is run when main() runs the table; a
        # prototype ("void test_x();") is not a use.
        roots = {"main"}
        for k, l in enumerate(code.split("\n"), 1):
            if k not in inside and kept[k] is not False:
                roots.update(n for n in re.findall(r"\b(\w+)\b(?!\s*\()", l) if n in self.funcs)
        self.live, todo = set(), list(roots)
        while todo:
            f = todo.pop()
            if f in self.live or f not in self.funcs:
                continue
            self.live.add(f)
            _, body, body_line = self.funcs[f]
            for ln, text in enumerate(body.split("\n"), body_line):
                if kept[ln] is False:
                    continue
                todo.extend(n for n in re.findall(r"\b(\w+)\b", text) if n in self.funcs and n not in self.live)
        if "main" not in self.funcs:
            self.live = set()


def default_tests(root, makefile):
    """The test sources of the default make test pass: tests/test_*.c and tests/test_*.cpp minus the Makefile's filter-outs."""
    out = set()
    for f in os.listdir(os.path.join(root, "tests")):
        if re.fullmatch(r"test_\w+\.(c|cpp|py)", f):
            out.add("tests/" + f)
    for m in re.finditer(r"^TEST_(?:CXX_)?SRCS\s*:=\s*\$\(filter-out ([^,]+),", makefile, re.M):
        out -= set(m.group(1).split())
    return out


def allowlist(text):
    """{(path, name): ({macro: value}, line)} from tools/check_quirk_guards_allow.txt, and the malformed lines."""
    out, bad = {}, []
    for k, l in enumerate(text.split("\n"), 1):
        s = l.strip()
        if not s or s.startswith("#"):
            continue
        m = re.fullmatch(r"(tests/\S+\.(?:c|cpp)): (\w+)((?: \w+=\w+)+)\s+#\s*\S.*", s)
        if not m:
            bad.append(f"{ALLOW}:{k}: want \"tests/<file>: <test> K2_FLAG=1 [...]  # why\": {s}")
            continue
        out[(m.group(1), m.group(2))] = (dict(f.split("=") for f in m.group(3).split()), k)
    return out, bad


class Checker:
    def __init__(self, root=ROOT):
        self.root = root
        self.cache = {}
        mk = os.path.join(root, "Makefile")
        self.makefile = read(mk) if os.path.exists(mk) else ""
        self.default = default_tests(root, self.makefile)

    def cpp(self, path, extra=None):
        key = (path, tuple(sorted((extra or {}).items())))
        if key not in self.cache:
            code = strip_code(read(os.path.join(self.root, path)))
            self.cache[key] = Unit(code, host_macros(self.makefile, extra))
        return self.cache[key]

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
        u = self.cpp(path)
        if name == "main":
            return f"{where}: {path}: cite the test function, not main()"
        if name in u.dropped:
            return f"{where}: {path}: {name} is defined only under an #if the default host pass drops: not in the default test pass"
        if name not in u.funcs:
            return f"{where}: {path} defines no function {name}"
        if name not in u.live:
            return f"{where}: {path}: {name} exists but main() never calls it: the test binary does not run it"
        return None

    def unrun(self):
        """Every test_* function of a C/C++ test in the default pass is run by its binary's main(), or is allowlisted with the
        flags of the pass that runs it (and that pass's main() does). Returns (problems, test functions checked)."""
        path = os.path.join(self.root, ALLOW)
        allow, errs = allowlist(read(path)) if os.path.exists(path) else ({}, [])
        n = 0
        for f in sorted(p for p in self.default if p.endswith((".c", ".cpp"))):
            u = self.cpp(f)
            for name in sorted(x for x in set(u.funcs) | u.dropped if x.startswith("test_")):
                n += 1
                entry = allow.pop((f, name), None)
                if name in u.live:
                    if entry:
                        errs.append(f"{ALLOW}:{entry[1]}: {f}: {name} runs in the default pass now: drop the entry")
                    continue
                if not entry:
                    where = "is defined only under an #if the default host pass drops" if name in u.dropped else "is never called from main()"
                    errs.append(f"{f}: {name} {where}: the default test pass never runs it (call it from main(), or list a "
                                f"deliberate flag-only test with its flags in {ALLOW})")
                elif name not in self.cpp(f, entry[0]).live:
                    flags = " ".join(f"{k}={v}" for k, v in entry[0].items())
                    errs.append(f"{ALLOW}:{entry[1]}: {f}: {name} is not run with {flags} either")
        for (f, name), (_, line) in allow.items():
            errs.append(f"{ALLOW}:{line}: {f}: {name}: no such test function in a default-pass test")
        return errs, n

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


def too_little(counts, n_tests):
    """A parser that lost most of the doc or of the tests would find no problem either."""
    rows = counts.get("pattern table", (0,))[0]
    return ([f"{DOC}: only {rows} rows read from the pattern table"] if rows < 70 else []) + \
           ([f"only {n_tests} test_ functions found"] if n_tests <= 1000 else [])


def main(argv=None):
    path = os.path.join(ROOT, DOC)
    chk = Checker(ROOT)
    errs, counts = chk.run(read(path))
    dead, n_tests = chk.unrun()
    errs += dead + too_little(counts, n_tests)
    if errs:
        print("\n".join(errs), file=sys.stderr)
        return 1
    print("; ".join(f"{label}: {r} rows, {c} with tests, {n} none" for label, (r, c, n) in counts.items()) +
          f"; {n_tests} C/C++ test_ functions, each run by its binary or allowlisted")
    return 0


if __name__ == "__main__":
    sys.exit(main())
