#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Copy the shared web sources into their embedded blocks of tools/web/k2.html and tools/web/k2multi.html.

k2.html must stay one self-contained file, so these are embedded verbatim:
  k2proto.js  -> <script id="k2proto">   the protocol layer
  k2kit.js    -> <script id="k2kit">     the K2 UI kit's renderers
  ctgrid.js   -> <script id="ctgrid">    the charger-test grid layout
  k2term.js   -> <script id="k2term">    the Terminal page logic
  k2kit.css   -> <style id="k2kit">      the kit's tokens and component styles
  k2report.js / k2report.css / k2history.js -> <script id="k2report"> <style id="k2report"> <script id="k2history">
                                         the report renderer, its styles and the browser history (shared with /r/)
  docs/site/r/{vendors,deep,card,pdspec,records}.js -> <script id="r-...">  the QR record decoders of the results page
  cardsteps.js / transcap.js -> <script id="cardsteps"> <script id="transcap">  a card's per-step block, the K2TD capture stream
  k2dash.js   -> <script id="k2dash">    the dashboard's report views (card, PD Spec, offers, Saved results, step curves)
  chargerfile.js -> <script id="chargerfile">  the /chargers/ file of a card (the Publish button)
  k2scope.js  -> <script id="k2scope">   the Ripple scope's rules
k2multi.html takes k2proto.js, k2kit.css, rig.js, k2multi.js, k2split.js and k2measure.js the same way.
tests/test_k2proto.mjs, tests/test_ctgrid.mjs and tests/test_k2multi.mjs fail when an embed drifts. Run via `make web-sync`.

Before the embeds it writes the generated blocks of k2proto.js (between `// @generated <name> begin` and `end`) from the C++ tables,
through the parser tools/pdspec_blob.py uses, so the web, Python and the firmware read one table:
  pdspec-checks   result.hpp kDefs: the PD Spec checks by wire id, with their keys (T10) and families
  pdspec-tool     spec_tool.hpp kToolOrder / kToolGroupSize: the cell order of the v1-v6 tool record and the QR records 1-3 (frozen)
tests/test_pd_spec.py fails when a generated block is stale.
"""
import json
import re
import sys
from pathlib import Path

web = Path(__file__).resolve().parent
html = web / "k2.html"
sys.path.insert(0, str(web.parent))
import pdspec_blob  # noqa: E402  (tools/: the C++ table parser)


def _js(v):
    return json.dumps(v, ensure_ascii=False)


def generated_blocks():
    """{block name: its lines} for k2proto.js."""
    t = pdspec_blob.load_tables()
    rows = []
    for d in t["checks"]:
        r = [d["key"], d["label"], d["kind"], d["unit"], d["weight"], d["ref"], d["cols"]] + ([True] if d["inferred"] else [])
        rows.append("    [" + ", ".join(_js(x) for x in r) + "]")
    checks = ["  // From include/k2/pdspec/result.hpp kDefs (make web-sync): name, label, kind, unit, weight, key, matrix columns, inferred; the",
              "  // index is the wire id (PSC1 blobs carry the first 21). fam = the key's family letter; cols = kCol* bits (0 = a run check).",
              "  var PDSPEC_CHECKS = [", ",\n".join(rows), "  ].map(function (r, i) { return { key: r[0], label: r[1], kind: r[2], unit: r[3], weight: r[4], "
              "ref: r[5], fam: r[5][0], cols: r[6], id: i, inferred: !!r[7] }; });",
              "  var PDSPEC_KEY_FAMILIES = " + _js(t["key_families"]) + ";   // result.hpp kKeyFamilies: the display order of the families",
              "  var PDSPEC_KEY_FAMILY_NAMES = " + _js(pdspec_blob.KEY_FAMILY_NAMES) + ";",
              "  var PDSPEC_BY_KEY = " + _js(t["by_key"]) + ";   // the display order",
              "  // result.hpp wire_allowance_us / kMarginalWeight: an unverified cell of these checks is marginal (over by at most the wire",
              "  // allowance): a note at PDSPEC_MARGINAL_WEIGHT points per fail.",
              "  var PDSPEC_MARGINAL = " + _js({d["key"]: 1 for d in t["checks"] if d["marginal"]}) + ", PDSPEC_MARGINAL_WEIGHT = "
              + _js(t["marginal_weight"]) + ";",
              "  // result.hpp share_factor: [fewest measurements, the two shares in %, their factors].",
              "  var PDSPEC_SHARE = " + _js(list(t["share"])) + ";"]
    lim = {}
    for (key, k), lh in sorted(pdspec_blob.limit_tables().items(), key=lambda kv: (kv[0][0], kv[0][1])):
        lim.setdefault(key, []).append(list(lh))
    checks += ["  // From tools/pdspec_limits.tsv (spec_record.hpp kCommonLimits): the limits a version 7 record names by index (k = 1..3),",
               "  // [lo, hi] in the cell's units.",
               "  var PDSPEC_LIMITS = " + _js(lim) + ";"]
    tt = pdspec_blob.tool_tables()
    tool = ["  // From include/k2/chargertest/spec_tool.hpp (make web-sync): the PD Spec tool's cells (kToolOrder / kToolGroupSize), the order of",
            "  // the v1-v6 tool record and the QR records 1-3; the group names are tools/pdspec_blob.py HOST_GROUPS.",
            "  var PDSPEC_TOOL_GROUPS = " + _js(tt["groups"]) + ", PDSPEC_TOOL_SIZES = " + _js(tt["sizes"]) + ";",
            "  var PDSPEC_TOOL_ORDER = " + _js(tt["order"]) + ";"]
    return {"pdspec-checks": checks, "pdspec-tool": tool}


def with_generated(src):
    """src (k2proto.js) with its generated blocks rewritten."""
    for name, lines in generated_blocks().items():
        src, n = re.subn(rf"(  // @generated {name} begin\n).*?(  // @generated {name} end\n)",
                         lambda m: m.group(1) + "\n".join(lines) + "\n" + m.group(2), src, count=1, flags=re.S)
        if n != 1:
            sys.exit(f"k2proto.js has no generated block {name}")
    return src


EMBEDS = (("script", "k2proto", "k2proto.js"), ("script", "k2kit", "k2kit.js"),
          ("script", "ctgrid", "ctgrid.js"), ("style", "k2kit", "k2kit.css"),
          ("script", "k2term", "k2term.js"), ("script", "k2report", "k2report.js"), ("style", "k2report", "k2report.css"),
          ("script", "k2history", "k2history.js"), ("script", "r-vendors", "../../docs/site/r/vendors.js"),
          ("script", "r-deep", "../../docs/site/r/deep.js"), ("script", "r-card", "../../docs/site/r/card.js"),
          ("script", "r-pdspec", "../../docs/site/r/pdspec.js"), ("script", "r-records", "../../docs/site/r/records.js"),
          ("script", "cardsteps", "cardsteps.js"), ("script", "transcap", "transcap.js"),
          ("script", "k2dash", "k2dash.js"), ("script", "chargerfile", "chargerfile.js"),
          ("script", "k2scope", "k2scope.js"))


# lists, not tuples: tests/test_reportpage.mjs takes every tuple of this file for a block of k2.html
MULTI_EMBEDS = [["script", "k2proto", "k2proto.js"], ["style", "k2kit", "k2kit.css"], ["script", "rigview", "rig.js"],
                ["script", "r-vendors", "../../docs/site/r/vendors.js"],
                ["script", "k2split", "k2split.js"], ["script", "k2multi", "k2multi.js"], ["script", "k2measure", "k2measure.js"]]


def embedded(page, blocks):
    """page's text with each (tag, id, source file) block of it rewritten."""
    new = page.read_text()
    for tag, ident, name in blocks:
        src = (web / name).read_text()
        if "</" + tag in src:
            sys.exit(f"{name} contains a literal </{tag}: it cannot be embedded")
        new, n = re.subn(rf'(<{tag} id="{ident}">\n).*?(</{tag}>)', lambda m: m.group(1) + src + m.group(2), new, count=1, flags=re.S)
        if n != 1:
            sys.exit(f'{page.name} has no <{tag} id="{ident}"> block')
    return new


def main():
    proto = web / "k2proto.js"
    old = proto.read_text()
    new = with_generated(old)
    if new != old:
        proto.write_text(new)
        print("k2proto.js: generated blocks updated")
    for page, blocks in ((html, EMBEDS), (web / "k2multi.html", MULTI_EMBEDS)):
        new = embedded(page, blocks)
        if new != page.read_text():
            page.write_text(new)
            print(f"{page.name}: embedded blocks updated")


if __name__ == "__main__":
    main()
