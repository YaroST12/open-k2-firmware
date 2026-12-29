// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The PD spec session (src/ui/ui_pdspec.cpp) through the real Ui and the real engine over the stub converter (tests/ui_stubs.cpp),
// started by the tool page and the remote (start: refusals, its own Rd, the status block, the result blob, the card section). The
// engine's own judging is tested in tests/test_pdspec_engine.cpp.
#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <string_view>

#include "k2/chargertest/report_card_hw.hpp"
#include "k2/chargertest/spec_section.hpp"
#include "k2/chargertest/spec_tool.hpp"
#include "k2/ui/ui.hpp"
#include "test_util.h"
#include "ramdisk.hpp"
#include "ui_stubs.h"

using namespace k2;
namespace sc = pdspec;

namespace k2::report_card::hw { extern int k2_stub_spec_busy; }
using k2::report_card::hw::k2_stub_spec_busy;
namespace k2::report_card::hw { extern int k2_stub_run_full; }
using k2::report_card::hw::k2_stub_run_full;

namespace {

// A 5 / 9 / 15 / 20 V, 3 A charger (no PPS) on a monitor-equipped K2 whose stub converter follows every Request. The transition
// recorder refuses (the stub has no ring): every timing comes from the sink's stamps and live polling.
uint32_t g_now = 1000;
void fixture() {
    g_now = 1000;   // each test starts on a fresh clock: the virtual time the earlier ones spent must not decide a later one
    g_stub = {};
    g_stub.pm_online = true; g_stub.pm.vbus_mv = 5000;
    g_stub.vbus_ceiling_mv = 20000;
    g_stub.caps.valid = true; g_stub.caps.num_pdos = 4; g_stub.caps.active_cc = 1; g_stub.caps.spec_rev = 2;
    g_stub.caps.pdos[0] = pd::decode_pdo((100u << 10) | 300);
    g_stub.caps.pdos[1] = pd::decode_pdo((180u << 10) | 300);
    g_stub.caps.pdos[2] = pd::decode_pdo((300u << 10) | 300);
    g_stub.caps.pdos[3] = pd::decode_pdo((400u << 10) | 300);
    g_stub.caps.raw_header = 0x1181;
    g_stub.sink.state = pd::SinkState::Ready; g_stub.sink.result = pd::SinkResult::Ok;
    g_stub.sink.pos = 1; g_stub.sink.mv = 5000; g_stub.sink.ps_rdy_inferred = true;
    g_stub.tc_arm_result = transcap::ArmResult::Busy;
}

void run(Ui &ui, uint32_t ms) {
    for (uint32_t t = 0; t < ms; t += 5) { g_now += 5; ui.tick(g_now); ui.store_poll(g_now, true); }   // the main loop's flash step after the tick
}
// The same with the main loop's own flash gate (main_loop.cpp: store_poll(now, may_erase)): a save writes only while the ports are free for flash.
// Hardware 2026-12-19: with ports_busy() as the gate no save between two runs of a START ever wrote ("card save gave up").
void run_main(Ui &ui, uint32_t ms) {
    for (uint32_t t = 0; t < ms; t += 5) { g_now += 5; ui.tick(g_now); ui.store_poll(g_now, !ui.flash_ports_busy()); }
}
Ui &boot(std::unique_ptr<Ui> &h) {
    h = std::make_unique<Ui>();
    h->init(g_now);
    h->set_rotation(0, g_now);
    run(*h, 20);
    return *h;
}
// Runs until the engine has finished (bounded) and the stub converter is back at 5 V.
void finish(Ui &ui) {
    for (int i = 0; i < 200 && ui.pd_spec().running(); i++) run(ui, 200);
    run(ui, 200);
}

// Started alone, as the remote does: its refusals, its own Rd, the status block and the result blob.
void test_start_alone() {
    fixture();
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    g_stub.caps.valid = false;
    CHECK_EQ(int(s.start(1u << int(sc::Family::Transitions), g_now)), int(sc::StartResult::NoCaps));
    CHECK_EQ(s.running(), false);
    CHECK_EQ(g_stub.requests, 0);
    g_stub.caps.valid = true;
    {   // A list the FIFO read garbled (UGREEN 2026-11-28: a 40.9 V fixed object in the SPR list): refused, the line stays as it was.
        const pd::Pdo keep = g_stub.caps.pdos[3];
        g_stub.caps.pdos[3] = pd::decode_pdo(818u << 10);
        CHECK_EQ(int(s.start(1u << int(sc::Family::Transitions), g_now)), int(sc::StartResult::BadCaps));
        CHECK_EQ(s.running(), false);
        CHECK_EQ(g_stub.requests, 0);
        CHECK_EQ(g_stub.hard_resets, 0);
        g_stub.caps.pdos[3] = keep;
    }
    g_stub.ext.caps_ext.valid = true;   // the source's SCEDB is read (the run asks for it when it is not)
    CHECK_EQ(int(s.start(1u << int(sc::Family::Transitions), g_now)), int(sc::StartResult::Ok));
    run(ui, 200);
    CHECK_EQ(g_stub.sce_asks, 0);
    CHECK_EQ(s.running(), true);
    CHECK_EQ(ui.ports_busy(), true);
    CHECK_EQ(int(ui.busy_why()), int(BusyWhy::PdSpec));
    CHECK_EQ(g_stub.reread_take_overs > 0, true);
    // The run presents its own Rd for its whole length (a Hard Reset's lost contract took the Rd along and the source never came
    // back, hardware 2026-11-14) and owns the line.
    CHECK_EQ(g_stub.rd_run, true);
    CHECK_EQ(g_stub.run_owner, true);
    CHECK_EQ(s.footer() != nullptr, true);
    run(ui, 3000);
    s.cancel();
    bool saw_stopping = false;
    for (int i = 0; i < 40 && s.running(); i++) {
        run(ui, 1);
        if (s.running() && s.footer() && std::string_view(s.footer()) == "PD Spec: stopping") saw_stopping = true;
    }
    CHECK_EQ(saw_stopping, true);   // the footer says "stopping", not the PPS/AVS progress text
    finish(ui);
    CHECK_EQ(s.running(), false);
    CHECK_EQ(g_stub.releases > 0, true);
    CHECK_EQ(g_stub.sink.pos, 1);
    CHECK_EQ(g_stub.pm.vbus_mv, 5000);
    CHECK_EQ(g_stub.ka_silence == pd::KaSilence::Off, true);
    CHECK_EQ(g_stub.run_owner, false);
    CHECK_EQ(g_stub.rd_run, false);   // and it gives them back
    const sc::Engine *e = s.engine();
    CHECK_EQ(e != nullptr, true);
    if (!e) return;
    CHECK_EQ(int(e->stop()), int(sc::Stop::Cancelled));
    // The status block the remote serves agrees with the engine.
    const PdSpecSession::Status st = s.status(g_now);
    CHECK_EQ(int(st.state), int(PdSpecSession::State::Finished));
    CHECK_EQ(int(st.stop), int(sc::Stop::Cancelled));
    CHECK_EQ(int(st.families), 1);
    CHECK_EQ(st.passes + st.fails + st.skips, int(sc::kChecks));
    CHECK_EQ(st.blob_len, int(sc::blob_len(e->trans().size(), e->passes().size(), false, true)));   // the provenance tail ends it
    std::array<std::uint8_t, 4> magic{};
    CHECK_EQ(s.result_read(0, magic), size_t(4));
    CHECK_EQ(magic[0], 'P'); CHECK_EQ(magic[3], '3');
}

// A list that moves a level after the settle window ends the run; the old and the new list ride in the result blob (header byte 23 = 1,
// then the 68-byte trailer), and the status block's length counts it. A list that only offers more current goes on.
void test_a_changed_list_stops_with_the_record() {
    for (const bool more_current : {true, false}) {
        fixture();
        g_stub.ext.caps_ext.valid = true;
        std::unique_ptr<Ui> h; Ui &ui = boot(h);
        PdSpecSession &s = ui.pd_spec();
        CHECK_EQ(int(s.start(1u << int(sc::Family::Transitions), g_now)), int(sc::StartResult::Ok));
        run(ui, 3000);   // past the 1 s window
        CHECK_EQ(s.running(), true);
        const std::uint32_t old_raw = g_stub.caps.pdos[3].raw;
        g_stub.caps.pdos[3] = pd::decode_pdo(more_current ? ((400u << 10) | 500) : ((240u << 10) | 300));   // 20 V 5 A / 12 V 3 A
        ++g_stub.caps.rx_count;
        if (more_current) run(ui, 200);
        if (more_current) {
            CHECK_EQ(s.running(), true);
            s.cancel();
            finish(ui);
            CHECK_EQ(s.engine()->caps_change() == nullptr, true);
            continue;
        }
        // The list change is an event: the run ends as a finished segment (Done), its record carries the change, and the next segment
        // follows its save on the new list.
        for (int i = 0; i < 4000 && !s.segment_pending(); i++) run(ui, 5);
        CHECK_EQ(s.segment_pending(), true);
        const sc::Engine *e = s.engine();
        CHECK_EQ(e != nullptr, true);
        if (!e) return;
        CHECK_EQ(int(e->stop()), int(sc::Stop::Done));
        CHECK_EQ(e->continues(), true);
        const sc::CapsChange *c = e->caps_change();
        CHECK_EQ(c != nullptr, true);
        if (!c) return;
        CHECK_EQ(c->cont, true);
        const PdSpecSession::Status st = s.status(g_now);
        const std::size_t pl = e->probe_lists().size();
        CHECK_EQ(st.blob_len, int(sc::blob_len(e->trans().size(), e->passes().size(), true, true, pl, true)));
        std::vector<std::uint8_t> b(st.blob_len);
        CHECK_EQ(s.result_read(0, b), b.size());
        CHECK_EQ(int(b[23]), 1);
        const std::size_t t = b.size() - sc::kSegBytes - std::max<std::size_t>(pl, sc::kPlEmpty) - sc::kProvBytes - sc::kFpBytes - sc::kChangeBytes;
        CHECK_EQ(int(b[t]), int(sc::ChgWhy::Voltage));
        CHECK_EQ(int(b[t + 2]), 4);   // the position
        CHECK_EQ(int(b[t + 7]), 1);   // continued
        const auto w = [&](std::size_t o) { return std::uint32_t(b[o] | b[o + 1] << 8 | b[o + 2] << 16 | std::uint32_t(b[o + 3]) << 24); };
        CHECK_EQ(w(t + 12 + 3 * 4), old_raw);
        CHECK_EQ(w(t + 12 + 7 * 4 + 3 * 4), g_stub.caps.pdos[3].raw);
        const std::size_t g = b.size() - sc::kSegBytes;   // the segment tag
        CHECK_EQ(int(b[g]), 1);       // flags: the next segment follows
        CHECK_EQ(int(b[g + 1]), 0);   // the first segment
        CHECK_EQ(w(g + 9) != 0, true);    // its list id
        CHECK_EQ(w(g + 13) != 0, true);   // the one it ended on
        CHECK_EQ(w(g + 9) != w(g + 13), true);
        const std::uint16_t before = s.run_no();
        for (int i = 0; i < 400 && s.segment_pending(); i++) run(ui, 200);
        CHECK_EQ(s.segment_pending(), false);
        CHECK_EQ(s.running(), true);                   // the next segment is on the new list
        CHECK_EQ(int(s.run_no()), int(before) + 1);
        CHECK_COND(s.card_no() != 0);
        std::vector<std::uint8_t> saved(b.size());   // the finished segment is the card's saved run, whole, with its tag
        for (std::size_t off = 0; off < saved.size();) {
            const std::size_t n = report_card::hw::run_read(s.card_no(), off, std::span<std::uint8_t>(saved).subspan(off, std::min<std::size_t>(48, saved.size() - off)));
            if (n == 0) break;
            off += n;
        }
        CHECK_COND(saved == b);
        s.cancel();
        finish(ui);
    }
}

// A source whose SCEDB nobody read is asked for it by the run itself (Get_Source_Cap_Extended, a few times), then the run goes on;
// the answer, once in, stops the asks.
void test_the_run_asks_for_the_scedb() {
    fixture();
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    CHECK_EQ(int(s.start(1u << int(sc::Family::Transitions), g_now)), int(sc::StartResult::Ok));
    run(ui, 1000);
    CHECK_EQ(g_stub.sce_asks, int(sc::kSceAttempts));   // never answered: the attempts, no more
    CHECK_EQ(s.running(), true);                         // and the run went on
    s.cancel();
    finish(ui);
    fixture();
    std::unique_ptr<Ui> h2; Ui &ui2 = boot(h2);
    PdSpecSession &s2 = ui2.pd_spec();
    CHECK_EQ(int(s2.start(1u << int(sc::Family::Transitions), g_now)), int(sc::StartResult::Ok));
    run(ui2, 100);
    g_stub.ext.caps_ext.valid = true;   // the answer lands
    run(ui2, 1000);
    CHECK_COND(g_stub.sce_asks >= 1 && g_stub.sce_asks < int(sc::kSceAttempts));
    s2.cancel();
    finish(ui2);
}

// The recorder is not free when a step wants it. A frozen capture nobody waits for (the charger test never kept it) is taken over; a kept
// one waiting for its write, or a recording another tool runs (a manual arm / a capture in its post window), is left alone and the
// engine times from the stamps. Inside the charger test an Armed leftover of an earlier row is the run's own and is dropped.
struct Held { transcap::State st; bool keep; };
int arms_with_recorder_held(Held h) {
    fixture();
    g_stub.tc_arm_result = transcap::ArmResult::Ok;
    g_stub.tc_state = h.st; g_stub.tc_keep_pending = h.keep;
    std::unique_ptr<Ui> hd; Ui &ui = boot(hd);
    PdSpecSession &s = ui.pd_spec();
    const auto r = s.start(1u << int(sc::Family::Transitions), g_now);
    CHECK_EQ(int(r), int(sc::StartResult::Ok));
    run(ui, 3000);
    s.cancel();
    finish(ui);
    return g_stub.tc_arms;
}
void test_capture_takes_over_only_what_nobody_waits_for() {
    using transcap::State;
    CHECK_EQ(arms_with_recorder_held({State::Off, false}) >= 1, true);      // free: the usual path
    CHECK_EQ(arms_with_recorder_held({State::Frozen, false}) >= 1, true);   // finished, never kept (hardware 2026-11-17)
    CHECK_EQ(arms_with_recorder_held({State::Frozen, true}), 0);            // waiting for its flash write
    CHECK_EQ(arms_with_recorder_held({State::Armed, false}), 0);            // someone else is recording
    CHECK_EQ(arms_with_recorder_held({State::Post, false}), 0);
}
// A refused capture turns every waveform check into "capture busy": the log names who holds the RAM, once a run (hardware 2026-12-29: the
// sniffer kept it after a SuperVOOC step and nothing said so).
void test_a_refused_capture_names_the_holder_once_a_run() {
    fixture();   // arm() answers Busy
    g_stub.ram_owner = mode_ram::Tenant::Sniff;
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    const std::string line = "[PDSPEC] capture refused (busy): shared RAM held by D+/D- sniffer";
    for (int n = 1; n <= 2; ++n) {
        g_stub.log_text.clear();
        CHECK_EQ(int(s.start(1u << int(sc::Family::Transitions), g_now)), int(sc::StartResult::Ok));
        run(ui, 4000);   // several steps
        s.cancel();
        finish(ui);
        const std::size_t at = g_stub.log_text.find(line);
        CHECK_COND(at != std::string::npos && g_stub.log_text.find("capture refused", at + line.size()) == std::string::npos);
    }
}


}  // namespace

// A Done standalone run puts its section on the charger's card (a card the test never made is created); a stopped run saves nothing; a
// store that cannot write yet is asked again.
void test_the_result_goes_on_the_card() {
    fixture();
    stub_cards_reset();
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    const std::uint8_t one = 1u << int(sc::Family::Transitions);
    const std::uint8_t pps = 1u << int(sc::Family::Pps);   // the fixture source has no PPS: this run ends at once, every check skipped
    // Cancelled: nothing saved.
    CHECK_EQ(int(s.start(one, g_now)), int(sc::StartResult::Ok));
    CHECK_EQ(int(s.save()), int(PdSpecSession::Save::None));
    run(ui, 3000);
    s.cancel();
    finish(ui);
    CHECK_EQ(int(s.save()), int(PdSpecSession::Save::None));
    report_card::Card c;
    CHECK_EQ(report_card::hw::list({&c, 1}), size_t(0));
    // Done, with the store busy for a few passes first.
    k2_stub_spec_busy = 5;
    CHECK_EQ(int(s.start(pps, g_now)), int(sc::StartResult::Ok));
    for (int i = 0; i < 400 && s.running(); i++) run(ui, 200);
    CHECK_EQ(int(s.engine()->stop()), int(sc::Stop::Done));
    run(ui, 200);
    CHECK_EQ(int(s.save()), int(PdSpecSession::Save::Saved));
    CHECK_EQ(k2_stub_spec_busy, 0);
    const report_card::Identity id = live_card_identity();
    CHECK_EQ(id.fp != 0, true);
    CHECK_EQ(report_card::hw::find(id.fp, c), true);
    CHECK_EQ(c.card_no, s.card_no());
    CHECK_EQ(report_card::hw::has_spec(c.card_no), true);
    std::array<std::uint8_t, report_card::kMaxSpecStore> buf{};
    const std::size_t blen = report_card::hw::spec_blob(c.card_no, buf);
    CHECK_EQ(int(specsec::wire_version(buf.data(), blen)), int(specsec::rec::kVer));   // cells by id, the matrix and the provenance
    CHECK_EQ(specsec::wire_prov(buf.data(), blen).size(), specsec::kToolProv);
    // The stored section reads back through the decoder the card page, remote and QR use: the run's end, and every check's verdict.
    specsec::ToolResult back{};
    CHECK_COND(specsec::from_wire(buf.data(), blen, back));
    CHECK_EQ(int(back.end), int(specsec::End::Done));
    CHECK_EQ(int(back.meta.seq), 1);   // the store numbered it
    CHECK_EQ(int(back.meta.families), int(s.engine()->fam_mask()));   // the run's family mask and heard revision ride in the head
    CHECK_EQ(int(back.meta.rev), int(s.engine()->heard_rev()));
    std::array<std::uint8_t, specsec::kToolWireBytes> want{};
    specsec::ToolMeta m = back.meta;
    m.seq = 0;
    const std::size_t wn = specsec::rec_from_engine(*s.engine(), specsec::End::Done, 0, s.engine()->release_unconfirmed(), m,
                                                    specsec::wire_prov(buf.data(), blen), want);
    CHECK_EQ(wn, blen);
    auto numbered = want;
    specsec::put_seq(numbered.data(), wn, 1);
    CHECK_COND(std::equal(numbered.begin(), numbered.begin() + std::ptrdiff_t(wn), buf.begin()));   // as the engine wrote it, numbered by the store
    for (std::size_t i = 0; i < specsec::kToolCells; ++i) {
        CHECK_EQ(specsec::get_fails(buf.data(), blen, i), s.engine()->agg(specsec::kToolOrder[i]).fails);
        CHECK_EQ(int(back.cells[i].verdict()), int(specsec::cell_of(specsec::kToolOrder[i], s.engine()->agg(specsec::kToolOrder[i])).verdict()));
    }
    // The share record of the same run: end Done, no stop reason, the same head, the same cells; no provenance.
    std::array<std::uint8_t, 700> share{};
    const std::size_t sn = s.share_record(share);
    CHECK_EQ(int(share[0]), int(specsec::rec::kVer));
    CHECK_EQ(int(share[1] & 0x7F), int(specsec::End::Done));
    CHECK_EQ(int(share[2]), 0);
    CHECK_EQ(int(share[3] | share[4] << 8), int(back.meta.families));
    CHECK_EQ(sn, blen - specsec::kToolProv);
    {
        specsec::rec::Index ix;
        CHECK_COND(specsec::rec::parse(share.data(), sn, ix));
        CHECK_EQ(ix.prov_at, 0u);
        for (std::size_t id = 0; id < sc::kChecks; ++id) {
            std::uint16_t f = 0;
            CHECK_COND(specsec::rec::cell(share.data(), sn, id, &f) == specsec::cell_of(sc::Check(id), s.engine()->agg(sc::Check(id))));
            CHECK_EQ(f, s.engine()->agg(sc::Check(id)).fails);   // the engine's count, as it ran
        }
    }
    // A check past 255 fails (a PPS step failing every poll of a long run): the record keeps the count and the score the device shows.
    {
        auto& agg = const_cast<sc::Agg&>(s.engine()->agg(sc::Check::PpsPsRdy));
        agg.n = 700; agg.fails = 624;
        CHECK_EQ(int(s.engine()->agg(sc::Check::PpsPsRdy).fails), 624);
        const std::size_t big = s.share_record(share);
        std::uint16_t f = 0;
        specsec::rec::cell(share.data(), big, std::size_t(sc::Check::PpsPsRdy), &f);
        CHECK_EQ(int(f), 624);
        agg.n = 0; agg.fails = 0;
    }
    // The fallback chain (docs/features/QR_SHARE.md "PD Spec record"): the record with its matrix as long as the buffer holds it, then without
    // the matrix, then version 3. The PD Spec page builds it in the page arena's lent tail, a two-part link's 1200 B.
    {
        CHECK_EQ(ShareRecord::kLend, qrshare::link::kMaxPartsRecord);
        std::array<std::uint8_t, 1400> big{};
        specsec::rec::Index ix;
        const std::size_t plain = s.share_record(big);   // this run measured no PDO columns: an empty matrix
        CHECK_COND(specsec::rec::parse(big.data(), plain, ix));
        const std::size_t v3 = s.share_record(std::span<std::uint8_t>(big).first(plain - 1));
        CHECK_COND(v3 != 0 && v3 < plain && big[0] == 3);   // version 3 (cells in grid order): the last form
        // Every check measured at its widest over an 11-PDO list: past one code (659 B), the share buffer still takes it with its
        // matrix, and the view opens it as a two-part link; a buffer one byte short of that drops the matrix.
        std::array<sc::Agg, sc::kChecks> saved{};
        auto& mx = const_cast<sc::Matrix&>(s.engine()->matrix());
        const sc::Matrix saved_mx = mx;
        mx = {};
        for (std::size_t c = 0; c < sc::kCols; ++c) mx.kinds |= std::uint32_t(c < 6 ? sc::kColKindFix : c < 8 ? sc::kColKindPps : sc::kColKindAvs) << (2 * c);
        for (std::size_t id = 0; id < sc::kChecks; ++id) saved[id] = s.engine()->agg(sc::Check(id));
        for (std::size_t id = 0; id < sc::kChecks; ++id) {   // widen in id order while the record still fits the share buffer
            auto& agg = const_cast<sc::Agg&>(s.engine()->agg(sc::Check(id)));
            const sc::Matrix before = mx;
            for (std::size_t col = 0; col < sc::kCols; ++col) mx.add(sc::Check(id), std::uint8_t(col + 1), (id + col) % 4 == 0);
            if (sc::kDefs[id].fam != 'C') {   // the caps words stay as the run found them
                agg.n = std::uint16_t(30000 + id); agg.fails = std::uint16_t(20000 + id); agg.worst = 300000 + std::int32_t(id) * 977;
                agg.lo = -310000 - std::int32_t(id); agg.hi = 320000 + std::int32_t(id) * 3; agg.a = std::uint8_t(200 + id); agg.b = 250;
                agg.skip = sc::Skip::None; agg.worst_failed = true;
            }
            const std::size_t n = s.share_record(big);
            if (n > ShareRecord::kLend || !specsec::rec::parse(big.data(), n, ix) || ix.matrix_at == 0) { agg = saved[id]; mx = before; break; }
        }
        const std::size_t with = s.share_record(big);
        CHECK_COND(specsec::rec::parse(big.data(), with, ix) && ix.matrix_at != 0 && ix.matrix_at < with);
        const std::size_t without = s.share_record(std::span<std::uint8_t>(big).first(with - 1));
        CHECK_COND(without != 0 && without < with && specsec::rec::parse(big.data(), without, ix) && ix.matrix_at == 0);
        const std::size_t wide = s.share_record(ui.share_lend());
        CHECK_EQ(wide, with);
        CHECK_COND(wide > qrshare::link::kMaxRecord && wide <= ShareRecord::kLend);
        CHECK_COND(s.share_record(ui.share_buffer()) <= ShareRecord::kBuffer);   // the one-code buffer: the chain drops the matrix
        CHECK_COND(ui.open_share(qrshare::Type::PdSpec, qrshare::kSchemaPdSpec, "PD Spec", wide, g_now));
        CHECK_EQ(int(ui.share().link_parts()), ui.share().record().size() <= qrshare::link::kMaxRecord ? 1 : 2);
        std::printf("  wide run: %zu B with its matrix (%zu B without), %zu B as carried%s, %u link code(s)\n", with, without,
                    ui.share().record().size(), ui.share().packed() ? " (LZ4)" : "", ui.share().link_parts());
        ui.on_button(Button::Back, ButtonEvent::Short, g_now);
        for (std::size_t id = 0; id < sc::kChecks; ++id) const_cast<sc::Agg&>(s.engine()->agg(sc::Check(id))) = saved[id];
        mx = saved_mx;
    }
    // A second run goes to the same card; its outcome is the saved run's, so it is counted (the card keeps its run since 2026-12-19).
    CHECK_EQ(int(s.start(pps, g_now)), int(sc::StartResult::Ok));
    CHECK_EQ(int(s.save()), int(PdSpecSession::Save::None));
    for (int i = 0; i < 400 && s.running(); i++) run(ui, 200);
    run(ui, 200);
    CHECK_EQ(int(s.save()), int(PdSpecSession::Save::Same));
    CHECK_EQ(c.card_no, s.card_no());
}

// The full run (the blob the remote's read serves) goes into the card's run file, byte for byte what RAM holds; it outlives the RAM
// result. A store that refuses it (storage full) leaves the section, says Partial and sets status bit7.
static std::vector<std::uint8_t> ram_blob(const PdSpecSession& s) {
    std::vector<std::uint8_t> b(s.blob_len());
    for (std::size_t off = 0; off < b.size();) off += s.result_read(off, std::span<std::uint8_t>(b).subspan(off, std::min<std::size_t>(48, b.size() - off)));
    return b;
}
static std::vector<std::uint8_t> file_blob(std::uint16_t no) {
    std::vector<std::uint8_t> b(report_card::hw::run_size(no));
    for (std::size_t off = 0; off < b.size();) {
        const std::size_t n = report_card::hw::run_read(no, off, std::span<std::uint8_t>(b).subspan(off, std::min<std::size_t>(48, b.size() - off)));
        if (n == 0) break;
        off += n;
    }
    return b;
}
// The save takes one flash write a main-loop pass (Ui::store_poll, the main loop's flash step): a new card, then its section, then the run
// file; nothing in the UI tick.
void test_the_save_is_one_write_a_pass() {
    fixture();
    stub_cards_reset();
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    CHECK_EQ(int(s.start(1u << int(sc::Family::Pps), g_now)), int(sc::StartResult::Ok));   // the fixture has no PPS: Done at once
    for (int i = 0; i < 400000 && (s.running() || i < 400); i++) { g_now += 5; ui.tick(g_now); }   // the tick alone saves nothing
    CHECK_EQ(int(s.engine()->stop()), int(sc::Stop::Done));
    CHECK_EQ(int(s.save()), int(PdSpecSession::Save::Pending));
    const report_card::Identity id = live_card_identity();
    report_card::Card c;
    CHECK_EQ(report_card::hw::find(id.fp, c), false);
    CHECK_EQ(ui.store_poll(g_now, false), false);   // a pass the link was busy or another writer took: nothing
    CHECK_EQ(report_card::hw::find(id.fp, c), false);
    CHECK_EQ(ui.store_poll(g_now, true), true);   // pass 1: the card
    CHECK_EQ(report_card::hw::find(id.fp, c), true);
    CHECK_EQ(report_card::hw::has_spec(c.card_no), false);
    CHECK_EQ(int(s.save()), int(PdSpecSession::Save::Pending));
    CHECK_EQ(ui.store_poll(g_now, true), true);   // pass 2: the section
    CHECK_EQ(report_card::hw::has_spec(c.card_no), true);
    CHECK_EQ(int(s.save()), int(PdSpecSession::Save::RunPending));
    CHECK_EQ(ui.store_poll(g_now, true), true);   // pass 3: the run file (kept: every card with a section keeps its run since 2026-12-19)
    CHECK_EQ(int(s.save()), int(PdSpecSession::Save::Saved));
    CHECK_EQ(s.card_no(), c.card_no);
    CHECK_EQ(ui.store_poll(g_now, true), false);  // nothing owed
}

// The save as the K2 makes it (report_card::hw::Scope: each write over several passes, one flash step a pass, Again between): the same
// card, section and run file as the whole save, the clock moving between passes (a new card's uptime and the provenance are latched
// at the run's end); a pass holds one flash step (RAM disk cost model; a metadata compaction is the residual). A new START part way
// through drops the write under way: the stored section stays the old one.
void test_the_stepped_save_matches_the_whole_save() {
    fixture();
    stub_cards_reset();
    report_card::hw::k2_stub_card_stepped = true;
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    const std::uint8_t one = 1u << int(sc::Family::Pps);   // the fixture has no PPS: Done at once
    double worst = 0;
    int slow = 0, most = 0;
    const auto save = [&](int stop_after) {
        CHECK_EQ(int(s.start(one, g_now)), int(sc::StartResult::Ok));
        for (int i = 0; i < 400000 && (s.running() || i < 400); i++) { g_now += 5; ui.tick(g_now); }
        CHECK_EQ(int(s.save()), int(PdSpecSession::Save::Pending));
        int passes = 0;
        for (; passes < 2000; ++passes) {
            if (passes == stop_after) return passes;
            g_now += 5;
            ui.tick(g_now);
            stub_card_cost_reset();
            const bool wrote = ui.store_poll(g_now, true);
            worst = std::max(worst, stub_card_cost_ms());
            slow += stub_card_cost_ms() > k2test::RamDisk::kEraseMs + 128 * k2test::RamDisk::kHalfwordMs;   // past an erase and a window
            if (!wrote && s.save() != PdSpecSession::Save::Pending && s.save() != PdSpecSession::Save::RunPending) break;
        }
        most = std::max(most, passes);
        CHECK_EQ(report_card::hw::busy(), false);
        return passes;
    };
    // The first run's run file meets a full volume (the section is in): the next run has no saved run to match, so it writes in full.
    report_card::hw::k2_stub_run_full = 1;
    save(-1);
    CHECK_EQ(int(s.save()), int(PdSpecSession::Save::Partial));
    CHECK_EQ(report_card::hw::has_spec(s.card_no()), true);
    report_card::Card c;
    CHECK_EQ(report_card::hw::get(s.card_no(), c), true);
    CHECK_EQ(c.id.fp, live_card_identity().fp);
    c.group[0].verdict = report_card::GV::Pass;
    CHECK_EQ(int(report_card::hw::put(c)), int(report_card::Err::Ok));
    std::array<report_card::Card, report_card::kMaxCards + 2> buf;
    std::array<std::uint8_t, report_card::kMaxSpecStore> before{};
    const std::size_t bn = report_card::hw::spec_blob(c.card_no, before);
    CHECK_EQ(bn != 0, true);
    CHECK_EQ(save(2) == 2, true);   // part way through the section's write
    CHECK_EQ(report_card::hw::busy(), true);
    {   // meanwhile another write waits (the charger test's card), reads see the stored card and section
        report_card::Card x = c, prev;
        bool had = false;
        x.group[1].verdict = report_card::GV::Pass;
        CHECK_EQ(int(report_card::hw::put(x, prev, had)), int(report_card::Err::Busy));
        CHECK_EQ(report_card::hw::list(buf), 1u);
        std::array<std::uint8_t, report_card::kMaxSpecStore> now{};
        CHECK_EQ(report_card::hw::spec_blob(c.card_no, now), bn);
        CHECK_EQ(std::equal(now.begin(), now.begin() + std::ptrdiff_t(bn), before.begin()), true);
    }
    save(-1);   // the new START dropped it; this run's save goes through
    CHECK_EQ(int(s.save()), int(PdSpecSession::Save::Saved));
    CHECK_EQ(s.card_no(), c.card_no);
    const auto ram = ram_blob(s);
    CHECK_EQ(ram.size() > 1000, true);
    CHECK_COND(file_blob(s.card_no()) == ram);
    CHECK_EQ(report_card::hw::list(buf), 1u);
    // a save that stops making calls (a busy link) loses its write to the next writer after kStaleMs: the files as they were
    auto other = ram;   // a different stored outcome: the next run writes its section and run file again
    other[sc::kBlobHeader] ^= 1;
    const auto put = [](void* x, std::size_t off, std::span<std::uint8_t> out) {
        const auto& v = *static_cast<const std::vector<std::uint8_t>*>(x);
        std::memcpy(out.data(), v.data() + off, out.size());
    };
    CHECK_EQ(int(report_card::hw::put_run(c.card_no, other.size(), put, &other)), int(report_card::Err::Ok));
    CHECK_EQ(save(2) == 2, true);
    CHECK_EQ(report_card::hw::busy(), true);
    report_card::Card y = c, prev;
    bool had = false;
    CHECK_EQ(int(report_card::hw::put(y, prev, had)), int(report_card::Err::Busy));
    g_stub.ms += report_card::kStaleMs;
    CHECK_EQ(report_card::hw::busy(), true);
    CHECK_EQ(int(report_card::hw::put(y, prev, had)), int(report_card::Err::Ok));   // the stale write dropped, this one in
    CHECK_EQ(report_card::hw::busy(), false);
    CHECK_COND(file_blob(c.card_no) == other);
    std::printf("  stepped PD Spec save: at most %d passes, worst pass %.1f ms, %d passes over an erase and a window (RAM disk cost model)\n", most, worst, slow);
    CHECK_EQ(slow <= 2, true);   // the metadata compactions only
    report_card::hw::k2_stub_card_stepped = false;
}

// The give-up clock runs on passes that may not write (a busy link, another writer's pass): a save that never gets one ends Failed, or
// Partial once its section is in.
void test_the_save_gives_up_on_a_busy_link() {
    fixture();
    stub_cards_reset();
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    const auto done = [&] {
        CHECK_EQ(int(s.start(1u << int(sc::Family::Pps), g_now)), int(sc::StartResult::Ok));
        for (int i = 0; i < 400000 && (s.running() || i < 400); i++) { g_now += 5; ui.tick(g_now); }
        CHECK_EQ(int(s.engine()->stop()), int(sc::Stop::Done));
    };
    const auto busy = [&](uint32_t ms) { for (uint32_t t = 0; t < ms; t += 20) { g_now += 20; ui.tick(g_now); ui.store_poll(g_now, false); } };
    done();
    busy(kSaveGiveUpMs - 1000);
    CHECK_EQ(int(s.save()), int(PdSpecSession::Save::Pending));
    busy(2000);
    CHECK_EQ(int(s.save()), int(PdSpecSession::Save::Failed));
    report_card::Card c;
    CHECK_EQ(report_card::hw::find(live_card_identity().fp, c), false);
    done();
    CHECK_EQ(ui.store_poll(g_now, true), true);   // the card
    CHECK_EQ(ui.store_poll(g_now, true), true);   // the section
    CHECK_EQ(int(s.save()), int(PdSpecSession::Save::RunPending));
    busy(kSaveGiveUpMs + 1000);
    CHECK_EQ(int(s.save()), int(PdSpecSession::Save::Partial));
}

// A new card made at the card cap owes the cap even when its section never follows (the charger test took the result first).
void test_a_new_card_at_the_cap_is_trimmed_without_its_section() {
    fixture();
    stub_cards_reset();
    for (unsigned i = 1; i <= report_card::kMaxCards; ++i) {
        report_card::Card c;
        c.id.fp = 0x5000 + i; c.fw = 0xABCD; c.uptime_s = i;
        c.group[0] = {report_card::GV::Pass, 9000, 0, 0};
        CHECK_EQ(int(report_card::hw::put(c)), int(report_card::Err::Ok));
    }
    std::array<report_card::Card, report_card::kMaxCards + 2> buf;
    CHECK_EQ(report_card::hw::list(buf), std::size_t(report_card::kMaxCards));
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    CHECK_EQ(int(s.start(1u << int(sc::Family::Pps), g_now)), int(sc::StartResult::Ok));
    for (int i = 0; i < 400000 && (s.running() || i < 400); i++) { g_now += 5; ui.tick(g_now); }
    CHECK_EQ(ui.store_poll(g_now, true), true);   // the new card: one over the cap
    CHECK_EQ(report_card::hw::list(buf), std::size_t(report_card::kMaxCards + 1));
    s.yield_record();
    CHECK_EQ(int(s.save()), int(PdSpecSession::Save::Failed));
    CHECK_EQ(ui.store_poll(g_now, true), true);   // the cap
    CHECK_EQ(report_card::hw::list(buf), std::size_t(report_card::kMaxCards));
    CHECK_EQ(ui.store_poll(g_now, true), false);
}

void test_the_full_run_goes_in_a_run_file() {
    fixture();
    stub_cards_reset();
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    const std::uint8_t one = 1u << int(sc::Family::Pps);   // the fixture has no PPS: Done at once, every check skipped
    const auto run_once = [&] {
        CHECK_EQ(int(s.start(one, g_now)), int(sc::StartResult::Ok));
        for (int i = 0; i < 2000 && s.running(); i++) run(ui, 200);
        CHECK_EQ(int(s.engine()->stop()), int(sc::Stop::Done));
        run(ui, 200);
    };
    // Storage full on a charger with no scan: the section is in, the run is not; the page and the remote say so.
    k2_stub_run_full = 1;
    run_once();
    CHECK_EQ(int(s.save()), int(PdSpecSession::Save::Partial));
    CHECK_EQ(k2_stub_run_full, 0);
    CHECK_EQ(int(s.status(g_now).flags & 0x80), 0x80);
    CHECK_EQ(int(s.status(g_now).save), int(PdSpecSession::kSavePartial));
    CHECK_EQ(s.run_full(), true);
    CHECK_EQ(report_card::hw::has_spec(s.card_no()), true);
    CHECK_EQ(report_card::hw::run_size(s.card_no()), 0u);
    // Room again: the tool's own card (no scan on it) keeps the run, the RAM blob byte for byte (since 2026-12-19).
    run_once();
    CHECK_EQ(int(s.save()), int(PdSpecSession::Save::Saved));
    CHECK_EQ(int(s.status(g_now).save), int(PdSpecSession::kSaveSaved));
    const auto ram = ram_blob(s);
    CHECK_EQ(ram.size() > 1000, true);
    CHECK_EQ(ram[0] == 'P' && ram[1] == 'S' && ram[2] == 'C', true);
    CHECK_COND(file_blob(s.card_no()) == ram);
    CHECK_EQ(int(s.status(g_now).flags & 0x80), 0);
    // A scan of that charger lands on the card and keeps the run.
    report_card::Card c;
    CHECK_EQ(report_card::hw::get(s.card_no(), c), true);
    c.group[0].verdict = report_card::GV::Pass;
    CHECK_EQ(int(report_card::hw::put(c)), int(report_card::Err::Ok));
    CHECK_COND(file_blob(s.card_no()) == ram);
    // The same outcome again: counted, nothing written (no section, no run file).
    const auto gen = report_card::hw::generation();
    run_once();
    CHECK_EQ(int(s.save()), int(PdSpecSession::Save::Same));
    CHECK_EQ(int(s.seen()), 2);
    run_once();
    CHECK_EQ(int(s.seen()), 3);
    CHECK_EQ(int(s.status(g_now).save), int(PdSpecSession::kSaveSame));
    CHECK_EQ(int(s.status(g_now).seen), 3);
    CHECK_EQ(int(s.status(g_now).flags & 0x80), 0);
    CHECK_EQ(report_card::hw::generation(), gen);
    CHECK_COND(file_blob(s.card_no()) == ram);
    // A different stored outcome (one verdict flipped in the file): the next run replaces it and its count starts again.
    auto other = ram;
    other[sc::kBlobHeader] ^= 1;
    const auto put = [](void* c, std::size_t off, std::span<std::uint8_t> out) {
        const auto& v = *static_cast<const std::vector<std::uint8_t>*>(c);
        std::memcpy(out.data(), v.data() + off, out.size());
    };
    CHECK_EQ(int(report_card::hw::put_run(s.card_no(), other.size(), put, &other)), int(report_card::Err::Ok));
    CHECK_COND(file_blob(s.card_no()) == other);
    run_once();
    CHECK_EQ(int(s.save()), int(PdSpecSession::Save::Saved));
    CHECK_COND(file_blob(s.card_no()) == ram);
    run_once();
    CHECK_EQ(int(s.save()), int(PdSpecSession::Save::Same));
    CHECK_EQ(int(s.seen()), 2);
}

// A run of a part of the families never replaces a card's full run (user decision 2026-12-28). A stored record is judged by its family
// mask, whatever firmware wrote it.
void test_a_part_run_keeps_the_full_one() {
    fixture();
    stub_cards_reset();
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    g_stub.caps.num_pdos = 1;                                 // 5 V alone: a run of every family has nothing to step and ends Done
    const std::uint16_t part = 1u << int(sc::Family::Pps);   // the fixture has no PPS: Done at once, every check skipped
    const auto run_fam = [&](std::uint16_t families) {
        CHECK_EQ(int(s.start(families, g_now)), int(sc::StartResult::Ok));
        for (int i = 0; i < 6000 && s.running(); i++) run(ui, 200);
        CHECK_EQ(int(s.engine()->stop()), int(sc::Stop::Done));
        run(ui, 400);
    };
    const auto section = [&] {
        std::vector<std::uint8_t> b(report_card::kMaxSpecStore);
        b.resize(report_card::hw::spec_blob(s.card_no(), b));
        return b;
    };
    run_fam(part);                                            // a card with no run takes a part
    CHECK_EQ(int(s.save()), int(PdSpecSession::Save::Saved));
    const std::uint16_t card = s.card_no();
    run_fam(0);                                               // a full run replaces it
    CHECK_EQ(int(s.save()), int(PdSpecSession::Save::Saved));
    const auto full = section();
    const auto file = file_blob(card);
    const auto gen = report_card::hw::generation();
    run_fam(0x3F);                                            // the six boxes of an older client: no EPR AVS window, still a part
    CHECK_EQ(int(s.save()), int(PdSpecSession::Save::Kept));
    run_fam(part);
    CHECK_EQ(int(s.save()), int(PdSpecSession::Save::Kept));
    CHECK_EQ(int(s.status(g_now).save), int(PdSpecSession::kSaveKept));
    CHECK_EQ(int(s.status(g_now).flags & 0x80), 0);           // nothing went wrong
    CHECK_EQ(int(s.card_no()), int(card));
    CHECK_COND(section() == full);
    CHECK_COND(file_blob(card) == file);
    CHECK_EQ(report_card::hw::generation(), gen);
    CHECK_EQ(s.run_card(s.run_rows() - 1), 0);                // this run is not on the card
    CHECK_EQ(s.result_ready(), true);                         // shown and shared from RAM
    CHECK_COND(s.share_record(ui.share_buffer()) != 0);
    run_fam(0);                                               // the full one again: counted as before
    CHECK_EQ(int(s.save()), int(PdSpecSession::Save::Same));

    // Records of older firmware on the card: version 5 with a mask of six family bits, and version 1, which had none.
    static specsec::ToolWire old{};
    static std::size_t old_len = 0;
    const auto seed = [&](std::uint16_t families, bool v1) {
        specsec::ToolResult r{};
        r.meta.families = families;
        const std::size_t n = specsec::to_wire(r, old);
        old_len = v1 ? specsec::kToolWireV1 : n;
        const auto fill = [](void *, std::span<std::uint8_t> out) {
            std::memcpy(out.data(), old.data(), old_len);
            return old_len;
        };
        CHECK_EQ(int(report_card::hw::spec_section(card, fill, nullptr)), int(report_card::Err::Ok));
    };
    const struct { std::uint16_t families; bool v1, kept; } cases[] = {
        {0x3F, false, true},                                  // every family of the first masks
        {0, false, true},                                     // 0 = all
        {0, true, true},                                      // version 1: there were no parts
        {0x01, false, false},                                 // one family of the first masks
        {static_cast<std::uint16_t>(sc::kFamAll & ~sc::kFamAvs), false, false},
        {sc::kFamAll, false, true},
        {static_cast<std::uint16_t>(sc::kFamAll & ~sc::kFamEprAvs), false, true},   // every box of an older web page
    };
    for (const auto &c : cases) {
        seed(c.families, c.v1);
        const auto before = section();
        run_fam(part);
        CHECK_EQ(int(s.save()), int(c.kept ? PdSpecSession::Save::Kept : PdSpecSession::Save::Saved));
        CHECK_EQ(section() == before, c.kept);
    }
}

// The card is the charger's, named as the charger test names it. The identity is taken when the run starts: by the time the result
// is saved the run's resets and detach gap have cleared the VDM / extended-message info, flipped the PDO0 DRD bit (the Xiaomi bank lists
// it both ways) and may have dropped the caps. Hardware 2026-11-29: the first run made "(unnamed) 0000:0000" beside the charger test's card.
void hold_save_until_the_identity_is_gone(Ui &ui, PdSpecSession &s, std::uint16_t families) {
    k2_stub_spec_busy = 100000;   // writable() reads false: the run ends, its result waits
    CHECK_EQ(int(s.start(families, g_now)), int(sc::StartResult::Ok));
    for (int i = 0; i < 400 && s.running(); i++) run(ui, 200);
    run(ui, 400);
    CHECK_EQ(int(s.save()), int(PdSpecSession::Save::Pending));
    g_stub.vdm = {}; g_stub.ext = {};              // what the attach after the detach gap leaves
    g_stub.caps.pdos[0].raw ^= 1u << 25;           // the bank's PDO0 flag moved
    k2_stub_spec_busy = 0;
    run(ui, 400);
}
void set_known_charger() {
    g_stub.vdm.identity.valid = true; g_stub.vdm.identity.vid = 0x2717; g_stub.vdm.identity.pid = 0x1234;
    g_stub.ext.caps_ext.valid = true;
}
void test_the_card_is_the_chargers_and_named() {
    const std::uint8_t pps = 1u << int(sc::Family::Pps);
    std::array<report_card::Card, 4> cards{};
    const auto ncards = [&] { return report_card::hw::list(cards); };
    // No card for the charger: the run makes one, with the vendor, the id and the name a charger-test card has.
    fixture(); stub_cards_reset(); set_known_charger();
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    hold_save_until_the_identity_is_gone(ui, ui.pd_spec(), pps);
    CHECK_EQ(int(ui.pd_spec().save()), int(PdSpecSession::Save::Saved));   // the flags moved and the info is gone: the start's identity is kept
    CHECK_EQ(ncards(), size_t(1));
    const report_card::Card c = cards[0];
    CHECK_EQ(int(c.id.vid), 0x2717);
    CHECK_EQ(int(c.id.pid), 0x1234);
    CHECK_EQ(c.id.pdp_w != 0, true);
    CHECK_EQ(c.name[0] != 0, true);
    CHECK_EQ(c.card_no, ui.pd_spec().card_no());
    const std::uint16_t first_no = c.card_no;
    // A later run replaces the section on that card (the families differ, so the stored trailer shows which run is there).
    const std::uint16_t fam1 = ui.pd_spec().engine()->fam_mask();
    h.reset();
    fixture(); set_known_charger();
    Ui &ui2 = boot(h);
    hold_save_until_the_identity_is_gone(ui2, ui2.pd_spec(), std::uint16_t(1u << int(sc::Family::PpsKeepAlive)));
    CHECK_EQ(int(ui2.pd_spec().save()), int(PdSpecSession::Save::Saved));
    CHECK_EQ(ncards(), size_t(1));
    CHECK_EQ(int(ui2.pd_spec().card_no()), int(first_no));
    std::array<std::uint8_t, report_card::kMaxSpecStore> buf{};
    std::size_t blen2 = report_card::hw::spec_blob(first_no, buf);
    CHECK_EQ(int(specsec::wire_version(buf.data(), blen2)), int(specsec::rec::kVer));
    const std::size_t kept = blen2;
    specsec::ToolResult back{};
    CHECK_COND(specsec::from_wire(buf.data(), blen2, back));
    CHECK_EQ(int(back.meta.families), int(ui2.pd_spec().engine()->fam_mask()));
    CHECK_EQ(int(back.meta.families) != int(fam1), true);
    // After a restart the card still has the result (the page's own run is gone: no engine in RAM).
    h.reset();
    fixture();
    Ui &ui3 = boot(h);
    CHECK_EQ(ui3.pd_spec().engine() == nullptr, true);
    CHECK_EQ(report_card::hw::has_spec(first_no), true);
    blen2 = report_card::hw::spec_blob(first_no, buf);
    CHECK_EQ(blen2, kept);
    CHECK_COND(specsec::from_wire(buf.data(), blen2, back));
    CHECK_EQ(int(back.end), int(specsec::End::Done));

    // A card the charger test made, on the list with the other DRD flag and under its name, is joined: not duplicated, not renamed.
    h.reset();
    fixture(); stub_cards_reset(); set_known_charger();
    Ui &ui4 = boot(h);
    const report_card::Identity live = live_card_identity();
    CHECK_EQ(live.fp_alt != 0 && live.fp_alt != live.fp, true);
    report_card::Card t;
    t.id = {live.fp_alt, 0x2717, 0x1234, 20};
    t.num_pdos = 4; t.spec_rev = 2;
    t.group[0] = {report_card::GV::Pass, 9000, 0, 0};
    report_card::set_name(t, "ZIMI 50W");
    CHECK_EQ(int(report_card::hw::put(t)), int(report_card::Err::Ok));
    hold_save_until_the_identity_is_gone(ui4, ui4.pd_spec(), pps);
    CHECK_EQ(int(ui4.pd_spec().save()), int(PdSpecSession::Save::Saved));
    CHECK_EQ(ncards(), size_t(1));
    CHECK_EQ(int(ui4.pd_spec().card_no()), int(t.card_no));
    CHECK_STR(cards[0].name, "ZIMI 50W");
    CHECK_EQ(int(cards[0].id.fp), int(live.fp_alt));
    CHECK_EQ(report_card::hw::has_spec(t.card_no), true);
}

// A K2 powered by the charger is no longer refused: the run starts and goes on (the VBUS cutters skip in the engine).
void test_self_powered_runs() {
    fixture();
    g_stub.self_powered = true;
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    CHECK_EQ(int(s.start(1u << int(sc::Family::Transitions), g_now)), int(sc::StartResult::Ok));
    run(ui, 1000);
    CHECK_EQ(s.running(), true);
    s.cancel();
    finish(ui);
    CHECK_EQ(s.running(), false);
}

// The result's cable id (blob byte 18) once the run is over.
std::uint8_t blob_cable(PdSpecSession &s) {
    std::array<std::uint8_t, 1> b{};
    s.result_read(18, b);
    return b[0];
}
// A charger already attached on a host-powered K2 (the K2's own 5 V contract): the Ra driver detaches it the way the real one does.
void warm_fixture() {
    fixture();
    g_stub.model_ra = g_stub.ra_detach = true;
    g_stub.sink.held = g_stub.sink.auto_hold = true;
    g_stub.ext.caps_ext.valid = true;
}
constexpr std::uint16_t kTrans = 1u << int(sc::Family::Transitions);

// START with the source already attached and a spoof picked: the K2 re-attaches with the Ra mode on, so the charger reads the presented
// cable fresh (the charger test's way: Ra before the Rd edge), waits for the caps, then runs; the result records the cable.
void test_warm_start_presents_the_cable() {
    warm_fixture();
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    s.set_cable(sc::kPickEpr);
    CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
    CHECK_EQ(s.waiting(), true);
    CHECK_EQ(s.running(), false);
    CHECK_EQ(g_stub.ra_detaches, 1);
    CHECK_EQ(g_stub.ra_on, true);
    CHECK_EQ(g_stub.rd_run, false);       // the Rd is really off for the gap, the Ra and the spoof are on
    CHECK_EQ(g_stub.ra_at_first_rd, -1);
    CHECK_EQ(g_stub.run_owner, true);
    {   // the remote sees the wait: Idle with bit1 (a poll that read plain Idle would call it a reboot)
        const PdSpecSession::Status w = s.status(g_now);
        CHECK_EQ(int(w.state), int(PdSpecSession::State::Idle));
        CHECK_EQ(int(w.flags), 2 | 8);
        CHECK_EQ(int(w.start), int(sc::StartResult::Ok));
    }
    run(ui, k2::pd::kRdOffGapMs + 40);
    CHECK_EQ(g_stub.ra_at_first_rd, 1);   // the Ra went on before the Rd edge
    CHECK_EQ(g_stub.rd_run, true);
    run(ui, 4000);
    CHECK_EQ(s.waiting(), false);
    CHECK_EQ(s.running(), true);
    CHECK_EQ(int(s.status(g_now).flags & 2), 0);
    CHECK_EQ(g_stub.ra_on, true);   // the run keeps the identity
    s.cancel();
    finish(ui);
    CHECK_EQ(blob_cable(s), sc::kCableEpr);
    CHECK_EQ(g_stub.ra_on, false);   // and gives it back with the Rd
    CHECK_EQ(g_stub.rd_run, false);
    CHECK_EQ(emk_spoof::active(), false);
    CHECK_EQ(g_stub.force_line, 0);   // the attach scan is free again: a charger on the other orientation attaches
    CHECK_EQ(g_stub.ra_run, false);
}

// The unlock passes (kOptUnlocks): one START presents the plain cable, the EPR spoof and the Xiaomi 6 A cable in turn, each a re-attach through the
// Ra mode. The fixture's source gives one list whatever it is shown, so passes 2 and 3 end as "same list" without a run or a save.
void test_unlock_passes_present_in_turn() {
    warm_fixture();
    g_stub.caps.pdos[3] = pd::decode_pdo((400u << 10) | 325);   // 20 V 3.25 A: its row once read "0.33A"
    stub_cards_reset();
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    const std::uint8_t pps = 1u << int(sc::Family::Pps);
    CHECK_EQ(int(s.start_waiting(pps, g_now, sc::kOptUnlocks)), int(sc::StartResult::Ok));
    CHECK_EQ(s.unlocks(), true);
    CHECK_EQ(int(s.unlock_pass()), 0);
    for (int i = 0; i < 2000 && (s.active() || s.unlock_pass() < 2 || s.running()); i++) run(ui, 100);
    CHECK_EQ(s.active(), false);
    CHECK_EQ(int(s.unlock_pass()), 2);
    CHECK_EQ(s.engine()->same_as(), true);          // the last presentation's list was judged by the first
    CHECK_EQ(int(s.engine()->stop()), int(sc::Stop::Done));
    const auto ram = ram_blob(s);
    const std::size_t g = ram.size() - sc::kSegBytes;
    CHECK_EQ(int(ram[g] & 4), 4);                   // flag: the list is the one an earlier presentation judged
    CHECK_EQ(int(ram[g + 2]), 2);                   // the pass
    CHECK_EQ(int(ram[g + 1]), 2);                   // the run number in the START
    CHECK_COND(ram[g + 13] | ram[g + 14] | ram[g + 15] | ram[g + 16]);   // next_id = the list it equals
    CHECK_EQ(blob_cable(s), sc::kCableVendor);      // the Xiaomi identity was the last one shown
    CHECK_EQ(g_stub.ra_on, false);                  // and given back
    report_card::Card c;
    CHECK_EQ(report_card::hw::list({&c, 1}), size_t(1));   // one card, the plain pass's
    CHECK_EQ(int(s.save()), int(PdSpecSession::Save::None));   // the skipped passes save nothing
    CHECK_EQ(s.run_rows(), 3);                       // the list-of-runs page's rows: the plain run and two skipped presentations
    CHECK_COND(s.run_card(0) != 0);
    CHECK_EQ(int(s.run_row(0).flags & PdSpecSession::kRowSame), 0);
    for (int i = 1; i < 3; i++) {
        CHECK_EQ(int(s.run_row(i).flags & PdSpecSession::kRowSame), int(PdSpecSession::kRowSame));
        CHECK_EQ(int(s.run_row(i).ref), 1);
        CHECK_EQ(int(s.run_row(i).pass), i);
        CHECK_EQ(int(s.run_card(i)), 0);
    }
    CHECK_COND(s.run_row(0).v >= 5);
    // The Lists page: the top offer's amps, and OK on a skipped row toasts a line that fits (test_report fails a cut one).
    ui.goto_page(uint8_t(Page::Lines), g_now);
    ui.push_menu(Menu::PdSpec, g_now + 10);
    run(ui, 400);
    PdSpecPage &p = *ui.pd_spec_page();
    CHECK_EQ(int(p.stage()), int(PdSpecPage::Stage::Lists));
    kit::RowSpec r0;
    p.list_row(0, r0);
    CHECK_EQ(std::string(r0.text).substr(0, 9) == "20V 3.25A", true);
    while (p.list_selected() > 1) { ui.on_button(Button::Minus, ButtonEvent::Short, g_now += 30); run(ui, 60); }
    while (p.list_selected() < 1) { ui.on_button(Button::Plus, ButtonEvent::Short, g_now += 30); run(ui, 60); }
    ui.on_button(Button::Ok, ButtonEvent::Short, g_now += 30);
    run(ui, 120);
    CHECK_STR(std::string(ui.context().toast.view()).c_str(), "Nothing measured. See list 1");
    finish(ui);
}

// The saves between the runs of a START go through the main loop's flash gate: the START is "active" between its runs (no other tool may
// start), but it only waits for its own save then, so the gate must let it write. Both the list-change segment and the unlock passes.
void test_saves_between_runs_pass_the_flash_gate() {
    {   // a list change: the first segment is saved on the gate's say-so before the next starts
        fixture();
        g_stub.ext.caps_ext.valid = true;
        stub_cards_reset();
        std::unique_ptr<Ui> h; Ui &ui = boot(h);
        PdSpecSession &s = ui.pd_spec();
        CHECK_EQ(int(s.start(1u << int(sc::Family::Transitions), g_now)), int(sc::StartResult::Ok));
        run_main(ui, 3000);
        g_stub.caps.pdos[3] = pd::decode_pdo((240u << 10) | 300);
        ++g_stub.caps.rx_count;
        for (int i = 0; i < 4000 && !s.segment_pending(); i++) run_main(ui, 5);
        CHECK_EQ(s.segment_pending(), true);
        CHECK_EQ(ui.ports_busy(), true);              // no other tool may start
        CHECK_EQ(ui.flash_ports_busy(), false);       // but the START's own save may write
        const std::uint16_t before = s.run_no();
        for (int i = 0; i < 400 && s.segment_pending(); i++) run_main(ui, 100);
        CHECK_EQ(int(s.run_no()), int(before) + 1);   // the save finished and the next segment started
        CHECK_COND(s.card_no() != 0);
        CHECK_EQ(ui.flash_ports_busy(), true);        // the next run is on the wire
        s.cancel();
        run_main(ui, 200);
    }
    {   // the unlock passes
        warm_fixture();
        stub_cards_reset();
        std::unique_ptr<Ui> h; Ui &ui = boot(h);
        PdSpecSession &s = ui.pd_spec();
        const std::uint8_t pps = 1u << int(sc::Family::Pps);
        CHECK_EQ(int(s.start_waiting(pps, g_now, sc::kOptUnlocks)), int(sc::StartResult::Ok));
        bool gap_seen = false;
        for (int i = 0; i < 60000 && (s.active() || s.unlock_pass() < 2 || s.running()); i++) {
            run_main(ui, 5);
            if (s.save_gap()) { gap_seen = true; CHECK_EQ(ui.flash_ports_busy(), false); }
        }
        CHECK_EQ(gap_seen, true);
        CHECK_EQ(s.run_rows(), 3);
        CHECK_COND(s.run_card(0) != 0);               // the plain pass was saved before the next presentation
    }
}

// A cancel between two presentations stops the sequence; what the first pass saved stays.
void test_unlock_cancel_between_passes() {
    warm_fixture();
    stub_cards_reset();
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    const std::uint8_t pps = 1u << int(sc::Family::Pps);
    CHECK_EQ(int(s.start_waiting(pps, g_now, sc::kOptUnlocks)), int(sc::StartResult::Ok));
    for (int i = 0; i < 4000 && !(s.active() && !s.running() && !s.waiting() && !s.segment_pending()); i++) run(ui, 5);
    CHECK_EQ(s.active(), true);                     // between two presentations
    s.cancel();
    CHECK_EQ(s.active(), false);
    CHECK_EQ(s.unlocks(), false);
    report_card::Card c;
    CHECK_EQ(report_card::hw::list({&c, 1}), size_t(1));
    finish(ui);
}

// The source read the presented cable, but a cable-gated list answers only a later Get_Source_Cap (OnePlus 120W, hardware 2026-12-12: 6
// PDOs at the attach, 7 after the ask). The wait asks once the caps are up, holds for the answer, and the run plans on it; the engine's
// START ask is not sent again for the same list. Unanswered: the run starts at the ask's bound on the list it has.
void test_warm_start_asks_the_cable_gated_list() {
    for (const bool answers : {true, false}) {
        warm_fixture();
        g_stub.needs_gap = true; g_stub.clock = &g_now;
        std::unique_ptr<Ui> h; Ui &ui = boot(h);
        PdSpecSession &s = ui.pd_spec();
        s.set_cable(sc::kPickEpr);
        const std::uint32_t reads0 = g_stub.spoof_requests;
        CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
        run(ui, k2::pd::kRdOffGapMs + 40);
        CHECK_EQ(g_stub.spoof_requests, reads0 + 1);   // the cable read
        for (int i = 0; i < 300 && g_stub.refresh_asks == 0; ++i) run(ui, 10);
        CHECK_EQ(g_stub.refresh_asks, 1);
        CHECK_EQ(s.waiting(), true);   // held for the answer
        CHECK_EQ(s.running(), false);
        if (answers) {
            g_stub.caps.rx_count++;   // the cable-gated list
            run(ui, 100);
            CHECK_EQ(s.waiting(), false);
            CHECK_EQ(s.running(), true);
            run(ui, 1000);
            CHECK_EQ(g_stub.refresh_asks, 1);   // asked once
        } else {
            run(ui, k2::pd::kCapsAskMs + 100);
            CHECK_EQ(s.waiting(), false);
            CHECK_EQ(s.running(), true);
        }
        s.cancel();
        finish(ui);
    }
    {   // Off presents nothing: no ask
        warm_fixture();
        std::unique_ptr<Ui> h; Ui &ui = boot(h);
        PdSpecSession &s = ui.pd_spec();
        s.set_cable(sc::kPickOff);
        CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
        run(ui, 4000);
        CHECK_EQ(s.running(), true);
        CHECK_EQ(g_stub.refresh_asks, 0);
        s.cancel();
        finish(ui);
    }
}

// A warm START emulates a fresh plug (hardware 2026-11-29: after `pd attach` the zero-length Ra blink was never a detach, so UGREEN, Xiaomi
// and OnePlus never read the cable): the Ra and the spoof go on, the Rd is then really off for kRdOffGapMs, and only after it the Rd comes
// back and the source reads the cable. needs_gap: the stub source reads it only after a real gap, measured on the test's clock.
void test_warm_start_real_rd_off_gap() {
    warm_fixture();
    g_stub.needs_gap = true; g_stub.clock = &g_now;
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    s.set_cable(sc::kPickEpr);
    const std::uint32_t reads0 = g_stub.spoof_requests;
    CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
    CHECK_EQ(g_stub.ra_detaches, 1);
    CHECK_EQ(g_stub.ra_on, true);
    CHECK_EQ(g_stub.rd_run, false);          // the Rd is off, not blinked
    CHECK_EQ(g_stub.run_owner, true);
    CHECK_EQ(s.waiting(), true);
    run(ui, k2::pd::kRdOffGapMs - 20);
    CHECK_EQ(g_stub.rd_run, false);          // off for the whole gap, whatever the poll and the scan do
    CHECK_EQ(g_stub.rd_run_changes, 0);
    CHECK_EQ(g_stub.hard_resets, 0);
    CHECK_EQ(g_stub.unit_attaches, 0);
    CHECK_EQ(g_stub.ra_on, true);
    run(ui, 40);                             // the gap is over: the Rd on, the source attaches and asks
    CHECK_EQ(g_stub.rd_run, true);
    CHECK_EQ(g_stub.rd_on_while_gap, 0);
    CHECK_EQ(g_stub.spoof_requests, reads0 + 1);
    CHECK_EQ(g_stub.ra_on, true);
    run(ui, 4000);
    CHECK_EQ(s.waiting(), false);
    CHECK_EQ(s.running(), true);
    CHECK_EQ(g_stub.hard_resets, 0);         // the gap alone did it: no Hard Reset
    CHECK_EQ(g_stub.unit_attaches, 0);
    s.cancel();
    finish(ui);
    CHECK_EQ(blob_cable(s), sc::kCableEpr);
    CHECK_EQ(g_stub.ra_on, false);
    CHECK_EQ(g_stub.ra_run, false);
    CHECK_EQ(g_stub.force_line, 0);
}

// The source is back after the gap but did not ask the cable: one Ra-armed Hard Reset after kStartCableReadMs makes it ask; the run then
// starts with the presented cable. A source that still does not ask ends with the cable refused, never a second Hard Reset.
void test_warm_start_gap_fallback_hard_reset() {
    for (const bool asks : {true, false}) {
        warm_fixture();
        g_stub.needs_gap = true; g_stub.clock = &g_now;
        g_stub.no_ask = true; g_stub.hr_asks = asks;
        std::unique_ptr<Ui> h; Ui &ui = boot(h);
        PdSpecSession &s = ui.pd_spec();
        s.set_cable(sc::kPickEpr);
        CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
        run(ui, k2::pd::kRdOffGapMs + 3000);         // caps are back, the window is open
        CHECK_EQ(g_stub.rd_run, true);
        CHECK_EQ(g_stub.hard_resets, 0);
        CHECK_EQ(s.waiting(), true);         // the run waits for the cable, it does not start blind
        run(ui, 2500);                       // kStartCableReadMs is over
        CHECK_EQ(g_stub.hard_resets, 1);
        CHECK_EQ(g_stub.ra_on, true);
        run(ui, 6000);
        CHECK_EQ(g_stub.hard_resets, 1);
        CHECK_EQ(s.waiting(), false);          // the run started (with the cable the result records)
        s.cancel();
        finish(ui);
        CHECK_EQ(blob_cable(s), asks ? sc::kCableEpr : sc::kCableRefused);
        CHECK_EQ(s.engine()->cable().unasked, !asks);   // the caps rules' caution (caps_rules cable_unasked)
        CHECK_EQ(g_stub.ra_on, false);
        CHECK_EQ(emk_spoof::active(), false);    }
}

// A charger that read the presented cable keeps it until it reads the cable again (mixed soak 2026-12-10: UGREEN 65W kept 20 V 3.25 A and
// PPS 4.5 A after an EPR run, through every later attach and re-read). Every end of a run whose cable was read detaches the charger, and
// the plain attach after the shared gap is its next look: no Ra, no spoof. A source that never asked the cable is left as it is.
void test_end_forgets_the_presented_cable() {
    for (const int end : {0, 1}) {   // the run cancelled, the run done (a wait that ends after the read: test_wait_start_holds_after_the_caps)
        warm_fixture();
        g_stub.needs_gap = true; g_stub.clock = &g_now;
        std::unique_ptr<Ui> h; Ui &ui = boot(h);
        PdSpecSession &s = ui.pd_spec();
        s.set_cable(sc::kPickEpr);
        CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
        const std::uint32_t asked0 = g_stub.spoof_requests;
        run(ui, k2::pd::kRdOffGapMs + 40);
        CHECK_EQ(g_stub.spoof_requests, asked0 + 1);   // the charger read the EPR identity
        run(ui, 4000);
        CHECK_EQ(s.running(), true);
        if (end == 0) s.cancel();
        finish(ui);
        CHECK_EQ(s.running(), false);
        CHECK_EQ(g_stub.cc_detaches, 1);   // the K2's own detach: the charger loses the presented cable
        CHECK_EQ(g_stub.ra_on, false);
        CHECK_EQ(emk_spoof::active(), false);
        CHECK_EQ(g_stub.rd_run, false);
        const int attaches = g_stub.unit_attaches;
        run(ui, k2::pd::kRdOffGapMs + 100);
        CHECK_EQ(g_stub.unit_attaches, attaches + 1);   // then a plain attach (no Ra): the charger reads the K2's own state
        CHECK_EQ(g_stub.legacy_attach, false);
        CHECK_EQ(g_stub.rd_run, true);
        CHECK_EQ(g_stub.ra_on, false);
        CHECK_EQ(g_stub.spoof_requests, asked0 + 1);   // nothing presented it again
        CHECK_EQ(ui.pdspec_active(), false);
        run(ui, 3000);
        CHECK_EQ(g_stub.unit_attaches, attaches + 1);   // once
    }
    {   // the cable was never read (no ask, no Hard Reset ask): nothing to forget, no detach at the end
        warm_fixture();
        g_stub.needs_gap = true; g_stub.clock = &g_now;
        g_stub.no_ask = true;
        std::unique_ptr<Ui> h; Ui &ui = boot(h);
        PdSpecSession &s = ui.pd_spec();
        s.set_cable(sc::kPickEpr);
        CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
        run(ui, k2::pd::kRdOffGapMs + 12000);
        s.cancel();
        finish(ui);
        CHECK_EQ(blob_cable(s), sc::kCableRefused);
        CHECK_EQ(g_stub.cc_detaches, 0);
    }
    {   // an inline K2 never detaches on its own: the run ends without the re-attach
        warm_fixture();
        std::unique_ptr<Ui> h; Ui &ui = boot(h);
        PdSpecSession &s = ui.pd_spec();
        s.set_cable(sc::kPickEpr);
        CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
        run(ui, 4000);
        CHECK_EQ(s.running(), true);
        g_stub.inl = true; g_stub.link_inline = true; g_stub.pm.current_ma = 500;   // a live sink: the link latches it, the run ends
        run(ui, 2000);
        CHECK_EQ(ui.link().inline_mode(), true);
        s.cancel();
        finish(ui);
        CHECK_EQ(s.running(), false);
        CHECK_EQ(g_stub.cc_detaches, 0);
        run(ui, k2::pd::kRdOffGapMs + 100);
        CHECK_EQ(g_stub.unit_attaches, 0);
    }
}

// The cable limit stage's hook (Check::CableLimit, tests/test_pdspec_engine.cpp has the stage): the K2's own 3 A / 20 V identity in place of
// the run's cable. The result still names the run's cable, the end takes the identity off and detaches the charger that read it.
void test_the_limit_identity_comes_and_goes() {
    for (const std::uint8_t pick : {std::uint8_t(sc::kPickEpr), std::uint8_t(sc::kPickOff)}) {
        warm_fixture();
        g_stub.needs_gap = true; g_stub.clock = &g_now;
        std::unique_ptr<Ui> h; Ui &ui = boot(h);
        PdSpecSession &s = ui.pd_spec();
        s.set_cable(pick);
        CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
        run(ui, k2::pd::kRdOffGapMs + 4040);
        CHECK_EQ(s.running(), true);
        const std::uint8_t cable = s.engine()->cable().id;
        const auto caps = g_stub.caps;
        const auto sink = g_stub.sink;
        g_stub.caps = {}; g_stub.sink = {};   // the engine calls it in its detach gap
        CHECK_EQ(s.limit_present(), true);
        g_stub.caps = caps; g_stub.sink = sink;
        CHECK_EQ(g_stub.ra_on, true);
        CHECK_EQ(emk_spoof::active(), true);
        const emrec::Record r = emk_spoof::record();
        std::uint32_t vdo = 0;
        for (int i = 0; i < 4; ++i) vdo |= std::uint32_t(r[0x15 + 16 + i]) << (8 * i);
        CHECK_EQ(vdo, (2u << 18) | (1u << 13) | (1u << 5));   // passive, 20 V, 3 A, USB 2.0, EPR bit clear
        CHECK_EQ(s.limit_asked(), false);
        g_stub.spoof_requests++;
        CHECK_EQ(s.limit_asked(), true);
        const int detaches = g_stub.cc_detaches;
        s.cancel();
        finish(ui);
        CHECK_EQ(blob_cable(s), cable);
        CHECK_EQ(g_stub.ra_on, false);
        CHECK_EQ(g_stub.ra_run, false);
        CHECK_EQ(g_stub.force_line, 0);
        CHECK_EQ(emk_spoof::active(), false);
        CHECK_EQ(g_stub.cc_detaches, detaches + 1);   // forget_cable
        run(ui, k2::pd::kRdOffGapMs + 100);
        CHECK_EQ(g_stub.rd_run, true);
        CHECK_EQ(g_stub.ra_on, false);
    }
}

// BACK inside the gap: the Ra and the spoof go, the Rd stays off until the shared gap has run again and then a plain Rd (what `pd attach`
// presents) is the source's way back: it is never left dark.
void test_warm_start_back_inside_the_gap() {
    warm_fixture();
    g_stub.needs_gap = true; g_stub.clock = &g_now;
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    s.set_cable(sc::kPickEpr);
    CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
    run(ui, 500);
    const int pauses = g_stub.rd_pauses;
    s.cancel();
    CHECK_EQ(g_stub.rd_pauses, pauses + 1);   // the give-up re-opens a real detach gap (path and Rd), not just a lost Rd
    CHECK_EQ(s.waiting(), false);
    CHECK_EQ(g_stub.ra_on, false);
    CHECK_EQ(g_stub.rd_run, false);
    CHECK_EQ(g_stub.run_owner, false);
    CHECK_EQ(emk_spoof::active(), false);
    CHECK_EQ(g_stub.force_line, 0);
    run(ui, k2::pd::kRdOffGapMs + 100);
    CHECK_EQ(g_stub.unit_attaches, 1);       // the plain attach after the gap
    CHECK_EQ(g_stub.rd_run, true);
}

// BACK in that wait puts everything back: the Rd, the Ra mode and the spoof, and nothing starts.
void test_warm_wait_abort_gives_back() {
    warm_fixture();
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    s.set_cable(sc::kPickEpr);
    CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
    CHECK_EQ(s.waiting(), true);
    CHECK_EQ(ui.pdspec_active(), true);   // the wait owns the port (BusyWhy::PdSpec, run_busy): no other tool starts under it
    CHECK_EQ(ui.run_busy(), true);
    s.cancel();
    CHECK_EQ(s.waiting(), false);
    CHECK_EQ(s.running(), false);
    CHECK_EQ(ui.pdspec_active(), false);
    CHECK_EQ(g_stub.ra_on, false);
    CHECK_EQ(g_stub.rd_run, false);
    CHECK_EQ(g_stub.run_owner, false);
    CHECK_EQ(emk_spoof::active(), false);
    CHECK_EQ(g_stub.force_line, 0);
    CHECK_EQ(g_stub.ra_run, false);
    const PdSpecSession::Status st = s.status(g_now);   // an abort is no refusal and no wait: the remote reads plain Idle, start ok
    CHECK_EQ(int(st.state), int(PdSpecSession::State::Idle));
    CHECK_EQ(int(st.flags), 8);
    CHECK_EQ(int(st.start), int(sc::StartResult::Ok));
}

// Off and 3 A present nothing: a warm source stays attached and the run starts at once, as before.
void test_warm_start_without_a_spoof_is_unchanged() {
    for (const bool lab : {false, true})
    for (const std::uint8_t pick : {sc::kPickOff, sc::kPick3A}) {
        warm_fixture();
        g_stub.sink.auto_hold = !lab;   // a `pd attach` contract: still no re-attach without a spoof
        std::unique_ptr<Ui> h; Ui &ui = boot(h);
        PdSpecSession &s = ui.pd_spec();
        s.set_cable(pick);
        CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
        CHECK_EQ(s.waiting(), false);
        CHECK_EQ(s.running(), true);
        CHECK_EQ(g_stub.ra_detaches, 0);
        CHECK_EQ(g_stub.ra_ons, 0);
        CHECK_EQ(g_stub.cc_detaches, 0);
        CHECK_EQ(int(s.status(g_now).flags & 0xF8), 0);
        s.cancel();
        finish(ui);
        CHECK_EQ(blob_cable(s), pick == sc::kPickOff ? sc::kCableOff : sc::kCable3A);
    }
}

// A Ra mode refused for a reason a detach does not clear: START is refused and says so (never a run that silently lost its cable).
void test_warm_start_refused_ra_refuses() {
    warm_fixture();
    g_stub.ra_refuse = true;
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    s.set_cable(sc::kPickEpr);
    CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::NoCable));
    CHECK_EQ(s.waiting(), false);
    CHECK_EQ(s.running(), false);
    CHECK_EQ(g_stub.ra_detaches, 0);
    CHECK_EQ(g_stub.cc_detaches, 0);
    CHECK_EQ(g_stub.ra_on, false);
    CHECK_EQ(emk_spoof::active(), false);
    const PdSpecSession::Status st = s.status(g_now);
    CHECK_EQ(int(st.start), int(sc::StartResult::NoCable));
    CHECK_EQ(int(st.flags >> 4 & 7), int(PdSpecSession::kCableWhyNotShown));
    CHECK_COND(std::string(ui.context().toast.text, ui.context().toast.len) == "Spoof not shown");
}

// After `pd attach` the contract is not the K2's own hold, so the Ra refuses beside it (hardware 2026-12-08: the run went on with
// "cable: refused"). START detaches the charger itself, arms the Ra and the spoof on the open line, attaches it fresh and says so.
void test_warm_start_lab_contract_reattaches() {
    warm_fixture();
    g_stub.sink.auto_hold = false;
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    s.set_cable(sc::kPickEpr);
    CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
    CHECK_EQ(g_stub.cc_detaches, 1);
    CHECK_EQ(s.waiting(), true);
    CHECK_EQ(g_stub.ra_on, true);
    CHECK_EQ(emk_spoof::active(), true);
    CHECK_EQ(g_stub.rd_run, false);
    CHECK_EQ(int(s.status(g_now).flags), 2 | 8);   // waiting, re-attached, no refusal
    CHECK_COND(std::string(ui.context().toast.text, ui.context().toast.len) == "Re-attaching to show cable");
    run(ui, k2::pd::kRdOffGapMs + 40);
    CHECK_EQ(g_stub.ra_at_first_rd, 1);   // the Ra went on before the Rd edge
    run(ui, 4000);
    CHECK_EQ(s.running(), true);
    CHECK_EQ(int(s.status(g_now).flags & 8), 8);   // the remote still sees how the run started
    s.cancel();
    finish(ui);
    CHECK_EQ(blob_cable(s), sc::kCableEpr);
    CHECK_EQ(g_stub.ra_on, false);
}

// The re-attach that cannot present the cable either (the Ra still refused on the open line): refused with the reason, and the charger
// the K2 detached gets its plain attach back after the gap.
void test_warm_start_reattach_failure_refuses() {
    warm_fixture();
    g_stub.sink.auto_hold = false;
    g_stub.ra_refuse = true;
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    s.set_cable(sc::kPickEpr);
    CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::NoCable));
    CHECK_EQ(g_stub.cc_detaches, 1);
    CHECK_EQ(s.waiting(), false);
    CHECK_EQ(s.running(), false);
    CHECK_EQ(g_stub.ra_on, false);
    CHECK_EQ(emk_spoof::active(), false);
    const PdSpecSession::Status st = s.status(g_now);
    CHECK_EQ(int(st.start), int(sc::StartResult::NoCable));
    CHECK_EQ(int(st.flags & 8), 8);
    CHECK_COND(std::string(ui.context().toast.text, ui.context().toast.len) == "Spoof not shown");
    run(ui, k2::pd::kRdOffGapMs + 400);
    CHECK_EQ(g_stub.unit_attaches, 1);   // the plain attach after the gap
    CHECK_EQ(g_stub.rd_run, true);
}


// A Tools spoof the user armed (Ra off) is presented, not owned: its Ra mode detaches the source all the same, so START waits for the
// re-attach, and the run's end leaves the user's spoof armed.
void test_warm_start_with_a_users_spoof() {
    warm_fixture();
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    ctcable::Facts f{};
    char name[emlib::kNameMax + 1] = {};
    CHECK_EQ(int(ui.context().cables.arm({ctcable::Kind::Builtin, 1}, f, name)), int(CableIdentityList::ArmErr::Ok));   // Tools > Spoof armed the EPR identity
    CHECK_EQ(ui.context().cables.armed(), true);
    s.set_cable(sc::kPickEpr);
    CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
    CHECK_EQ(s.waiting(), true);
    CHECK_EQ(g_stub.ra_detaches, 1);
    run(ui, 4000);
    CHECK_EQ(s.running(), true);
    s.cancel();
    finish(ui);
    CHECK_EQ(blob_cable(s), sc::kCableEpr);
    CHECK_EQ(g_stub.spoof_on, true);   // not ours: stays armed
}

// A K2 powered by the charger would die in a re-attach: it keeps today's start (no detach, the run goes on).
void test_warm_start_self_powered_does_not_detach() {
    warm_fixture();
    g_stub.self_powered = true;
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    s.set_cable(sc::kPickEpr);
    CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
    CHECK_EQ(s.waiting(), false);
    CHECK_EQ(g_stub.ra_detaches, 0);
    CHECK_EQ(g_stub.cc_detaches, 0);
    // not silent: the run says the spoof is not shown (toast, status bits4-6)
    CHECK_COND(std::string(ui.context().toast.text, ui.context().toast.len) == "Spoof not shown");
    CHECK_EQ(int(s.status(g_now).flags >> 4 & 7), int(PdSpecSession::kCableWhyNotShown));
    s.cancel();
    finish(ui);
}

// start() alone on an attached source (the old remote START) with a spoof picked: the Ra mode would detach the source and the run would
// refuse "no PD source" with valid caps (hardware 2026-11-29, --cable epr / vendor:N). It starts instead, nothing is armed, the cable
// is the physical one (its e-marker when read, else 3 A / 20 V) and the result says the spoof was not presented.
void test_start_alone_with_a_spoof_does_not_detach() {
    for (const std::uint8_t pick : {sc::kPickEpr, sc::kPick5A, std::uint8_t(sc::kPickBuiltin + 2)}) {
        for (const bool read : {false, true}) {
            warm_fixture();
            if (read) { g_stub.cable_limits.observed = true; g_stub.cable_limits.max_ma = 5000; g_stub.cable_limits.max_mv = 28000; }
            std::unique_ptr<Ui> h; Ui &ui = boot(h);
            PdSpecSession &s = ui.pd_spec();
            s.set_cable(pick);
            CHECK_EQ(int(s.start(kTrans, g_now)), int(sc::StartResult::Ok));
            CHECK_EQ(g_stub.ra_detaches, 0);
            CHECK_EQ(g_stub.ra_on, false);
            CHECK_EQ(emk_spoof::active(), false);
            run(ui, 500);
            CHECK_EQ(s.running(), true);
            if (read) CHECK_COND(g_stub.log_text.find("e-marker read on this attach, 5000 mA 28000 mV") != std::string::npos);
            s.cancel();
            finish(ui);
            CHECK_EQ(blob_cable(s), sc::kCableRefused);
            std::array<std::uint8_t, 2> lim{};
            s.result_read(19, lim);
            CHECK_EQ(int(lim[0]), read ? 100 : 0);   // none read: 0 / 0, the cable rules are notes (Cable::unread)
            CHECK_EQ(int(lim[1]), read ? 28 : 0);
            CHECK_EQ(g_stub.force_line, 0);
        }
    }
}

// A run that ends on an unplug leaves nothing of its spoof behind: no Ra mode, no run-owned claim, no forced attach line (the K2 kept
// no contract on a replug until a reboot, hardware 2026-11-29), and a user-armed spoof stays armed for the user.
void test_unplug_mid_run_frees_the_line() {
    for (const bool users : {false, true}) {
        warm_fixture();
        std::unique_ptr<Ui> h; Ui &ui = boot(h);
        PdSpecSession &s = ui.pd_spec();
        if (users) {
            ctcable::Facts f{};
            char name[emlib::kNameMax + 1] = {};
            CHECK_EQ(int(ui.context().cables.arm({ctcable::Kind::Builtin, 1}, f, name)), int(CableIdentityList::ArmErr::Ok));
        }
        s.set_cable(sc::kPickEpr);
        CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
        run(ui, 4000);
        CHECK_EQ(s.running(), true);
        CHECK_EQ(g_stub.force_line, 2);
        CHECK_EQ(g_stub.ra_run, true);
        // The unplug: caps, contract and VBUS go.
        g_stub.caps = {}; g_stub.sink = {}; g_stub.pm.vbus_mv = 0;
        finish(ui);
        CHECK_EQ(s.running(), false);
        CHECK_EQ(g_stub.ra_on, false);
        CHECK_EQ(g_stub.ra_run, false);
        CHECK_EQ(g_stub.force_line, 0);
        CHECK_EQ(g_stub.rd_run, false);
        CHECK_EQ(g_stub.run_owner, false);
        CHECK_EQ(g_stub.spoof_on, users);
    }
}

// The remote's wait gives up (the charger never shows caps): Idle, flags 0, start = the refusal, everything given back; the next START's
// wait reads start ok again (a poll must not call that wait "refused").
void test_wait_gives_up_and_the_start_byte_resets() {
    warm_fixture();
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    s.set_cable(sc::kPickEpr);
    CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
    g_stub.caps = {}; g_stub.sink = {}; g_stub.pm.vbus_mv = 0;   // the charger went away
    g_stub.model_units = false;   // an attach no longer brings VBUS back
    g_stub.ra_dark = g_stub.ra_deaf = true;   // nor does the Rd after the gap: nothing is on the other end
    for (int i = 0; i < 100 && s.waiting(); i++) run(ui, 500);   // the wait's whole length: gap, plain wake, its gap, the VBUS window
    run(ui, k2::pd::kRdOffGapMs + 100);   // the give-up's Rd-off gap
    CHECK_EQ(s.waiting(), false);
    CHECK_EQ(s.running(), false);
    const PdSpecSession::Status st = s.status(g_now);
    CHECK_EQ(int(st.state), int(PdSpecSession::State::Idle));
    CHECK_EQ(int(st.flags), 8);
    CHECK_COND(st.start != int(sc::StartResult::Ok));
    CHECK_EQ(g_stub.ra_on, false);
    CHECK_EQ(g_stub.rd_run, true);    // a re-attach that found nothing back leaves the K2's plain Rd (what `pd attach` presents), no Ra
    CHECK_EQ(g_stub.unit_attaches, 2);   // the plain wake's and the give-up's
    CHECK_EQ(g_stub.hard_resets, 0);
    CHECK_EQ(g_stub.run_owner, false);
    CHECK_EQ(emk_spoof::active(), false);
    CHECK_EQ(g_stub.force_line, 0);
    CHECK_EQ(g_stub.ra_run, false);
    warm_fixture();
    CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
    const PdSpecSession::Status w = s.status(g_now);
    CHECK_EQ(int(w.flags), 2 | 8);
    CHECK_EQ(int(w.start), int(sc::StartResult::Ok));
    s.cancel();
}

// A source that stays dark after the Ra blink (a power bank, hardware 2026-11-29) is woken the way `pd attach` does it: Ra off, the Rd off
// for a gap, then a plain Rd. Once its 5 V contract is back the Ra is armed on the attached source (no second detach) and a Hard Reset
// makes it ask for the cable; the spoof's SOP' request ends the window, the run starts and records the presented cable.
void test_warm_wait_wakes_a_dark_source() {
    warm_fixture();
    g_stub.caps.active_cc = 2;
    g_stub.ra_dark = true;
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    s.set_cable(sc::kPickEpr);
    CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
    CHECK_EQ(g_stub.ra_detaches, 1);
    run(ui, 1000);   // inside the warm gap: the Rd is off, dark, nothing to wake yet
    CHECK_EQ(s.waiting(), true);
    CHECK_EQ(int(s.status(g_now).flags & 2), 2);   // "waiting for the charger", device and remote alike
    CHECK_EQ(g_stub.pm.vbus_mv, 0);
    CHECK_EQ(g_stub.unit_attaches, 0);
    CHECK_EQ(g_stub.rd_run, false);
    run(ui, 1000);   // the gap is over: the Rd is back with the Ra on, the source stays dark
    CHECK_EQ(g_stub.rd_run, true);
    CHECK_EQ(g_stub.ra_on, true);
    CHECK_EQ(g_stub.unit_attaches, 0);
    CHECK_EQ(g_stub.hard_resets, 0);
    run(ui, 1400);   // kStartWakeAfterMs after the gap: the plain wake begins, its gap is open
    CHECK_EQ(g_stub.rescan_requests, 0);   // not the CC cycle
    CHECK_EQ(g_stub.ra_on, false);
    CHECK_EQ(g_stub.rd_run, false);
    CHECK_EQ(g_stub.force_line, 0);
    CHECK_EQ(g_stub.unit_attaches, 0);
    CHECK_EQ(emk_spoof::active(), true);   // the armed spoof waits
    CHECK_EQ(s.waiting(), true);
    run(ui, 1600);   // the gap is over: the Rd as `pd attach` presents it wakes the source, the Ra goes on without a detach, the Hard Reset is out
    CHECK_EQ(g_stub.unit_attaches, 1);
    CHECK_EQ(g_stub.ra_wakes, 1);
    CHECK_EQ(g_stub.rd_run, true);
    CHECK_EQ(g_stub.ra_on, true);
    CHECK_EQ(g_stub.ra_attached_ons, 1);
    CHECK_EQ(g_stub.ra_detaches, 1);       // the blink was the only detach
    CHECK_EQ(g_stub.hard_resets, 1);
    CHECK_EQ(g_stub.force_line, 2);
    CHECK_EQ(g_stub.ra_run, true);         // it survives the Hard Reset's re-attach
    CHECK_EQ(s.waiting(), true);           // the window is open
    g_stub.spoof_requests++;               // the source asks the cable after its Hard Reset
    run(ui, 4000);
    CHECK_EQ(g_stub.hard_resets, 1);       // one
    CHECK_EQ(g_stub.unit_attaches, 1);     // one plain wake
    CHECK_EQ(s.waiting(), false);
    CHECK_EQ(s.running(), true);
    CHECK_EQ(g_stub.ra_on, true);
    s.cancel();
    finish(ui);
    CHECK_EQ(blob_cable(s), sc::kCableEpr);
    CHECK_EQ(g_stub.ra_on, false);
    CHECK_EQ(g_stub.ra_run, false);
    CHECK_EQ(g_stub.force_line, 0);
    CHECK_EQ(emk_spoof::active(), false);
}

// The Hard Reset does not make the source ask for the cable (no SOP' request in the window): the run starts with the cable rules off and
// the cable recorded as refused, the Ra and the spoof given back.
void test_warm_wait_cable_not_read_is_refused() {
    warm_fixture();
    g_stub.caps.active_cc = 2;
    g_stub.ra_dark = true;
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    s.set_cable(sc::kPickEpr);
    CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
    run(ui, 5300);   // the warm gap, kStartWakeAfterMs, the plain wake's gap
    CHECK_EQ(g_stub.hard_resets, 1);
    CHECK_EQ(g_stub.ra_on, true);
    CHECK_EQ(s.waiting(), true);
    run(ui, 3000);   // inside the window (kStartCableReadMs) nothing changes
    CHECK_EQ(s.waiting(), true);
    CHECK_EQ(g_stub.ra_on, true);
    run(ui, 2000);
    CHECK_EQ(s.waiting(), false);
    CHECK_EQ(s.running(), true);
    CHECK_EQ(g_stub.ra_on, false);
    CHECK_EQ(emk_spoof::active(), false);
    CHECK_EQ(g_stub.force_line, 0);
    CHECK_EQ(g_stub.hard_resets, 1);
    s.cancel();
    finish(ui);
    CHECK_EQ(blob_cable(s), sc::kCableRefused);
    CHECK_EQ(s.engine()->cable().unasked, false);   // it attached with no Ra in sight: its silence says nothing about the charger
    CHECK_EQ(g_stub.ra_run, false);
}

// The woken source sits on CC1: the Ra (CC1) cannot go on without hiding the PD line, so nothing is armed and no Hard Reset is sent; the
// run starts with the cable refused.
void test_warm_wait_wrong_line_is_refused() {
    warm_fixture();   // active_cc 1
    g_stub.ra_dark = true;
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    s.set_cable(sc::kPickEpr);
    CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
    run(ui, 7000);
    CHECK_EQ(g_stub.unit_attaches, 1);
    CHECK_EQ(g_stub.ra_wakes, 1);
    CHECK_EQ(g_stub.ra_attached_ons, 0);
    CHECK_EQ(g_stub.hard_resets, 0);
    CHECK_EQ(int(g_stub.ra_why), int(emkra::Refuse::Line));
    CHECK_EQ(s.waiting(), false);
    CHECK_EQ(s.running(), true);
    CHECK_EQ(g_stub.ra_on, false);
    CHECK_EQ(emk_spoof::active(), false);
    CHECK_EQ(g_stub.force_line, 0);
    s.cancel();
    finish(ui);
    CHECK_EQ(blob_cable(s), sc::kCableRefused);
}

// The bank never saw the Ra blink (VBUS stayed up, hardware 2026-11-28): no new caps and no SOP' request come, so the wait would end "no PD
// source" and the Rd off would put it to sleep. After the caps-silence window the Ra stays armed and a Hard Reset makes the source run its
// startup again and ask the cable; the run then starts with the presented cable.
void test_warm_wait_unseen_blink_hard_resets_for_the_cable() {
    warm_fixture();
    g_stub.caps.active_cc = 2;
    g_stub.ra_unseen = true;
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    s.set_cable(sc::kPickEpr);
    CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
    CHECK_EQ(g_stub.ra_detaches, 1);
    run(ui, 1500);
    CHECK_EQ(g_stub.pm.vbus_mv, 5000);     // up the whole time
    CHECK_EQ(g_stub.caps.valid, false);    // and silent
    CHECK_EQ(g_stub.hard_resets, 0);
    CHECK_EQ(s.waiting(), true);
    run(ui, 900);                          // kStartCapsWaitMs is over: the wait is ready, but the source has not asked the cable yet
    CHECK_EQ(g_stub.hard_resets, 0);
    run(ui, 3300);                         // kStartCableReadMs after the gap: the Ra stays on, the Hard Reset goes out
    CHECK_EQ(g_stub.hard_resets, 1);
    CHECK_EQ(g_stub.ra_on, true);
    CHECK_EQ(g_stub.ra_attached_ons, 0);   // armed by the blink already
    CHECK_EQ(g_stub.ra_run, true);
    CHECK_EQ(g_stub.unit_attaches, 0);
    CHECK_EQ(emk_spoof::active(), true);
    CHECK_EQ(s.waiting(), true);
    g_stub.spoof_requests++;               // the source asks the cable after its restart
    run(ui, 4000);
    CHECK_EQ(g_stub.hard_resets, 1);       // one per START
    CHECK_EQ(s.waiting(), false);
    CHECK_EQ(s.running(), true);
    CHECK_EQ(g_stub.ra_on, true);
    s.cancel();
    finish(ui);
    CHECK_EQ(blob_cable(s), sc::kCableEpr);
    CHECK_EQ(g_stub.ra_on, false);
    CHECK_EQ(g_stub.ra_run, false);
    CHECK_EQ(g_stub.force_line, 0);
    CHECK_EQ(emk_spoof::active(), false);
}

// The Hard Reset brings the source back but it does not ask for the cable: the run starts with the cable refused, one Hard Reset only.
void test_warm_wait_unseen_blink_cable_not_read_is_refused() {
    warm_fixture();
    g_stub.caps.active_cc = 2;
    g_stub.ra_unseen = true;
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    s.set_cable(sc::kPickEpr);
    CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
    run(ui, 6000);
    CHECK_EQ(g_stub.hard_resets, 1);
    run(ui, 8000);
    CHECK_EQ(g_stub.hard_resets, 1);
    CHECK_EQ(s.waiting(), false);
    CHECK_EQ(s.running(), true);
    CHECK_EQ(g_stub.ra_on, false);
    CHECK_EQ(emk_spoof::active(), false);
    s.cancel();
    finish(ui);
    CHECK_EQ(blob_cable(s), sc::kCableRefused);
}

// The give-up of a warm wait whose source stayed up never leaves it detached: Ra and spoof off, the Rd kept (never rd off), and the
// contract asked back with a Get_Source_Cap (the K2 lost it in the blink). A Hard Reset the driver refuses, and a source that answers
// nothing (non-PD), both end that way; the source that answers is attached with its 5 V contract afterwards, one Hard Reset at most.
void test_warm_wait_up_give_up_keeps_the_rd_and_the_contract() {
    for (const bool refused : {true, false}) {
        warm_fixture();
        g_stub.caps.active_cc = 2;
        g_stub.ra_unseen = true;
        g_stub.hard_reset_refuses = refused;
        g_stub.ra_deaf = !refused;   // not PD: silent to the Hard Reset and the Get_Source_Cap alike
        std::unique_ptr<Ui> h; Ui &ui = boot(h);
        PdSpecSession &s = ui.pd_spec();
        s.set_cable(sc::kPickEpr);
        CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
        run(ui, 12000);
        CHECK_EQ(s.waiting(), false);
        CHECK_EQ(s.running(), false);
        CHECK_EQ(int(s.status(g_now).start), int(sc::StartResult::NoCaps));
        CHECK_EQ(g_stub.hard_resets, refused ? 0 : 1);   // refused ones are not counted by the stub
        CHECK_EQ(g_stub.rd_run, true);         // the Rd stays: the source is not detached
        CHECK_EQ(g_stub.rd_run_changes, 1);   // the START's Rd on, never off again
        CHECK_EQ(g_stub.ra_on, false);
        CHECK_EQ(g_stub.ra_run, false);
        CHECK_EQ(g_stub.force_line, 0);
        CHECK_EQ(emk_spoof::active(), false);
        CHECK_EQ(g_stub.run_owner, false);
        CHECK_EQ(g_stub.unit_attaches, 0);
        CHECK_EQ(g_stub.pm.vbus_mv, 5000);
        CHECK_EQ(g_stub.getcaps, 1);           // the contract is asked back
        CHECK_EQ(g_stub.caps.valid, refused);  // a PD source answered with its caps and the K2 holds the 5 V contract again
        CHECK_EQ(int(g_stub.sink.state), int(refused ? pd::SinkState::Ready : pd::SinkState::Idle));
    }
}

// A source that never offered PD (hardware 2026-12-13: OnePlus 120W over its USB-A to C cable, link verdict none-never, no caps): no
// Hard Reset for the cable and no Get_Source_Cap at the give-up, both logged as skipped; the Rd stays. The same silent source whose PD
// the link did see before START (a bank that kept its contract over the gap) still gets its one Hard Reset.
void test_warm_wait_no_pd_source_skips_the_hard_reset() {
    for (const bool pd_seen : {false, true}) {
        warm_fixture();
        g_stub.caps.valid = false;
        g_stub.caps.active_cc = 2;
        g_stub.ra_unseen = g_stub.ra_deaf = true;
        g_stub.pd_seen_attach = pd_seen;
        std::unique_ptr<Ui> h; Ui &ui = boot(h);
        run(ui, 2000);   // the link's verdict settles (kPdVerdictSettleMs)
        CHECK_EQ(int(ui.link().pd_verdict()), int(pd_seen ? pd::PdVerdict::Present : pd::PdVerdict::None));
        PdSpecSession &s = ui.pd_spec();
        s.set_cable(sc::kPickEpr);
        CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
        g_stub.pd_seen_attach = false;   // the K2's own re-attach starts a fresh driver attach: nothing heard on it
        run(ui, 12000);
        CHECK_EQ(s.waiting(), false);
        CHECK_EQ(s.running(), false);
        CHECK_EQ(int(s.status(g_now).start), int(sc::StartResult::NoCaps));
        CHECK_EQ(g_stub.hard_resets, pd_seen ? 1 : 0);
        CHECK_EQ(g_stub.getcaps, pd_seen ? 1 : 0);
        CHECK_EQ(g_stub.rd_run, true);   // the Rd stays either way
        CHECK_EQ(g_stub.ra_on, false);
        CHECK_EQ(emk_spoof::active(), false);
        CHECK_EQ(g_stub.run_owner, false);
    }
}

// A source that never wakes: one plain wake only, the wait gives up, then the K2 leaves the plain Rd (no Ra, the forced line and the
// run's claims gone, the source not hit by a Hard Reset).
void test_dark_source_gives_up_and_is_reattached_plainly() {
    warm_fixture();
    g_stub.caps.active_cc = 2;
    g_stub.ra_dark = g_stub.ra_deaf = true;
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    s.set_cable(sc::kPickEpr);
    CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
    run(ui, 5000);
    CHECK_EQ(s.waiting(), true);
    CHECK_EQ(g_stub.unit_attaches, 1);     // the plain wake's Rd
    CHECK_EQ(g_stub.ra_wakes, 0);          // deaf
    CHECK_EQ(g_stub.rescan_requests, 0);
    CHECK_EQ(ui.wake_source(), false);     // the page's own wake stays refused during the wait
    run(ui, 20000);
    run(ui, k2::pd::kRdOffGapMs + 100);   // the give-up's Rd-off gap
    CHECK_EQ(s.waiting(), false);
    CHECK_EQ(s.running(), false);
    CHECK_EQ(g_stub.rescan_requests, 0);
    const PdSpecSession::Status st = s.status(g_now);
    CHECK_EQ(int(st.state), int(PdSpecSession::State::Idle));
    CHECK_EQ(int(st.flags), 8);
    CHECK_EQ(int(st.start), int(sc::StartResult::NoCaps));
    CHECK_EQ(g_stub.unit_attaches, 2);     // and the give-up's plain attach
    CHECK_EQ(g_stub.hard_resets, 0);
    CHECK_EQ(g_stub.ra_attached_ons, 0);
    CHECK_EQ(g_stub.ra_on, false);
    CHECK_EQ(g_stub.rd_run, true);         // one Rd
    CHECK_EQ(g_stub.run_owner, false);
    CHECK_EQ(emk_spoof::active(), false);
    CHECK_EQ(g_stub.force_line, 0);
    CHECK_EQ(g_stub.ra_run, false);
}

// BACK while the re-attached source is still dark: the cleanup gives the Ra mode and the forced line back and leaves the plain Rd that wakes it
// (the same end as the give-up); with the source back already BACK ends with the Rd off, as test_warm_wait_abort_gives_back checks.
void test_back_in_a_dark_wait_reattaches_plainly() {
    warm_fixture();
    g_stub.ra_dark = true;
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    s.set_cable(sc::kPickEpr);
    CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
    run(ui, 500);
    CHECK_EQ(g_stub.pm.vbus_mv, 0);
    s.cancel();
    CHECK_EQ(s.waiting(), false);
    CHECK_EQ(g_stub.unit_attaches, 0);     // the Rd stays off for the gap (k2::pd::kRdOffGapMs), whatever the page does meanwhile
    CHECK_EQ(g_stub.rd_run, false);
    run(ui, k2::pd::kRdOffGapMs - 100);
    CHECK_EQ(g_stub.unit_attaches, 0);
    run(ui, 200);
    CHECK_EQ(g_stub.unit_attaches, 1);
    CHECK_EQ(g_stub.pm.vbus_mv, 5000);
    CHECK_EQ(g_stub.ra_on, false);
    CHECK_EQ(g_stub.rd_run, true);
    CHECK_EQ(g_stub.run_owner, false);
    CHECK_EQ(emk_spoof::active(), false);
    CHECK_EQ(g_stub.force_line, 0);
    CHECK_EQ(g_stub.ra_run, false);
    CHECK_EQ(ui.pdspec_active(), false);
}

// The give-up's Rd-off gap is the shared one and belongs to nobody's page: a START inside it takes the line (the gap's attach never
// fires on top of it), and so does a load latched inside it (an inline K2 never presents Rd on its own).
void test_dark_gap_yields_to_a_new_owner_and_to_inline() {
    for (int why = 0; why < 2; why++) {
        warm_fixture();
        g_stub.ra_dark = true;
        std::unique_ptr<Ui> h; Ui &ui = boot(h);
        PdSpecSession &s = ui.pd_spec();
        s.set_cable(sc::kPickEpr);
        CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
        run(ui, 500);
        s.cancel();
        CHECK_EQ(g_stub.unit_attaches, 0);
        run(ui, 400);
        if (why == 0) {
            CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));   // another START inside the gap
            CHECK_EQ(g_stub.rd_run, true);                                             // the line is its: the Rd goes on at once (nothing is attached)
            const int attaches = g_stub.unit_attaches;
            run(ui, 1200);                                                             // the first gap would end here
            CHECK_EQ(g_stub.unit_attaches, attaches);
            s.cancel();
        } else {
            g_stub.inl = true; g_stub.link_inline = true; g_stub.pm.vbus_mv = 3000; g_stub.pm.current_ma = 500;   // a live sink: the link latches it
            run(ui, 1500);
            CHECK_EQ(g_stub.unit_attaches, 0);
            CHECK_EQ(g_stub.rd_run, false);
            g_stub.inl = false; g_stub.link_inline = false; g_stub.pm.vbus_mv = 0; g_stub.pm.current_ma = 0;
            run(ui, 1500);
            CHECK_EQ(g_stub.unit_attaches, 0);   // the episode is spent: nothing fires late
        }
    }
}

// A cold START (nothing was attached, the K2 darkened nothing) gets no wake, and its give-up stays as it was: Rd off.
void test_cold_wait_has_no_wake() {
    fixture();
    g_stub.caps = {}; g_stub.sink = {}; g_stub.pm.vbus_mv = 0;
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    s.set_cable(sc::kPickEpr);
    CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
    run(ui, 25000);
    CHECK_EQ(s.waiting(), false);
    CHECK_EQ(g_stub.rescan_requests, 0);
    CHECK_EQ(g_stub.unit_attaches, 0);
    CHECK_EQ(g_stub.rd_run, false);
    CHECK_EQ(g_stub.ra_on, false);
}

// ---- the list warning (a charger whose list differs from its card's last run holds START) -------------------------------------------

// The charger's 20 V object at `ma` (a second device took power: 3 A became 2.25 A).
void set_20v(std::uint32_t ma) { g_stub.caps.pdos[3] = pd::decode_pdo((400u << 10) | (ma / 10)); }
// A run that ends at once (the fixture has no PPS) and saves its card.
void run_and_save(Ui &ui, PdSpecSession &s, bool go_on_past_warning) {
    const std::uint8_t pps = 1u << int(sc::Family::Pps);
    if (go_on_past_warning) {
        CHECK_EQ(s.list_held(), true);
        s.list_continue(g_now);
    } else {
        CHECK_EQ(int(s.start_waiting(pps, g_now)), int(sc::StartResult::Ok));
    }
    for (int i = 0; i < 400 && s.running(); i++) run(ui, 200);
    run(ui, 400);
    CHECK_EQ(int(s.save()), int(PdSpecSession::Save::Saved));
}

// The direct START (the charger is up, no spoof): the same list goes on, a changed list holds before anything is taken, Cancel starts
// nothing, Start anyway runs and its result joins the card as a second list, and a second START (the remote's) goes past the warning.
void test_start_warns_when_the_list_changed() {
    const std::uint8_t pps = 1u << int(sc::Family::Pps);
    std::array<std::uint16_t, 8> nums{};
    fixture(); stub_cards_reset(); set_known_charger(); g_now = 1000;
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    s.set_cable(sc::kPickOff);
    run_and_save(ui, s, false);                                        // nothing known of this charger yet: no warning
    CHECK_EQ(report_card::hw::all_numbers(nums), 1u);
    h.reset();
    fixture(); set_known_charger(); g_now = 1000;
    Ui &ui2 = boot(h);
    PdSpecSession &s2 = ui2.pd_spec();
    s2.set_cable(sc::kPickOff);
    CHECK_EQ(int(s2.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));   // the same list: straight on
    CHECK_EQ(s2.list_held(), false);
    CHECK_EQ(s2.running(), true);
    run(ui2, 1000);
    s2.cancel();
    finish(ui2);
    set_20v(2250);
    CHECK_EQ(int(s2.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));   // a changed list: held, nothing taken
    CHECK_EQ(s2.list_held(), true);
    CHECK_EQ(s2.running(), false);
    CHECK_EQ(s2.waiting(), false);
    CHECK_EQ(s2.active(), true);
    CHECK_EQ(s2.list_warning().now_w, 45);   // 5 V 3 A, 9 V 3 A, 15 V 3 A, 20 V 2.25 A
    CHECK_EQ(s2.list_warning().last_w, 60);
    CHECK_EQ(g_stub.requests, 0);
    CHECK_EQ(g_stub.hard_resets, 0);
    {
        const PdSpecSession::Status w = s2.status(g_now);
        CHECK_EQ(int(w.state), int(PdSpecSession::State::Idle));
        CHECK_EQ(int(w.flags), 6);                                      // waiting + held at the list warning
    }
    run(ui2, 500);
    CHECK_EQ(s2.list_held(), true);
    s2.list_abort();                                                   // Cancel: nothing started
    CHECK_EQ(s2.list_held(), false);
    CHECK_EQ(s2.active(), false);
    CHECK_EQ(g_stub.requests, 0);
    CHECK_EQ(int(s2.status(g_now).flags), 0);
    // Start anyway: the run, its result on the same card (one card per charger, user 2026-12-13), which now holds the new list
    CHECK_EQ(int(s2.start_waiting(pps, g_now)), int(sc::StartResult::Ok));
    CHECK_EQ(s2.list_held(), true);
    run_and_save(ui2, s2, true);
    CHECK_EQ(report_card::hw::numbers(nums), 1u);
    CHECK_EQ(report_card::hw::all_numbers(nums), 1u);
    // the last list is now 2.25 A: it goes on; the 3 A list warns again, and a second START goes past the warning
    CHECK_EQ(int(s2.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
    CHECK_EQ(s2.list_held(), false);
    s2.cancel();
    finish(ui2);
    set_20v(3000);
    CHECK_EQ(int(s2.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
    CHECK_EQ(s2.list_held(), true);
    s2.cancel();                                                       // the page's BACK, the remote's stop: the same as Cancel
    CHECK_EQ(s2.list_held(), false);
    CHECK_EQ(int(s2.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
    CHECK_EQ(s2.list_held(), true);
    CHECK_EQ(int(s2.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));   // the second START: past the warning
    CHECK_EQ(s2.list_held(), false);
    CHECK_EQ(s2.running(), true);
    s2.cancel();
    finish(ui2);                                                       // (cancelled: nothing saved, the card's last list is still 2.25 A)
    CHECK_EQ(int(s2.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
    CHECK_EQ(s2.list_held(), true);                                    // so the 3 A list warns again
    s2.list_abort();
    // a load that latches during the warning starts nothing
    CHECK_EQ(int(s2.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
    CHECK_EQ(s2.list_held(), true);
    g_stub.inl = true; g_stub.link_inline = true; g_stub.pm.vbus_mv = 3000; g_stub.pm.current_ma = 500;   // a live sink: the link latches it
    run(ui2, 100);
    CHECK_EQ(s2.list_held(), false);
    CHECK_EQ(s2.running(), false);
}

// The cold or warm re-attach START waits first: the hold comes after the caps arrive, with the Rd and the run owner still on, and Cancel
// gives them back.
void test_wait_start_holds_after_the_caps() {
    const std::uint8_t pps = 1u << int(sc::Family::Pps);
    warm_fixture(); stub_cards_reset(); set_known_charger(); g_now = 1000;
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    s.set_cable(sc::kPickEpr);
    CHECK_EQ(int(s.start_waiting(pps, g_now)), int(sc::StartResult::Ok));
    CHECK_EQ(s.waiting(), true);
    run(ui, 4000);
    for (int i = 0; i < 400 && s.running(); i++) run(ui, 200);
    run(ui, 400);
    CHECK_EQ(int(s.save()), int(PdSpecSession::Save::Saved));          // the first run: nothing to compare with
    h.reset();
    warm_fixture(); set_known_charger(); g_now = 1000; set_20v(2250);
    Ui &ui2 = boot(h);
    PdSpecSession &s2 = ui2.pd_spec();
    s2.set_cable(sc::kPickEpr);
    CHECK_EQ(int(s2.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
    CHECK_EQ(s2.waiting(), true);
    run(ui2, 4000);
    CHECK_EQ(s2.list_held(), true);                                    // the caps came: the list differs
    CHECK_EQ(s2.waiting(), false);
    CHECK_EQ(s2.running(), false);
    run(ui2, 1500);
    CHECK_EQ(s2.list_held(), true);
    CHECK_EQ(g_stub.rd_run, true);                                     // the Rd and the owner stay while the user decides
    CHECK_EQ(g_stub.run_owner, true);
    CHECK_EQ(int(s2.status(g_now).flags), 6 | 8);
    s2.list_abort();
    CHECK_EQ(s2.list_held(), false);
    CHECK_EQ(g_stub.rd_run, false);
    CHECK_EQ(g_stub.run_owner, false);
    CHECK_EQ(g_stub.ra_on, false);
    CHECK_EQ(emk_spoof::active(), false);
    CHECK_EQ(g_stub.cc_detaches, 1);   // the charger read the EPR cable in the wait: it is detached to forget it
    run(ui2, 500);
    CHECK_EQ(s2.running(), false);
    // again, and Start anyway: the run goes on from the held caps
    CHECK_EQ(int(s2.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
    run(ui2, 4000);
    CHECK_EQ(s2.list_held(), true);
    s2.list_continue(g_now);
    CHECK_EQ(s2.list_held(), false);
    run(ui2, 500);
    CHECK_EQ(s2.running(), true);
    s2.cancel();
    finish(ui2);
    CHECK_EQ(g_stub.rd_run, false);
    // a held wait goes on with a second START (the remote's confirmed one), no flag
    CHECK_EQ(int(s2.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
    run(ui2, 4000);
    CHECK_EQ(s2.list_held(), true);
    CHECK_EQ(int(s2.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
    CHECK_EQ(s2.list_held(), false);
    run(ui2, 500);
    CHECK_EQ(s2.running(), true);
    s2.cancel();
    finish(ui2);
}

// START reads the VID first when none is decoded (the charger test's read, kVidReadMs bound): the card is keyed by the charger's
// VID:PID (user 2026-12-13), and the OnePlus 120W answers no Source_Cap_Extended, so only its Discover Identity names it.
void test_start_reads_the_vid_first() {
    using RS = pd::RereadState;
    {   // the direct START (Off, the source up): held while the read runs, then the run with the VID it brought
        fixture(); stub_cards_reset(); g_now = 1000;
        std::unique_ptr<Ui> h; Ui &ui = boot(h);
        PdSpecSession &s = ui.pd_spec();
        s.set_cable(sc::kPickOff);
        g_stub.reread_st.state = RS::Running;
        CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
        CHECK_EQ(g_stub.reread_starts, 1);
        CHECK_EQ(s.waiting(), true); CHECK_EQ(s.running(), false); CHECK_EQ(s.active(), true);
        CHECK_EQ(int(s.status(g_now).flags) & 2, 2);
        CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Running));   // a second START while it reads
        run(ui, 500);
        CHECK_EQ(s.running(), false);
        g_stub.vdm.identity.valid = true; g_stub.vdm.identity.vid = 0x22D9; g_stub.vdm.identity.pid = 0x0015;
        g_stub.reread_st.state = RS::Done;
        run(ui, 20);
        CHECK_EQ(s.waiting(), false); CHECK_EQ(s.running(), true);
        CHECK_EQ(int(live_card_identity().vid), 0x22D9);
        s.cancel(); finish(ui);
        CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));   // the VID known: no read
        CHECK_EQ(s.running(), true); CHECK_EQ(g_stub.reread_starts, 1);
        s.cancel(); finish(ui);
    }
    {   // no answer: the run starts after the bound, the VID still unknown (the fingerprint keys the card)
        fixture(); stub_cards_reset(); g_now = 1000;
        std::unique_ptr<Ui> h; Ui &ui = boot(h);
        PdSpecSession &s = ui.pd_spec();
        s.set_cable(sc::kPickOff);
        g_stub.reread_st.state = RS::Running;
        CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
        run(ui, kVidReadMs - 200);
        CHECK_EQ(s.waiting(), true); CHECK_EQ(s.running(), false);
        run(ui, 300);
        CHECK_EQ(s.waiting(), false); CHECK_EQ(s.running(), true);
        s.cancel(); finish(ui);
    }
    {   // refused: the run at once
        fixture(); stub_cards_reset(); g_now = 1000;
        std::unique_ptr<Ui> h; Ui &ui = boot(h);
        PdSpecSession &s = ui.pd_spec();
        s.set_cable(sc::kPickOff);
        g_stub.reread_start_ok = false;
        CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
        CHECK_EQ(g_stub.reread_starts, 1);
        CHECK_EQ(s.running(), true);
        s.cancel(); finish(ui);
    }
    {   // BACK while it reads: nothing starts
        fixture(); stub_cards_reset(); g_now = 1000;
        std::unique_ptr<Ui> h; Ui &ui = boot(h);
        PdSpecSession &s = ui.pd_spec();
        s.set_cable(sc::kPickOff);
        g_stub.reread_st.state = RS::Running;
        CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
        s.cancel();
        CHECK_EQ(s.waiting(), false); CHECK_EQ(s.active(), false);
        g_stub.reread_st.state = RS::Done;
        run(ui, 200);
        CHECK_EQ(s.running(), false); CHECK_EQ(g_stub.requests, 0);
    }
    {   // the warm re-attach forgets the identity: the read comes after the cable read and the list ask, before the run
        warm_fixture();
        std::unique_ptr<Ui> h; Ui &ui = boot(h);
        PdSpecSession &s = ui.pd_spec();
        s.set_cable(sc::kPickEpr);
        g_stub.reread_st.state = RS::Running;
        CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));
        for (int i = 0; i < 600 && g_stub.reread_starts == 0; ++i) run(ui, 10);
        CHECK_EQ(g_stub.reread_starts, 1);
        CHECK_EQ(s.waiting(), true); CHECK_EQ(s.running(), false);
        const int asks = g_stub.refresh_asks;
        run(ui, 500);
        CHECK_EQ(g_stub.refresh_asks, asks);   // the list ask is not sent again while the read runs
        CHECK_EQ(g_stub.reread_starts, 1);
        g_stub.reread_st.state = RS::Done;
        run(ui, 50);
        CHECK_EQ(s.waiting(), false); CHECK_EQ(s.running(), true);
        s.cancel(); finish(ui);
    }
}

// 2026-12-12 at session level: the charger test's card (list A, tagged with the charger's id), then PD Spec on list B of the same lane:
// one warning, the run saved to that card with its run file, and the next START goes on without a warning.
void test_another_list_joins_the_charger_tests_card() {
    const std::uint8_t pps = 1u << int(sc::Family::Pps);
    std::array<std::uint16_t, 8> nums{};
    fixture(); stub_cards_reset(); set_known_charger(); g_now = 1000;
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    s.set_cable(sc::kPickOff);
    const report_card::ListTag a = live_list(report_card::kClsPlain);
    report_card::Card c;
    c.id = live_card_identity(); c.id.list = &a; c.num_pdos = 4; c.spec_rev = 2;
    CHECK_EQ(c.id.sid != 0, true);
    c.group[0] = {report_card::GV::Pass, 9000, 0, 0};
    CHECK_EQ(int(report_card::hw::put(c)), int(report_card::Err::Ok));
    run(ui, 200);   // the idle poll writes its list tag
    set_20v(2250);  // list B: 20 V at 2.25 A
    CHECK_EQ(int(s.start_waiting(pps, g_now)), int(sc::StartResult::Ok));
    CHECK_EQ(s.list_held(), true);   // a list the card never ran on
    s.list_continue(g_now);
    for (int i = 0; i < 400 && s.running(); i++) run(ui, 200);
    run(ui, 600);
    CHECK_EQ(int(s.save()), int(PdSpecSession::Save::Saved));   // the run file too: the card has its charger test
    CHECK_EQ(s.card_no(), c.card_no);
    CHECK_EQ(report_card::hw::all_numbers(nums), 1u);
    std::uint32_t sid = 0; report_card::ListTag t;
    CHECK_EQ(report_card::hw::list_of(c.card_no, sid, t), true);
    CHECK_EQ(t.same_list(a), true);   // the card keeps the charger test's list
    CHECK_EQ(int(s.start_waiting(kTrans, g_now)), int(sc::StartResult::Ok));   // PD Spec ran on this list: no warning
    CHECK_EQ(s.list_held(), false);
    CHECK_EQ(s.running(), true);
    s.cancel(); finish(ui);
}

// The unlock passes on a charger whose card holds a charger test, the presentations bringing different lists (A, then B): the run on the
// list the charger test ran is that card's, the other gets the card of its own list with its own run file. Before, PD Spec joined the
// charger's tested card whatever the list and the second run replaced the first (hardware 2026-12-19). Both runs read back from their cards.
void test_each_list_of_a_start_keeps_its_own_run() {
    const std::uint8_t pps = 1u << int(sc::Family::Pps);
    const auto list_b = [] { return pd::decode_pdo((240u << 10) | 300); };   // 12 V 3 A in the 20 V slot
    for (int tested_list = 0; tested_list < 2; tested_list++) {   // the charger test's list: the START's first, or its second
        warm_fixture(); stub_cards_reset(); set_known_charger();
        if (tested_list == 1) g_stub.caps.pdos[3] = list_b();
        const report_card::ListTag t = live_list(tested_list == 1 ? report_card::kClsFiveA : report_card::kClsPlain);   // the EPR spoof's cable class
        report_card::Card c;
        c.id = live_card_identity(); c.id.list = &t; c.num_pdos = 4; c.spec_rev = 2;
        c.group[0] = {report_card::GV::Pass, 9000, 0, 0};
        CHECK_EQ(int(report_card::hw::put(c)), int(report_card::Err::Ok));
        warm_fixture(); set_known_charger(); g_now = 1000;   // the wire is list A again (the store keeps its card)
        std::unique_ptr<Ui> h; Ui &ui = boot(h);
        PdSpecSession &s = ui.pd_spec();
        run_main(ui, 200);
        CHECK_EQ(int(s.start_waiting(pps, g_now, sc::kOptUnlocks)), int(sc::StartResult::Ok));
        if (s.list_held()) s.list_continue(g_now);   // a list the card never ran on
        bool b_shown = false;
        for (int i = 0; i < 60000 && (s.active() || s.unlock_pass() < 2 || s.running()); i++) {
            run_main(ui, 5);
            if (!b_shown && s.unlock_pass() == 1 && !s.running()) {   // the EPR presentation's list is another one
                b_shown = true;
                g_stub.caps.pdos[3] = g_stub.ra_held_caps.pdos[3] = list_b();
                ++g_stub.caps.rx_count;
            }
        }
        run_main(ui, 500);
        CHECK_EQ(b_shown, true);
        CHECK_EQ(s.active(), false);
        CHECK_EQ(s.run_rows(), 3);
        const std::uint16_t first = s.run_card(0), second = s.run_card(1);
        CHECK_COND(first != 0 && second != 0);
        CHECK_COND(first != second);                       // each list is its own card
        CHECK_EQ(int(s.run_row(1).flags & PdSpecSession::kRowSame), 0);
        CHECK_EQ(int(s.run_row(2).flags & PdSpecSession::kRowSame), int(PdSpecSession::kRowSame));   // the Xiaomi list is the EPR one: not saved
        const auto a0 = file_blob(first), a1 = file_blob(second);
        CHECK_COND(a0.size() > sc::kSegBytes && a1.size() > sc::kSegBytes);
        if (a0.size() > sc::kSegBytes && a1.size() > sc::kSegBytes) {
            CHECK_EQ(int(a0[a0.size() - sc::kSegBytes + 2]), 0);   // the presentation on each card's run: 0 (plain) and 1 (EPR)
            CHECK_EQ(int(a1[a1.size() - sc::kSegBytes + 2]), 1);
        }
        std::array<std::uint16_t, 8> nums{};
        CHECK_EQ(report_card::hw::all_numbers(nums), 2u);
        CHECK_EQ(tested_list == 0 ? first : second, c.card_no);   // the list the charger test ran keeps its card
    }
}

// The Lists page and Review's "Last result" open the run's own card, whichever entry of the charger's group it is. A START with the unlock
// passes whose second presentation brings another list saves two runs on two cards of ONE charger (a known id, or a PID 0 one: the list
// names it, the cable class does not); the Library used to show the group's lead alone, so the other card had no row to land on and the
// Cards page fell back to its list. Now every list is a row. BACK returns to where the card was opened from.
void test_lists_and_last_result_open_the_runs_card() {
    const std::uint8_t pps = 1u << int(sc::Family::Pps);
    const auto list_b = [] { return pd::decode_pdo((240u << 10) | 300); };   // 12 V 3 A in the 20 V slot
    // Each charger kind with the charger test's card on file and on an empty store (a wiped K2: the first run makes the first card).
    for (int variant = 0; variant < 6; variant++) {
        const int pid0 = variant % 3;   // a known PID; PID 0 with an XID (the id holds across lists); PID 0 alone (the list names the charger)
        const bool tested = variant < 3;
        warm_fixture(); stub_cards_reset(); set_known_charger();
        if (pid0) { g_stub.vdm.identity.pid = 0; g_stub.ext.caps_ext.xid = pid0 == 1 ? 0x5A5A5A5A : 0; }
        if (tested) {   // the charger test's card first (list A, plain cable): the START's first run is its, the second gets the card of its own list
            const report_card::ListTag t = live_list(report_card::kClsPlain);
            report_card::Card c;
            c.id = live_card_identity(); c.id.list = &t; c.num_pdos = 4; c.spec_rev = 2;
            c.group[0] = {report_card::GV::Pass, 9000, 0, 0};
            CHECK_EQ(int(report_card::hw::put(c)), int(report_card::Err::Ok));
        }
        warm_fixture(); set_known_charger();
        if (pid0) { g_stub.vdm.identity.pid = 0; g_stub.ext.caps_ext.xid = pid0 == 1 ? 0x5A5A5A5A : 0; }
        g_now = 1000;
        std::unique_ptr<Ui> h; Ui &ui = boot(h);
        PdSpecSession &s = ui.pd_spec();
        run_main(ui, 200);
        CHECK_EQ(int(s.start_waiting(pps, g_now, sc::kOptUnlocks)), int(sc::StartResult::Ok));
        if (s.list_held()) s.list_continue(g_now);
        bool b_shown = false;
        for (int i = 0; i < 60000 && (s.active() || s.unlock_pass() < 2 || s.running()); i++) {
            run_main(ui, 5);
            if (!b_shown && s.unlock_pass() == 1 && !s.running()) {
                b_shown = true;
                g_stub.caps.pdos[3] = g_stub.ra_held_caps.pdos[3] = list_b();
                ++g_stub.caps.rx_count;
            }
        }
        run_main(ui, 500);
        CHECK_EQ(b_shown, true);
        CHECK_EQ(s.run_rows(), 3);
        const std::uint16_t first = s.run_card(0), second = s.run_card(1);
        CHECK_COND(first != 0 && second != 0 && first != second);
        std::array<std::uint16_t, report_card::kMaxCards> nn;
        std::uint64_t multi = 0;
        CHECK_EQ(report_card::hw::all_numbers(nn), 2u);
        // Precondition of the bug: one charger (one lead in numbers()) with two entries. PID 0 alone is two chargers (the list names it):
        // both are leads already and the landing worked before; it stays covered.
        const std::size_t leads = report_card::hw::numbers(nn);
        CHECK_EQ(leads, pid0 == 2 ? 2u : 1u);
        CHECK_EQ(report_card::hw::numbers_with_lists(nn, multi), 2u);   // a row for each list
        CHECK_EQ(multi, pid0 == 2 ? std::uint64_t(0) : std::uint64_t(3));
        // Open PD Spec: after a START of several runs it lands on Lists, the last row selected.
        ui.goto_page(uint8_t(Page::Lines), g_now);
        ui.push_menu(Menu::PdSpec, g_now + 10);
        run_main(ui, 200);
        PdSpecPage &p = *ui.pd_spec_page();
        CHECK_EQ(int(p.stage()), int(PdSpecPage::Stage::Lists));
        const auto press = [&](Button b) { g_now += 30; ui.on_button(b, ButtonEvent::Short, g_now); run_main(ui, 120); };
        // OK on a row before the last: that run's card on its PD SPEC section; BACK returns to Lists on the same row.
        for (int row = 1; row >= 0; row--) {
            const std::uint16_t want = s.run_card(row);
            if (row == 1) press(Button::Minus);   // the last row selected -> row 1
            while (p.list_selected() > row) press(Button::Minus);
            if (s.run_row(row).flags & PdSpecSession::kRowSame) continue;
            press(Button::Ok);
            CHECK_EQ(int(ui.menu()), int(Menu::Cards));
            CardsPage *cp = ui.cards_page();
            CHECK_EQ(cp != nullptr, true);
            if (cp) {
                CHECK_EQ(int(cp->mode()), int(CardsPage::Mode::Spec));
                CHECK_EQ(int(cp->card_no()), int(want));
            }
            press(Button::Back);
            CHECK_EQ(int(ui.menu()), int(Menu::PdSpec));
            CHECK_EQ(int(p.stage()), int(PdSpecPage::Stage::Lists));
            CHECK_EQ(p.list_selected(), row);
        }
        press(Button::Back);   // BACK closes the result: Review
        CHECK_EQ(int(p.stage()), int(PdSpecPage::Stage::Review));
        std::uint16_t last = 0;
        CHECK_EQ(report_card::hw::last_spec(last), true);
        CHECK_EQ(p.has_last(), true);
        press(Button::Plus);
        press(Button::Plus);
        CHECK_EQ(p.last_focused(), true);
        press(Button::Ok);
        CHECK_EQ(int(ui.menu()), int(Menu::Cards));
        CardsPage *cp = ui.cards_page();
        if (cp) {
            CHECK_EQ(int(cp->mode()), int(CardsPage::Mode::Spec));
            CHECK_EQ(int(cp->card_no()), int(last));
        }
        press(Button::Back);
        CHECK_EQ(int(ui.menu()), int(Menu::PdSpec));
        CHECK_EQ(int(p.stage()), int(PdSpecPage::Stage::Review));
        CHECK_EQ(p.last_focused(), true);
        while (ui.menu_depth() > 0) ui.pop_menu(g_now += 50);
    }
    stub_cards_reset();
}

// The sink's vendor chain re-announces the list when it ends: the START window stays open while it runs (no Request goes out), and the
// run starts once the chain is over and the list has been quiet.
void test_settle_waits_for_the_vendor_chain() {
    fixture();
    std::unique_ptr<Ui> h; Ui &ui = boot(h);
    PdSpecSession &s = ui.pd_spec();
    g_stub.ext.caps_ext.valid = true;
    g_stub.xiaomi_chain = true;
    CHECK_EQ(int(s.start(1u << int(sc::Family::Transitions), g_now)), int(sc::StartResult::Ok));
    run(ui, 3000);   // past kCapsSettleMs: without the gate the plan is made and the first Request goes out
    CHECK_EQ(s.running(), true);
    CHECK_EQ(g_stub.requests, 0);
    g_stub.xiaomi_chain = false;
    run(ui, 2500);
    CHECK_EQ(g_stub.requests > 0, true);
    s.cancel();
    finish(ui);
    CHECK_EQ(s.running(), false);
}

int main() {
    test_settle_waits_for_the_vendor_chain();
    test_start_reads_the_vid_first();
    test_another_list_joins_the_charger_tests_card();
    test_each_list_of_a_start_keeps_its_own_run();
    test_lists_and_last_result_open_the_runs_card();
    test_warm_start_real_rd_off_gap();
    test_warm_start_asks_the_cable_gated_list();
    test_warm_start_gap_fallback_hard_reset();
    test_warm_start_back_inside_the_gap();
    test_end_forgets_the_presented_cable();
    test_the_limit_identity_comes_and_goes();
    test_warm_start_presents_the_cable();
    test_unlock_passes_present_in_turn();
    test_unlock_cancel_between_passes();
    test_saves_between_runs_pass_the_flash_gate();
    test_warm_wait_abort_gives_back();
    test_warm_start_without_a_spoof_is_unchanged();
    test_warm_start_refused_ra_refuses();
    test_warm_start_lab_contract_reattaches();
    test_warm_start_reattach_failure_refuses();
    test_warm_start_self_powered_does_not_detach();
    test_warm_start_with_a_users_spoof();
    test_self_powered_runs();
    test_the_result_goes_on_the_card();
    test_the_full_run_goes_in_a_run_file();
    test_a_part_run_keeps_the_full_one();
    test_the_save_is_one_write_a_pass();
    test_the_stepped_save_matches_the_whole_save();
    test_the_save_gives_up_on_a_busy_link();
    test_a_new_card_at_the_cap_is_trimmed_without_its_section();
    test_the_card_is_the_chargers_and_named();
    test_start_alone();
    test_a_changed_list_stops_with_the_record();
    test_the_run_asks_for_the_scedb();
    test_capture_takes_over_only_what_nobody_waits_for();
    test_a_refused_capture_names_the_holder_once_a_run();
    test_start_alone_with_a_spoof_does_not_detach();
    test_unplug_mid_run_frees_the_line();
    test_wait_gives_up_and_the_start_byte_resets();
    test_warm_wait_wakes_a_dark_source();
    test_warm_wait_cable_not_read_is_refused();
    test_warm_wait_wrong_line_is_refused();
    test_warm_wait_unseen_blink_hard_resets_for_the_cable();
    test_warm_wait_unseen_blink_cable_not_read_is_refused();
    test_warm_wait_no_pd_source_skips_the_hard_reset();
    test_warm_wait_up_give_up_keeps_the_rd_and_the_contract();
    test_dark_source_gives_up_and_is_reattached_plainly();
    test_back_in_a_dark_wait_reattaches_plainly();
    test_dark_gap_yields_to_a_new_owner_and_to_inline();
    test_cold_wait_has_no_wake();
    test_start_warns_when_the_list_changed();
    test_wait_start_holds_after_the_caps();
    return test_report("test_ui_pdspec_session");
}
