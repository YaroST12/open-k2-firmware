#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""BPE-155 + length-bucketed 2-byte escape dictionary packer: build strpack_table.hpp from K2_P literals.

    python3 tools/strpack.py gen                     # train from shipping-filtered K2_P source literals
    python3 tools/strpack.py gen --elf-packed E      # train from exact .k2_strpack corpus decoded from ELF E
    python3 tools/strpack.py gen --elf E             # bootstrap from all printable strings in ELF E
    python3 tools/strpack.py stats [--elf-packed E]

Format (include/k2/core/strpack.hpp):
  Byte-aligned, NUL-terminated strings stored in section `k2_strpack` (SHF_MERGE|SHF_STRINGS on ARM).
  0x00           : NUL terminator (never appears inside any token or escape parameter)
  0x20..0x7E     : literal printable ASCII
  0x09,0x0A,0x0D : literal '\\t', '\\n', '\\r'
  0x7F,0x80      : 2-byte escape prefixes; followed by param p in 0x01..0xFF -> slot = (b-0x7F)*255 + (p-1)
  0x81..0xFF     : BPE-1 rule indices 0..126   (idx = b - 0x81)
  0x01..0x1F     : BPE-1 rule indices 127..157 (idx = 126 + b; 0x09/0x0A/0x0D unused holes)
Each BPE-1 rule expands to two bytes (left, right) with Strahler stack depth <= 6 (Reader stack = 6 B).
Each 2-byte dictionary slot expands to a length-bucketed BPE-1 sequence of length kMinDictLen..kMaxDictLen
stored consecutively with zero NUL separators in table::kDict.pool.
"""
import argparse
import collections
import re
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import check_strings  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
TABLE = ROOT / "include/k2/core/strpack_table.hpp"

MAX_STACK = 6
MAX_RAW_LEN = 32
MIN_DICT_LEN = 3
MAX_DICT_LEN = 16

ESC_BYTES = (0x7F, 0x80)
ONE_BYTES = list(range(0x81, 0x100)) + [b for b in range(0x01, 0x20) if b not in (0x09, 0x0A, 0x0D)]

# Non-shipping files excluded from default source training (Makefile shipping defaults:
# K2_NET=0 K2_PDSTRESS=0 K2_PDLIMIT=0 K2_LOOPPROBE=0 K2_OPPO_PROBE=0 K2_HOST_REPORT=0 K2_SELFTEST=0 K2_LAB=0).
NON_SHIP_PREFIXES = (
    "src/net/", "include/k2/net/",
    "src/pdstress/", "include/k2/pdstress/",
    "src/loopprobe/", "include/k2/loopprobe/",
)
NON_SHIP_FILES = {
    "src/ui/ui_pdstress.cpp", "src/ui/ui_pdstress_page.cpp",
    "include/k2/ui/ui_pdstress.hpp", "include/k2/ui/ui_pdstress_page.hpp",
    "src/pd/pd_limiter.cpp", "include/k2/pd/pd_limiter.hpp",
    "src/ui/ui_limit.cpp", "include/k2/ui/ui_limit.hpp",
    "src/ui/limit_rows.cpp", "include/k2/ui/limit_rows.hpp",
    "src/core/lim_comeback.cpp", "include/k2/core/lim_comeback.hpp",
    "src/ui/ui_loop_probe.cpp", "include/k2/ui/ui_loop_probe.hpp",
    "src/pd/oppo_probe.cpp", "include/k2/pd/oppo_probe.hpp",
    "src/core/math_selftest.cpp", "include/k2/core/math_selftest.hpp",
    "src/core/shell.cpp", "src/core/shell_hw.cpp", "src/core/lab.cpp",
    "include/k2/core/shell.hpp", "include/k2/core/lab.hpp",
    "src/core/zw_test.cpp",
}


def is_literal_byte(b: int) -> bool:
    return (0x20 <= b <= 0x7E) or b in (0x09, 0x0A, 0x0D)


def code_to_idx(b: int) -> int:
    return (b - 0x81) if b >= 0x81 else (126 + b)


def slot_to_tok(slot: int) -> bytes:
    e = ESC_BYTES[slot // 255]
    p = (slot % 255) + 1  # 0x01..0xFF (never NUL)
    return bytes([e, p])


def corpus_from_source(shipping_only: bool = True):
    """K2_P literals of src/ and include/k2/ (shipping-only by default)."""
    out = []
    for p in check_strings.iter_source_files(ROOT):
        if shipping_only:
            rel = p.relative_to(ROOT).as_posix()
            if rel.startswith(NON_SHIP_PREFIXES) or rel in NON_SHIP_FILES:
                continue
        text = p.read_bytes().decode("utf-8", "replace")
        out += [s for s in check_strings.wrapped_literals(text) if check_strings.packable(s)]
    return sorted(set(out))


def elf_strings(path):
    d = open(path, "rb").read()
    shoff, = struct.unpack_from("<I", d, 0x20)
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", d, 0x2E)
    secs = [struct.unpack_from("<IIIIIIIIII", d, shoff + i * shentsize) for i in range(shnum)]
    st = secs[shstrndx]
    name = lambda o: d[st[4] + o:d.index(b"\0", st[4] + o)].decode()
    blob = b"".join(d[s[4]:s[4] + s[5]] for s in secs
                    if s[1] == 1 and (s[2] & 2) and (name(s[0]) in (".text", ".rodata") or name(s[0]).startswith(".rodata")))
    return [m.group(0)[:-1] for m in re.finditer(rb"[\x20-\x7e]{4,}\x00", blob)]


def decode_from_current_table(blob: bytes) -> list[bytes]:
    """Decode all NUL-separated packed strings in `blob` using current include/k2/core/strpack_table.hpp."""
    txt = TABLE.read_text()
    pairs = [(int(a, 16), int(b, 16)) for a, b in re.findall(r"\{0x([0-9A-Fa-f]{2}),0x([0-9A-Fa-f]{2})\}", txt)]
    has_dict = "kDict" in txt
    if has_dict:
        min_l = int(re.search(r"kMinDictLen\s*=\s*(\d+)", txt).group(1))
        m_cnt = re.search(r"count\[[^\]]*\]\s*=\s*\{([^}]*)\}", txt)
        if not m_cnt:
            # struct Dict kDict = { { ... }, { ... } };
            m_dict = re.search(r"kDict\s*=\s*\{\s*\{([^}]*)\}\s*,\s*\{([^}]*)\}", txt, re.S)
            counts = [int(x.strip(), 0) for x in m_dict.group(1).split(",") if x.strip()]
            pool = bytes(int(x.strip(), 0) for x in m_dict.group(2).split(",") if x.strip())
        else:
            counts = [int(x.strip(), 0) for x in m_cnt.group(1).split(",") if x.strip()]
            pool = b""
        slots = []
        off = 0
        for bi, cnt in enumerate(counts):
            L = min_l + bi
            for _ in range(cnt):
                slots.append(pool[off:off + L])
                off += L

        def dec(bs: bytes) -> bytes:
            out = bytearray()
            i, n = 0, len(bs)
            sub, si = None, 0
            stk = []
            while True:
                if stk:
                    b = stk.pop()
                elif sub is not None:
                    b = sub[si]
                    si += 1
                    if si >= len(sub):
                        sub = None
                else:
                    if i >= n:
                        break
                    b = bs[i]
                    i += 1
                    if b in ESC_BYTES:
                        p = bs[i]
                        i += 1
                        slot = (p - 1) if b == 0x7F else (p + 254)
                        sub = slots[slot]
                        b = sub[0]
                        si = 1
                        if si >= len(sub):
                            sub = None
                while not is_literal_byte(b):
                    a, c = pairs[code_to_idx(b)]
                    stk.append(c)
                    b = a
                out.append(b)
            return bytes(out)
    else:
        # Legacy BPE-157 table (0x7F..0xFF -> 0..128, 0x01..0x1F -> 129..159)
        def dec(bs: bytes) -> bytes:
            out = bytearray()
            stk = []
            for b0 in bs:
                stk.append(b0)
                while stk:
                    b = stk.pop()
                    if is_literal_byte(b):
                        out.append(b)
                    else:
                        idx = (b - 0x7F) if b >= 0x7F else (129 + b - 1)
                        a, c = pairs[idx]
                        stk.append(c)
                        stk.append(a)
            return bytes(out)

    # Note: if .k2_strpack was already tail-merged, split on NUL yields all surviving strings
    # (every dropped suffix is already a suffix of a surviving string; decoding surviving strings
    # plus source shipping corpus gives full coverage).
    return sorted(set(dec(s) for s in blob.split(b"\0") if s))


def elf_packed_strings(path):
    """Extract and decode every packed string in the ELF's .k2_strpack section (or __start..__stop)."""
    d = Path(path).read_bytes()
    shoff, = struct.unpack_from("<I", d, 0x20)
    shentsize, shnum, shstrndx = struct.unpack_from("<HHH", d, 0x2E)
    secs = [struct.unpack_from("<IIIIIIIIII", d, shoff + i * shentsize) for i in range(shnum)]
    st = secs[shstrndx]
    sname = lambda o: d[st[4] + o:d.index(b"\0", st[4] + o)].decode()
    symtab = next(s for s in secs if s[1] == 2)
    strtab = secs[symtab[6]]
    syms = {}
    for off in range(0, symtab[5], symtab[9]):
        nm, val, sz, info, oth, shndx = struct.unpack_from("<IIIBBH", d, symtab[4] + off)
        name = d[strtab[4] + nm:d.index(b"\0", strtab[4] + nm)].decode()
        if name in ("__start_k2_strpack", "__stop_k2_strpack"):
            syms[name] = val
    lo_addr, hi_addr = syms["__start_k2_strpack"], syms["__stop_k2_strpack"]
    sec = next((s for s in secs if sname(s[0]) == ".k2_strpack"), None)
    if sec is None:
        sec = next(s for s in secs if sname(s[0]) == ".text")
    lo = sec[4] + (lo_addr - sec[3])
    hi = sec[4] + (hi_addr - sec[3])
    return decode_from_current_table(d[lo:hi])


def merged_size(enc_list):
    rev = sorted(s[::-1] for s in set(enc_list))
    total = 0
    for i, r in enumerate(rev):
        if i + 1 < len(rev) and rev[i + 1].startswith(r):
            continue
        total += len(r) + 1
    return total


def train_bpe1(strs, max_rules=len(ONE_BYTES)):
    seqs = [list(s) for s in strs]
    rules = {}   # code -> (a, b)
    stk = {b: 0 for b in range(256)}
    exp = {b: bytes([b]) for b in range(256)}
    for code in ONE_BYTES[:max_rules]:
        counts = collections.Counter()
        for seq in seqs:
            for i in range(len(seq) - 1):
                a, b = seq[i], seq[i + 1]
                if max(1 + stk[a], stk[b]) <= MAX_STACK and len(exp[a]) + len(exp[b]) <= MAX_RAW_LEN:
                    counts[(a, b)] += 1
        if not counts:
            break
        pair, freq = counts.most_common(1)[0]
        if freq <= 3:
            break
        a, b = pair
        rules[code] = pair
        stk[code] = max(1 + stk[a], stk[b])
        exp[code] = exp[a] + exp[b]
        new_seqs = []
        for seq in seqs:
            out = []
            i, n = 0, len(seq)
            while i < n:
                if i + 1 < n and seq[i] == a and seq[i + 1] == b:
                    out.append(code)
                    i += 2
                else:
                    out.append(seq[i])
                    i += 1
            new_seqs.append(out)
        seqs = new_seqs
    return rules


def expand_rules(rules):
    exp = {b: bytes([b]) for b in range(256)}
    for code, (a, b) in rules.items():
        exp[code] = exp[a] + exp[b]
    return exp


def dp_encode(strs, rules, dict_entries=()):
    exp = expand_rules(rules)
    by_first = collections.defaultdict(list)
    for code in rules:
        w = exp[code]
        by_first[w[0]].append((w, bytes([code]), 1, -1))
    for slot, bpe_w in enumerate(dict_entries):
        raw_w = b"".join(exp[b] for b in bpe_w)
        if 2 < len(raw_w) <= MAX_RAW_LEN:
            by_first[raw_w[0]].append((raw_w, slot_to_tok(slot), 2, slot))
    out_strs = []
    out_slots = []
    leftovers = []
    for s in strs:
        n = len(s)
        best = [10**9] * (n + 1)
        pick = [None] * (n + 1)
        best[n] = 0
        for i in range(n - 1, -1, -1):
            best[i] = best[i + 1] + 1
            pick[i] = (1, bytes([s[i]]), -1)
            for w, tok, cost, slot in by_first.get(s[i], ()):
                wl = len(w)
                if s.startswith(w, i) and best[i + wl] + cost < best[i]:
                    best[i] = best[i + wl] + cost
                    pick[i] = (wl, tok, slot)
        buf = bytearray()
        slots_used = []
        cur_raw = bytearray()
        i = 0
        while i < n:
            wl, tok, slot = pick[i]
            buf.extend(tok)
            if slot >= 0:
                slots_used.append(slot)
                if cur_raw:
                    leftovers.append(bytes(cur_raw))
                    cur_raw.clear()
            else:
                cur_raw.extend(s[i:i + wl])
            i += wl
        if cur_raw:
            leftovers.append(bytes(cur_raw))
        out_strs.append(bytes(buf))
        out_slots.append(slots_used)
    return out_strs, out_slots, leftovers


def train_bucket_dict(strs, max_rules=len(ONE_BYTES)):
    """Train BPE-155 + length-bucketed 2-byte escape dictionary with 1 round of joint BPE-1 retraining."""
    rules = train_bpe1(strs, max_rules)
    cap2 = len(ESC_BYTES) * 255

    for outer in range(2):
        enc1, _, _ = dp_encode(strs, rules)
        exp1 = expand_rules(rules)

        # Mine on tail-merged BPE-1 strings so suffixes dropped by SHF_MERGE aren't double-counted.
        rev = sorted(s[::-1] for s in set(enc1))
        kept_enc1 = [r[::-1] for i, r in enumerate(rev) if not (i + 1 < len(rev) and rev[i + 1].startswith(r))]

        bpe_seqs = [list(s) for s in kept_enc1]
        dict_entries = []
        for idx in range(cap2):
            sub_cnt = collections.Counter()
            for seq in bpe_seqs:
                n = len(seq)
                for i in range(n):
                    if seq[i] >= 256:
                        continue
                    lim = min(n, i + MAX_DICT_LEN)
                    for j in range(i + 1, lim + 1):
                        if seq[j - 1] >= 256:
                            break
                        if j - i >= MIN_DICT_LEN:
                            sub_cnt[tuple(seq[i:j])] += 1
            best_sub = None
            best_save = 0
            for sub, f in sub_cnt.items():
                if f < 2:
                    continue
                L = len(sub)
                save = f * (L - 2) - L
                if save > best_save or (save == best_save and best_sub is not None and L > len(best_sub)):
                    raw_len = sum(len(exp1[b]) for b in sub)
                    if raw_len <= MAX_RAW_LEN:
                        best_save = save
                        best_sub = sub
            if best_sub is None or best_save <= 0:
                break
            did = 256 + idx
            dict_entries.append(bytes(best_sub))
            L = len(best_sub)
            new_seqs = []
            for seq in bpe_seqs:
                out = []
                i, n = 0, len(seq)
                while i < n:
                    if i + L <= n and tuple(seq[i:i + L]) == best_sub:
                        out.append(did)
                        i += L
                    else:
                        out.append(seq[i])
                        i += 1
                new_seqs.append(out)
            bpe_seqs = new_seqs

        # Iteratively prune dict entries that don't pay for their L bytes on the tail-merged DP output.
        active = list(dict_entries)
        for _ in range(6):
            active.sort(key=lambda w: (len(w), w))
            enc_all, slots_all, leftovers = dp_encode(strs, rules, active)
            uniq = dict(zip(enc_all, slots_all))
            rev2 = sorted((b[::-1], b) for b in uniq)
            used = collections.Counter()
            for i, (r, orig) in enumerate(rev2):
                if i + 1 < len(rev2) and rev2[i + 1][0].startswith(r):
                    continue
                for slot in uniq[orig]:
                    used[slot] += 1
            new_active = [w for slot, w in enumerate(active) if used[slot] * (len(w) - 2) > len(w)]
            if len(new_active) == len(active):
                break
            active = new_active

        # Enforce bucket count <= 255 (fits uint8_t kDict.count[]).
        counts = collections.Counter(len(w) for w in active)
        assert all(c <= 255 for c in counts.values()), counts

        if outer == 0:
            # Jointly retrain BPE-1 on leftover raw segments + raw dictionary words!
            dict_raws = [b"".join(exp1[b] for b in w) for w in active]
            cand_rules = train_bpe1(leftovers + dict_raws, max_rules)
            # Keep whichever outer round yields smaller total (merged + table)
            best_state = (rules, active, enc_all)
            best_tot = merged_size(enc_all) + len(table_array(rules)) * 2 + sum(len(w) for w in active) + (max((len(w) for w in active), default=MIN_DICT_LEN) - MIN_DICT_LEN + 1)
            rules = cand_rules
        else:
            tot = merged_size(enc_all) + len(table_array(rules)) * 2 + sum(len(w) for w in active) + (max((len(w) for w in active), default=MIN_DICT_LEN) - MIN_DICT_LEN + 1)
            if tot < best_tot:
                best_state = (rules, active, enc_all)

    rules, active, enc_all = best_state
    verify_roundtrip(strs, enc_all, rules, active)
    return rules, active, enc_all


def verify_roundtrip(strs, enc_all, rules, dict_entries):
    esc_set = set(ESC_BYTES)
    max_sp = 0
    for s, enc in zip(strs, enc_all):
        assert b"\x00" not in enc, f"embedded NUL in packed {s!r}"
        out = bytearray()
        i, n = 0, len(enc)
        sub, si = None, 0
        stk = []
        while True:
            if stk:
                b = stk.pop()
            elif sub is not None:
                b = sub[si]
                si += 1
                if si >= len(sub):
                    sub = None
            else:
                if i >= n:
                    break
                b = enc[i]
                i += 1
                if b in esc_set:
                    p = enc[i]
                    i += 1
                    assert p != 0
                    slot = (p - 1) if b == 0x7F else (p + 254)
                    sub = dict_entries[slot]
                    b = sub[0]
                    si = 1
                    if si >= len(sub):
                        sub = None
            while not is_literal_byte(b):
                a, c = rules[b]
                stk.append(c)
                if len(stk) > max_sp:
                    max_sp = len(stk)
                b = a
            out.append(b)
        assert bytes(out) == s, f"roundtrip mismatch: {s!r} != {bytes(out)!r}"
    assert max_sp <= MAX_STACK, f"stack depth {max_sp} > {MAX_STACK}"


def table_array(rules):
    if not rules:
        return []
    max_idx = max(code_to_idx(c) for c in rules)
    arr = [(0, 0)] * (max_idx + 1)
    for c, pair in rules.items():
        arr[code_to_idx(c)] = pair
    return arr


def emit(rules, dict_entries, source):
    arr = table_array(rules)
    max_l = max((len(w) for w in dict_entries), default=MIN_DICT_LEN)
    counts = [0] * (max_l - MIN_DICT_LEN + 1)
    pool = bytearray()
    for w in dict_entries:
        counts[len(w) - MIN_DICT_LEN] += 1
        pool.extend(w)

    lines = [
        "// SPDX-License-Identifier: GPL-3.0-or-later",
        "// Copyright (C) 2026 Yaraslau Furman",
        f"// Generated by tools/strpack.py gen from {source}: do not edit.",
        "// Global BPE-155 + length-bucketed 2-byte escape dictionary (format: include/k2/core/strpack.hpp).",
        "#pragma once",
        "#include <cstdint>",
        "",
        "namespace k2::strpack::table {",
        "",
        f"inline constexpr int kMaxStack = {MAX_STACK};",
        f"inline constexpr int kTableLen = {len(arr)};",
        "inline constexpr std::uint8_t kPair[kTableLen ? kTableLen : 1][2] = {",
    ]
    row = []
    for a, b in (arr or [(0, 0)]):
        row.append(f"{{0x{a:02X},0x{b:02X}}}")
        if len(row) == 8:
            lines.append("    " + ", ".join(row) + ",")
            row = []
    if row:
        lines.append("    " + ", ".join(row) + ",")
    lines += [
        "};",
        "",
        f"inline constexpr std::uint8_t kMinDictLen = {MIN_DICT_LEN};",
        f"inline constexpr std::uint8_t kMaxDictLen = {max_l};",
        f"inline constexpr std::uint8_t kDictBuckets = {len(counts)};",
        f"inline constexpr std::uint16_t kDictEntries = {len(dict_entries)};",
        f"inline constexpr std::uint16_t kDictPoolLen = {len(pool)};",
        "",
        "struct Dict {",
        "    std::uint8_t count[kDictBuckets];",
        f"    std::uint8_t pool[{len(pool) if pool else 1}];",
        "};",
        "",
        "inline constexpr Dict kDict = {",
        "    {" + ", ".join(str(c) for c in counts) + "},",
        "    {",
    ]
    row = []
    for b in (pool or b"\x00"):
        row.append(f"0x{b:02X}")
        if len(row) == 16:
            lines.append("        " + ", ".join(row) + ",")
            row = []
    if row:
        lines.append("        " + ", ".join(row) + ",")
    lines += [
        "    },",
        "};",
        "",
        "}  // namespace k2::strpack::table",
        "",
    ]
    TABLE.write_text("\n".join(lines))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("cmd", choices=["gen", "stats"])
    ap.add_argument("--elf")
    ap.add_argument("--elf-packed")
    ap.add_argument("--all-sources", action="store_true", help="include non-shipping sources in corpus")
    ap.add_argument("--max-rules", type=int, default=len(ONE_BYTES))
    a = ap.parse_args()
    if a.elf_packed:
        strs = elf_packed_strings(a.elf_packed)
        src_desc = f"shipping ELF ({Path(a.elf_packed).name})"
    elif a.elf:
        strs = elf_strings(a.elf)
        src_desc = Path(a.elf).name
    else:
        strs = corpus_from_source(shipping_only=not a.all_sources)
        src_desc = "the full K2_P corpus" if a.all_sources else "the shipping K2_P corpus"
    if not strs:
        raise SystemExit("no K2_P literals found")
    rules, dict_entries, enc = train_bucket_dict(strs, a.max_rules)
    plain = sum(len(s) + 1 for s in strs)
    packed_raw = sum(len(s) + 1 for s in enc)
    packed_mrg = merged_size(enc)
    tb_pair = len(table_array(rules)) * 2
    tb_dict = sum(len(w) for w in dict_entries) + (max((len(w) for w in dict_entries), default=MIN_DICT_LEN) - MIN_DICT_LEN + 1)
    tb = tb_pair + tb_dict
    if a.cmd == "gen":
        emit(rules, dict_entries, src_desc)
        print(f"{TABLE.relative_to(ROOT)}: {len(strs)} strings, {len(rules)} BPE-1 ({tb_pair} B) + {len(dict_entries)} dict ({tb_dict} B), "
              f"merged {packed_mrg} B (raw {packed_raw} B) + tables {tb} B = {packed_mrg + tb} B vs {plain} B plain "
              f"(saves {plain - packed_mrg - tb} B, {100 * (plain - packed_mrg - tb) / plain:.1f}%)")
    else:
        print(f"{src_desc}: {len(strs)} strings, {plain} B plain")
        print(f"  {len(rules)} BPE-1 ({tb_pair} B) + {len(dict_entries)} dict ({tb_dict} B): "
              f"merged {packed_mrg} + tables {tb} = {packed_mrg + tb} B "
              f"(saves {plain - packed_mrg - tb} B, {100 * (plain - packed_mrg - tb) / plain:.1f}%)")


if __name__ == "__main__":
    main()
