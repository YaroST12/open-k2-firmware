#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Where the panel pixels go. Resolves the CENSUS / FRAMES lines tests/test_ui_paint_census prints (tests/fake_lcd.h).

  host-build/test_ui_paint_census > runs/draw-protocol/census.txt
  python3 tools/paint_census.py host-build/test_ui_paint_census runs/draw-protocol/census.txt [--label home] [--top 12] [--depth 1]

Per scenario label: frames, px sent, px left as they were (same), px written twice in one frame (churn), erase replay, clears,
and the net change (the pixels that really differ frame to frame: the floor of any redraw scheme). Then the call sites (the first
--depth frames above the drawing primitives) by px sent, with how much of it was same, and the windows that changed nothing."""
import argparse
import collections
import re
import subprocess
import sys

PRIMITIVES = ("gfx.cpp", "text.cpp", "fake_lcd.cpp", "ui_viewport.cpp", "pixel_sink", "font_aa", "lcd.hpp", "lcd_timing", "<span>",
              "/usr/include", "bits/", "stl_", "ui_elem.hpp", "kit_hot.cpp", "ui_widgets.cpp", "gfx.hpp", "blend.hpp", "text.hpp")
FIELDS = ("sent", "same", "churn", "erase", "clear", "fill", "windows", "dead", "bbox", "rows")
# A stream window costs CASET + RASET + RAMWR (11 bytes) and the driver's bookkeeping: about 8 us, the wire time of 15 pixels at the
# shipped SPI3 /4 (0.533 us/px; tests/test_world_replay.cpp timing). "cost" columns are px + 15 per window.
WIN_PX = 15
# Time model (est_ms): a rendered pixel (glyphs, stream_pixels) is CPU-bound at about 1.65 us (k2-firmware-standards hot-cpu.md, the
# world-replay calibration), a fill pixel is wire-bound at 0.533 us (SPI3 /4), a window about 8 us.
CPU_US, WIRE_US, WIN_US = 1.65, 0.533, 8.0


def est_ms(c):
    return ((c["sent"] - c["fill"]) * CPU_US + c["fill"] * WIRE_US + c["windows"] * WIN_US) / 1000.0


def resolve(binary, offsets):
    uniq = sorted(set(offsets))
    out = subprocess.run(["addr2line", "-f", "-C", "-e", binary] + [hex(o) for o in uniq], capture_output=True, text=True,
                         check=True).stdout.splitlines()
    res = {}
    for i, o in enumerate(uniq):
        func = re.sub(r"\(.*", "", out[2 * i].replace("(anonymous namespace)::", ""))
        func = re.sub(r"^k2::", "", func)
        res[o] = (func, out[2 * i + 1].rsplit("/", 1)[-1].split(" ")[0])
    return res


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("binary")
    ap.add_argument("census")
    ap.add_argument("--label", help="label prefix")
    ap.add_argument("--top", type=int, default=12)
    ap.add_argument("--depth", type=int, default=1)
    ap.add_argument("--group", action="store_true", help="also sum labels by their prefix before the first dot")
    a = ap.parse_args()
    rows, frames = [], {}
    for line in open(a.census):
        m = re.match(r"CENSUS (\S+) ((?:\w+=\d+ ?)+)((?: [0-9a-f]+)*)$", line.rstrip("\n"))
        if m and (not a.label or m.group(1).startswith(a.label)):
            kv = dict(x.split("=") for x in m.group(2).split())
            rows.append((m.group(1), {k: int(v) for k, v in kv.items()}, [int(x, 16) for x in m.group(3).split()]))
            continue
        m = re.match(r"FRAMES (\S+) (.*)", line)
        if m and (not a.label or m.group(1).startswith(a.label)):
            frames[m.group(1)] = {k: int(v) for k, v in (x.split("=") for x in m.group(2).split())}
    if not rows:
        sys.exit("no CENSUS lines")
    names = resolve(a.binary, [o for r in rows for o in r[2]])
    per_label = collections.defaultdict(lambda: collections.Counter())
    per_site = collections.defaultdict(lambda: collections.Counter())
    for label, c, offs in rows:
        frames_ = [names[o] for o in offs]
        keep = [f for f in frames_ if not any(p in f[1] or p in f[0] for p in PRIMITIVES)]
        keep = [f for f in keep if not f[0].startswith(("main", "_start", "__libc", "lcd::", "backtrace"))]
        key = " <- ".join(f"{f[0]}" for f in keep[:a.depth]) or "?"
        per_label[label].update(c)
        per_site[(label, key)].update(c)
    hdr = (f"{'label':16} {'frames':>6} {'sent':>9} {'same%':>6} {'churn%':>6} {'clear':>7} {'net':>8} {'sent/net':>8}"
           f" {'bbox':>8} {'rows':>8} {'tile8':>8} {'tile16':>8} {'cost':>9} {'cost16':>8} {'px/fr':>6} {'max/fr':>6} {'ms/fr':>6}")
    print(hdr)
    tot = collections.Counter()
    for label in sorted(per_label):
        c = per_label[label]
        f = frames.get(label, {})
        net = f.get("net", 0)
        tot.update(c)
        for k in ("net", "tile8", "tile16", "runs16", "frames"):
            tot[k] += f.get(k, 0)
        cost, cost16 = c["sent"] + WIN_PX * c["windows"], f.get("tile16", 0) + WIN_PX * f.get("runs16", 0)
        print(f"{label:16} {f.get('frames', 0):6} {c['sent']:9} {100 * c['same'] / max(c['sent'], 1):6.1f} {100 * c['churn'] / max(c['sent'], 1):6.1f}"
              f" {c['clear']:7} {net:8} {c['sent'] / max(net, 1):8.2f} {c['bbox']:8} {c['rows']:8} {f.get('tile8', 0):8}"
              f" {f.get('tile16', 0):8} {cost:9} {cost16:8} {c['sent'] // max(f.get('frames', 1), 1):6} {f.get('max_sent', 0):6}"
              f" {est_ms(c) / max(f.get('frames', 1), 1):6.2f}")
    t = tot
    print(f"{'TOTAL':16} {t['frames']:6} {t['sent']:9} {100 * t['same'] / max(t['sent'], 1):6.1f} {100 * t['churn'] / max(t['sent'], 1):6.1f}"
          f" {t['clear']:7} {t['net']:8} {t['sent'] / max(t['net'], 1):8.2f} {t['bbox']:8} {t['rows']:8} {t['tile8']:8} {t['tile16']:8}"
          f" {t['sent'] + WIN_PX * t['windows']:9} {t['tile16'] + WIN_PX * t['runs16']:8}")
    by_label = collections.defaultdict(list)
    for (label, key), c in per_site.items():
        by_label[label].append((c["sent"], c, key))
    for label in sorted(by_label):
        items = sorted(by_label[label], key=lambda t: -est_ms(t[1]))
        print(f"\n== {label}: {per_label[label]['sent']} px sent under {len(items)} call sites")
        print(f"  {'sent':>8} {'same%':>6} {'churn%':>6} {'fill%':>6} {'win':>6} {'dead':>5} {'bbox':>8} {'rows':>8} {'est_ms':>8}  site")
        for sent, c, key in items[:a.top]:
            print(f"  {sent:8} {100 * c['same'] / max(sent, 1):6.1f} {100 * c['churn'] / max(sent, 1):6.1f} {100 * c['fill'] / max(sent, 1):6.1f}"
                  f" {c['windows']:6} {c['dead']:5} {c['bbox']:8} {c['rows']:8} {est_ms(c):8.1f}  {key}")


if __name__ == "__main__":
    main()
