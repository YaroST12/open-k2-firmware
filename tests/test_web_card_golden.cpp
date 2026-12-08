// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The web's card report against the firmware: tests/fixtures/web_card_golden.json holds, for fixture cards and step lists, what the
// K2 draws and says: the card page's ResultGrid lines (build_compact + build_grid_row over the stored steps) and the card notes that
// come from report_card (the QC label with its why, the SCP readout, the OPPO SVID note, the Xiaomi chain words and mode watts).
// tests/test_webcard.mjs reads the same file and checks tools/web/k2report.js gives the same lines and words.
// K2_GOLDEN_WRITE=1 ./host-build/test_web_card_golden rewrites the file after an intended change.
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "card_steps_fixture.h"
#include "k2/chargertest/mi_unlock.hpp"
#include "k2/chargertest/report_card.hpp"
#include "k2/chargertest/report_card_deep.hpp"
#include "k2/chargertest/report_card_steps.hpp"
#include "k2/chargertest/result_layout.hpp"
#include "k2/core/strpack.hpp"
#include "k2/ui/qrshare_records.hpp"
#include "k2/ui/ui_cards.hpp"
#include "k2/ui/result_grid_row.hpp"
#include "test_util.h"

using namespace k2;
namespace rc = report_card;
namespace ct = charger_test;
namespace rl = result_layout;

static std::string plain(std::string_view s) {
    char buf[128];
    return std::string(strpack::unpack_rt(s, buf, sizeof buf));
}
static std::string js(std::string_view s) {
    std::string o = "\"";
    for (char c : plain(s)) {
        if (c == '"' || c == '\\') o += '\\';
        o += c;
    }
    return o + "\"";
}
static std::string hex(const std::uint8_t* p, std::size_t n) {
    static const char* d = "0123456789abcdef";
    std::string o;
    for (std::size_t i = 0; i < n; ++i) { o += d[p[i] >> 4]; o += d[p[i] & 15]; }
    return o;
}
static std::string b64url(const std::uint8_t* p, std::size_t n) {
    static const char* a = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string o;
    for (std::size_t i = 0; i < n; i += 3) {
        const unsigned v = unsigned(p[i]) << 16 | (i + 1 < n ? unsigned(p[i + 1]) << 8 : 0u) | (i + 2 < n ? p[i + 2] : 0u);
        o += a[v >> 18 & 63]; o += a[v >> 12 & 63];
        if (i + 1 < n) o += a[v >> 6 & 63];
        if (i + 2 < n) o += a[v & 63];
    }
    return o;
}
static const char* verdict_word(kit::Verdict v) {
    static const char* kW[] = {"pending", "running", "pass", "fail", "none", "skip", "stopped", "partial", "noted"};
    return kW[unsigned(v)];
}

// The card page's grid of a step list (ui_cards.cpp load_cur / row_fn): headers off, the default fold.
// vid: the card's charger; a VID with an OEM protocol family adds the grid's "OEM" fact line (ui_cards.cpp load_cur).
static std::string grid_json(const char* name, const std::vector<ct::Step>& steps, std::uint16_t vid = 0) {
    static std::array<std::uint8_t, rc::steps::kMaxBlob> blob{};
    const std::size_t bn = rc::steps::encode(std::span<const ct::Step>(steps.data(), steps.size()), blob);
    CHECK_COND(bn > 0);
    static rl::CompactGrid g{};
    g = rl::CompactGrid{};
    static std::array<rl::CompactLine, rl::kMaxLines> lines{};
    rl::OemNotes oem;
    oem.headers = false;
    oem.vendor = rl::vendor_oem_name(vid);
    const std::size_t ln = rl::build_compact(g, rl::kGridMetrics, lines, std::span<const ct::Step>(steps.data(), steps.size()), oem);
    // The card the run would save, as its one-code link with the steps block (the K2's share of the card, qrshare_records pack_v2).
    ct::Evidence ev;
    ev.wire_rev = 3; ev.num_pdos = 6; ev.flags = ct::PpsOffer;
    const rc::Identity id{.fp = 0x0BADCAFEu, .vid = vid, .pid = 0, .pdp_w = 100};
    const rc::Card card = rc::build(std::span<const ct::Step>(steps.data(), steps.size()), ev, {}, id, {.fw = 0x0FCB3128, .boots = 9, .uptime_s = 120},
                                    ct::State::Done, ct::Reason::None);
    static std::array<std::uint8_t, rc::kMaxRecord> rec{};
    static std::array<std::uint8_t, qrshare::records::kMaxCardDeepV2> v2{};
    const std::size_t rn = rc::encode_card(rec, card);
    const std::size_t vn = qrshare::records::pack_v2(qrshare::Type::Card, std::span<const std::uint8_t>(rec.data(), rn), v2, {},
                                                     std::span<const std::uint8_t>(blob.data(), bn));
    // Each step's judged window (charger_test step_band: what the K2's step toast names, "7.14V in 6.78-7.50V"); hi < lo = none.
    std::string bands;
    for (std::size_t i = 0; i < steps.size(); ++i) {
        const ct::PassBand pb = ct::step_band(std::span<const ct::Step>(steps.data(), steps.size()), i);
        bands += std::string(i ? ", " : "") + "[" + std::to_string(pb.lo) + ", " + std::to_string(pb.hi) + "]";
    }
    std::string o = "    {\"name\": " + js(name) + ", \"vid\": " + std::to_string(vid) + ", \"blob_hex\": \"" + hex(blob.data(), bn) + "\", \"link\": \"2c." + b64url(v2.data(), vn) +
                    "\", \"bands\": [" + bands + "], \"lines\": [\n";
    for (std::size_t i = 0; i < ln; ++i) {
        GridRowBuf buf{};
        kit::ResultRowSpec spec{};
        const GridRowArgs ga{g, std::span<const rl::CompactLine>(lines.data(), ln), std::span<const ct::Step>(steps.data(), steps.size()),
                             {}, false, false, -1, -1};   // as the card page: a range chip reads the range, its line's label is the kind
        build_grid_row(ga, int(i), buf, spec);
        o += "      {\"label\": " + js(spec.label) + ", \"section\": " + (spec.section ? "true" : "false") +
             (spec.label_mark != kit::Verdict::None ? std::string(", \"mark\": \"") + verdict_word(spec.label_mark) + "\"" : std::string()) + ", \"cells\": [";
        for (int k = 0; k < spec.n; ++k) {
            const kit::ResultCell& c = spec.cells[k];
            o += std::string(k ? ", " : "") + "[\"" + verdict_word(c.verdict) + "\", " + js(c.label) + ", " + js(c.current) + ", " +
                 (c.sweep ? "true" : "false") + "]";
        }
        o += std::string("]}") + (i + 1 < ln ? "," : "") + "\n";
    }
    return o + "    ]}";
}

static constexpr std::uint32_t pps(unsigned lo, unsigned hi, unsigned ma) { return 3u << 30 | (hi / 100u) << 17 | (lo / 100u) << 8 | ma / 50u; }
static constexpr std::uint32_t fixed(unsigned mv, unsigned ma) { return (mv / 50u) << 10 | ma / 10u; }

// A card from a short PD + PPS run, the identity and the source flags varied per case.
static rc::Card notes_card(std::uint16_t vid, std::uint8_t pdp_w, std::uint32_t pps_pdo, std::uint16_t fixed_ma, std::uint8_t src_flags,
                           bool scp_pass, std::uint16_t cable_ma, bool epr_avs = false) {
    using A = ct::Algorithm;
    using V = ct::Verdict;
    std::vector<ct::Step> steps = {
        stepsfx::st(A::Pd3Fixed, ct::Group::Pd, 1, 5000, V::Pass, 5030, ct::Reason::None, fixed(5000, fixed_ma), fixed_ma),
        stepsfx::st(A::Pd3Fixed, ct::Group::Pd, 2, 9000, V::Pass, 9010, ct::Reason::None, fixed(9000, fixed_ma), fixed_ma),
        stepsfx::st(A::Pd3Fixed, ct::Group::Pd, 3, 20000, V::Pass, 19990, ct::Reason::None, fixed(20000, fixed_ma), fixed_ma),
    };
    if (pps_pdo) {
        const unsigned lo = (pps_pdo >> 8 & 0xFF) * 100, hi = (pps_pdo >> 17 & 0xFF) * 100;
        steps.push_back(stepsfx::st(A::Pps, ct::Group::Pd, 4, lo, V::Pass, lo + 10, ct::Reason::None, pps_pdo, 1000, true));
        steps.push_back(stepsfx::st(A::Pps, ct::Group::Pd, 4, hi, V::Pass, hi - 10, ct::Reason::None, pps_pdo, 1000, true));
    }
    if (epr_avs) steps.push_back(stepsfx::st(A::EprAvs, ct::Group::Pd, 8, 28000, V::Pass, 27990, ct::Reason::None, 3u << 30 | 1u << 28 | 140, 1000, true, true));
    steps.push_back(stepsfx::st(A::Scp, ct::Group::Scp, 0, 5000, scp_pass ? V::Pass : V::Fail, scp_pass ? 5010 : 0));
    if (scp_pass) steps.push_back(stepsfx::st(A::Scp, ct::Group::Scp, 0, 10000, V::Pass, 9950));
    ct::Evidence ev;
    ev.wire_rev = 3; ev.num_pdos = 5; ev.flags = ct::PpsOffer;
    rc::Identity id{.fp = 0x12345678u ^ vid, .vid = vid, .pid = 0x1234, .pdp_w = pdp_w};
    rc::Cable cable;
    cable.max_mv = cable_ma ? 20000 : 0;
    cable.max_ma = cable_ma;
    cable.flags = cable_ma ? 1 : 0;   // observed
    rc::Card c = rc::build(steps, ev, {}, id, {.fw = 0x0FCB3128, .boots = 7, .uptime_s = 60}, ct::State::Done, ct::Reason::None, cable);
    c.src_flags = src_flags;
    c.card_no = 3;
    return c;
}

static std::string notes_json(const char* name, const rc::Card& c) {
    static std::array<std::uint8_t, rc::kMaxRecord> rec{};
    const std::size_t n = rc::encode_card(rec, c);
    CHECK_COND(n > 0);
    char qc[64] = {}, scp[32] = {};
    rc::qc_label_text(c, qc, sizeof qc);
    rc::scp_note(c, scp, sizeof scp);
    const char* oppo = rc::oppo_note(c);
    // What OK on each NOTES row says on the K2 (ui_cards.cpp cards_note_toast), keyed by the row's label.
    CardNotes kinds;
    cards_notes(c, false, false, kinds);
    std::string toasts;
    for (unsigned i = 0; i < kinds.n; ++i) {
        StrBuf<48> t;
        cards_note_toast(c, kinds.kind[i], rc::deep::MiSection{}, {}, t);
        toasts += std::string(i ? ", " : "") + js(cards_note_label(kinds.kind[i])) + ": " + js(t.view());
    }
    return "    {\"name\": " + js(name) + ", \"record_hex\": \"" + hex(rec.data(), n) + "\", \"qc\": " + js(qc) + ", \"scp\": " + js(scp) +
           ", \"oppo\": " + js(oppo ? oppo : "") + ", \"toasts\": {" + toasts + "}}";
}

// The FH22 Deep run (user screenshots 2026-12-08): fixed 5-20V + EPR 28V, PPS 5-11V and 5-21V, EPR AVS 15-28V, every APDO swept (the
// 5-21V sweep folds back: a caution; the AVS sweep failed). One PPS line, one AVS line, each badge wearing the "S" in its worst sweep tone.
static std::vector<ct::Step> fh22_deep() {
    using A = ct::Algorithm;
    using V = ct::Verdict;
    using G = ct::Group;
    const std::uint32_t p1 = 3u << 30 | 110u << 17 | 50u << 8 | 100u, p2 = 3u << 30 | 210u << 17 | 50u << 8 | 100u,
                        av = 3u << 30 | 1u << 28 | 280u << 17 | 150u << 8 | 140u;
    std::vector<ct::Step> s;
    const unsigned mv[] = {5000, 9000, 15000, 20000};
    for (unsigned i = 0; i < 4; ++i) s.push_back(stepsfx::st(A::Pd3Fixed, G::Pd, std::uint8_t(i + 1), mv[i], V::Pass, mv[i] + 10, ct::Reason::None, fixed(mv[i], i == 3 ? 5000 : 3000)));
    s.push_back(stepsfx::st(A::Epr, G::Pd, 8, 28000, V::Pass, 27980, ct::Reason::None, fixed(28000, 5000)));
    for (unsigned t : {5000u, 11000u}) s.push_back(stepsfx::st(A::Pps, G::Pd, 5, t, V::Pass, t + 10, ct::Reason::None, p1, 1000, true));
    for (unsigned t : {5000u, 21000u}) s.push_back(stepsfx::st(A::Pps, G::Pd, 6, t, V::Pass, t - 10, ct::Reason::None, p2, 1000, true));
    for (unsigned t : {15000u, 28000u}) s.push_back(stepsfx::st(A::EprAvs, G::Pd, 9, t, V::Pass, t - 20, ct::Reason::None, av, 1000, true, true));
    s.push_back(stepsfx::st(A::Pps, G::Pd, 5, 11000, V::Pass, 11000, ct::Reason::None, p1, 1000, true, false, ct::kDetailSweep));
    s.push_back(stepsfx::st(A::Pps, G::Pd, 6, 21000, V::Pass, 19400, ct::Reason::Folded, p2, 1000, true, false, ct::kDetailSweep));
    s.push_back(stepsfx::st(A::EprAvs, G::Pd, 9, 28000, V::Fail, 0, ct::Reason::Timeout, av, 1000, true, true, ct::kDetailSweep));
    return s;
}

static std::string golden() {
    std::string o = "{\n  \"grids\": [\n";
    const struct { const char* name; std::vector<ct::Step> steps; std::uint16_t vid = 0; } grids[] = {
        {"example_100w", stepsfx::example_100w()}, {"pd_only_65w", stepsfx::pd_only_65w()}, {"realistic_112", stepsfx::realistic_112()},
        {"worst", stepsfx::worst()}, {"lenovo_oem", stepsfx::pd_only_65w(), 0x17EF}, {"xiaomi_oem", stepsfx::pd_only_65w(), 0x2717},
        {"fh22_deep", fh22_deep()}};
    for (std::size_t i = 0; i < std::size(grids); ++i) o += grid_json(grids[i].name, grids[i].steps, grids[i].vid) + (i + 1 < std::size(grids) ? ",\n" : "\n");
    o += "  ],\n  \"notes\": [\n";
    const struct { const char* name; rc::Card c; } cards[] = {
        {"qualcomm_qc4", notes_card(rc::kQualcommVid, 65, pps(3300, 11000, 3000), 3000, 0, false, 0)},
        {"qualcomm_qc5_pdp", notes_card(rc::kQualcommVid, 100, pps(3300, 21000, 5000), 5000, 0, false, 5000)},
        {"qualcomm_qc5_epr", notes_card(rc::kQualcommVid, 65, pps(3300, 21000, 3000), 0, 0, false, 0, true)},
        {"moto_turbo", notes_card(rc::kMotorolaVid, 125, pps(3300, 11000, 6250), 3000, 0, false, 0)},
        {"samsung_sfc3", notes_card(rc::kSamsungVid, 45, pps(3300, 21000, 3000), 3000, 0, false, 0)},
        {"samsung_sfc2", notes_card(rc::kSamsungVid, 25, pps(3300, 11000, 4050), 3000, 0, false, 5000)},
        {"samsung_sfc2_no_cable", notes_card(rc::kSamsungVid, 25, pps(3300, 11000, 4050), 3000, 0, false, 3000)},
        {"other_vid_sfc_shape", notes_card(0x2B01, 45, pps(3300, 21000, 3000), 3000, 0, false, 0)},
        {"no_pps", notes_card(rc::kQualcommVid, 30, 0, 3000, 0, false, 0)},
        {"oppo_scp_pass", notes_card(0x22D9, 65, 0, 3250, rc::kSrcOppoSvid | (90 << 1), true, 0)},
        {"scp_fail", notes_card(0x12D1, 22, 0, 2000, 40 << 1, false, 0)},
    };
    for (std::size_t i = 0; i < std::size(cards); ++i) o += notes_json(cards[i].name, cards[i].c) + (i + 1 < std::size(cards) ? ",\n" : "\n");
    o += "  ],\n  \"handover\": [";
    // Each handover outcome's toast with a 1.5 s give-up time (the card's handover word, then what the K2 says).
    static const char* kHo[] = {"not tried", "fell back", "stayed PD", "fault", "reboot", "in PD contract"};
    for (unsigned h = 0; h < std::size(kHo); ++h) {
        rc::Card c = cards[0].c;
        c.handover = static_cast<ct::HandoverOutcome>(h);
        c.handover_ds = 15;
        StrBuf<48> t;
        cards_note_toast(c, NoteKind::Handover, rc::deep::MiSection{}, {}, t);
        o += std::string(h ? ", " : "") + "[" + js(kHo[h]) + ", " + js(t.view()) + "]";
    }
    o += "],\n  \"mi_chain\": [";
    const std::uint8_t codes[] = {0, 1, 2, 4, 8, 13, 20, 21};
    for (std::size_t i = 0; i < std::size(codes); ++i)
        o += std::string(i ? ", " : "") + "[" + std::to_string(codes[i]) + ", " + js(mi_unlock::chain_text(codes[i]).view()) + "]";
    o += "],\n  \"mi_watts\": [";
    const std::uint16_t mw[][2] = {{11000, 5000}, {20000, 3300}, {11000, 6000}, {20000, 6000}, {12000, 5500}};
    for (std::size_t i = 0; i < std::size(mw); ++i) {
        rc::deep::MiMode m;
        m.mv = std::uint16_t(mw[i][0] / 100); m.ma = std::uint16_t(mw[i][1] / 50);   // the block's units
        o += std::string(i ? ", " : "") + "[" + std::to_string(mw[i][0]) + ", " + std::to_string(mw[i][1]) + ", " + std::to_string(rc::deep::mi_watts(m)) + "]";
    }
    return o + "]\n}\n";
}

int main() {
    const char* path = "tests/fixtures/web_card_golden.json";
    const std::string now = golden();
    if (std::getenv("K2_GOLDEN_WRITE")) {
        FILE* f = std::fopen(path, "w");
        CHECK_COND(f != nullptr);
        if (f) { std::fwrite(now.data(), 1, now.size(), f); std::fclose(f); }
        std::printf("wrote %s\n", path);
    } else {
        std::string was;
        if (FILE* f = std::fopen(path, "r")) {
            char b[4096];
            for (std::size_t n; (n = std::fread(b, 1, sizeof b, f)) > 0;) was.append(b, n);
            std::fclose(f);
        }
        if (was != now) std::printf("FAIL %s differs from the firmware: K2_GOLDEN_WRITE=1 ./host-build/test_web_card_golden rewrites it\n", path);
        CHECK_COND(was == now);
    }
    return test_report("test_web_card_golden");
}
