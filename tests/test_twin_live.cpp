// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the device twin's live proof (k2::twin::live::Runner): a simulated charger behind a fake Env, one case per
// verdict, the order of the calls (impersonate before detach, release before the next twin, the K2's own caps back at the end),
// cancel from every phase, and the refusals that touch nothing.
#include <array>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <string>
#include <vector>

#include "k2/twin/live.hpp"
#include "test_util.h"

using namespace k2;
using namespace k2::twin;
using namespace k2::twin::live;
using live::Verdict;   // the suite TU has more than one Verdict

namespace {

constexpr std::uint32_t fx(unsigned mv, unsigned ma) { return (mv / 50u) << 10 | ma / 10u; }

pd::SourceCaps caps_of(std::initializer_list<std::uint32_t> words) {
    pd::SourceCaps c;
    c.valid = true;
    c.spec_rev = 2;
    for (std::uint32_t w : words) c.pdos[c.num_pdos++] = pd::decode_pdo(w);
    return c;
}

Twin twin_of(std::initializer_list<std::uint32_t> sink, const char* name) {
    Twin t;
    for (std::size_t i = 0; name[i] && i < kNameMax; ++i) t.name[i] = name[i];
    for (std::uint32_t w : sink) t.pdos[t.num_pdos++] = w;
    return t;
}

const Twin kPixel = twin_of({0x3601912C, 0x0002D12C, 0xC0DC323C}, "Pixel");
const Twin kLaptop = twin_of({0x3601912C}, "Laptop");
const Twin kOp15 = twin_of({0x2601912C, 0x0002D12C, 0x0003C12C, 0xC0DC3264}, "OP15");
// C1 with the plain cable: fixed 5/9/12/15/20 V 3 A, PPS 3.3-11 V 3 A (pos 6)
const pd::SourceCaps kC1 = caps_of({0x0A01912C, 0x0002D12C, 0x0003C12C, 0x0004B12C, 0x0006412C, 0xC8DC323C, 0xC990323C});

enum class Mode { Grant, Reject, NoPsRdy, Timeout, OutOfBand, Over, Reset };
enum class Ev { None, Dark, Attach, Reply, Release, Wake, EprList, Claim };

// The charger behind the K2, the Env the runner talks to, and the clock: step() advances 10 ms at a time.
struct Sim : Env {
    std::map<std::uint8_t, Twin> twins;
    std::vector<std::string> log;
    std::map<std::uint8_t, Slot> recorded;
    pd::SourceCaps caps = kC1, caps_after = kC1;
    pd::SourceCaps epr_list{};   // the EPR list read beside the SPR one (invalid = none)
    // As the hardware: an attach drops the EPR list read before (the engine's reset_source); ask_epr_list() reads it again 60 ms later,
    // or the charger refuses (epr_refuses).
    bool epr_drops = false, epr_shown = true, epr_refuses = false;
    int epr_asks = 0;
    // The source's power claim (Source_Capabilities_Extended): an attach drops it, ask_claim() reads it again 60 ms later (or never: claim_silent).
    // chain_hold_ms: the K2's own vendor chain is active that long after every attach (Input::chain_busy).
    bool claim_drops = false, claim_silent = false;
    int claim_asks = 0;
    std::uint32_t chain_hold_ms = 0, chain_until = 0, last_attach_at = 0, claim_ask_at = 0;
    Facts facts{};
    bool swap_caps = false, no_caps = false, never_dark = false, self_powered = false, busy = false, inline_link = false;
    // A charger that has not offered yet: it lists `offer` once the K2 presents Rd (wake), unless wake_answers is false.
    bool wakeable = false, wake_refused = false, wake_answers = true;
    // A charger that lists in two steps (`two-step-list`): every attach shows the first late_from offers, late_ms later all of them.
    int late_from = 0;
    std::uint32_t late_ms = 390, late_at = 0, planned_at = 0;
    pd::SourceCaps late_full{};
    void list_short() {
        if (late_from == 0) return;
        late_full = caps;
        while (caps.num_pdos > late_from) caps.pdos[--caps.num_pdos] = {};
        late_at = now + late_ms;
    }
    pd::SourceCaps offer = kC1;
    std::vector<std::uint32_t> before;   // the list from before the K2's own vendor chain (Input::before_chain)
    pd::Err req_err = pd::Err::Ok;
    Mode mode = Mode::Grant;
    std::uint32_t now = 1000, seq = 1, cap_mv = 36000, session = 7;   // session: moves on every detach and every attach, as the driver's
    int vbus = 5000;
    pd::SinkStatus sink;
    Ev ev = Ev::None;
    std::uint32_t ev_at = 0;
    pd::Choice last{};
    bool finished_called = false;
    Reason fin = Reason::Done;
    Runner r;

    Sim() {
        sink.state = pd::SinkState::Ready;
        sink.pos = 1;
        twins[1] = kPixel;
        twins[2] = kLaptop;
        twins[3] = kOp15;
    }

    bool load(std::uint8_t seq_no, Twin& out) override {
        auto it = twins.find(seq_no);
        if (it == twins.end()) return false;
        out = it->second;
        return true;
    }
    void impersonate(const Twin* t) override { log.push_back(t ? std::string("impersonate ") + t->name.data() : "impersonate none"); }
    void vendor_chain(bool allowed) override { log.push_back(allowed ? "chain on" : "chain off"); }
    void detach() override {
        log.push_back("detach");
        sink.state = pd::SinkState::Idle;
        ev = Ev::Dark; ev_at = now + 100;
    }
    void attach() override {
        log.push_back("attach");
        ev = Ev::Attach; ev_at = now + 200;
    }
    void hold() override {
        log.push_back("hold");
        ev = Ev::Attach; ev_at = now + 200;
    }
    pd::Err request(pd::Choice c) override {
        log.push_back("request pos " + std::to_string(c.pos) + " mv " + std::to_string(c.mv) + " ma " + std::to_string(c.ma));
        last = c;
        planned_at = now;
        if (req_err != pd::Err::Ok) return req_err;
        sink.state = pd::SinkState::Requesting;
        sink.result = pd::SinkResult::None;
        ev = Ev::Reply; ev_at = now + 100;
        return pd::Err::Ok;
    }
    pd::Err ask_epr_list() override {
        log.push_back("ask epr");
        ++epr_asks;
        sink.epr_info = pd::EprInfo::Pending;
        ev = Ev::EprList; ev_at = now + 60;
        return pd::Err::Ok;
    }
    pd::Err ask_claim() override {
        log.push_back("ask claim");
        ++claim_asks;
        claim_ask_at = now;
        if (!claim_silent) { ev = Ev::Claim; ev_at = now + 60; }
        return pd::Err::Ok;
    }
    void release() override {
        log.push_back("release");
        sink.state = pd::SinkState::Transition;
        ev = Ev::Release; ev_at = now + 100;
    }
    bool wake() override {
        log.push_back("wake");
        if (wake_refused) return false;
        if (wake_answers) { ev = Ev::Wake; ev_at = now + 400; }
        return true;
    }
    void unwake() override { log.push_back("unwake"); }
    void record(std::uint8_t seq_no, const Slot& s) override { recorded[seq_no] = s; log.push_back(std::string("record ") + std::to_string(seq_no) + " " + name(s.verdict)); }
    void finished(Reason why) override { finished_called = true; fin = why; char d[32]; log.push_back(std::string("finished ") + std::string(k2::strpack::unpack(name(why), d))); }

    int level_of(const pd::Choice& c) const {
        if (c.mv != 0) return int(c.mv);
        return int(c.pos <= caps.num_pdos ? caps.pdos[c.pos - 1].max_mv : epr_list.pdos[c.pos - 1].max_mv);
    }

    void fire() {
        if (ev == Ev::None || now < ev_at) return;
        const Ev e = ev;
        ev = Ev::None;
        switch (e) {
            case Ev::Dark: vbus = never_dark ? 5000 : 0; ++session; break;
            case Ev::Attach:
                ++session;
                if (swap_caps) caps = caps_after;
                if (!no_caps) { ++seq; sink.state = pd::SinkState::Ready; sink.pos = 1; sink.result = pd::SinkResult::None; vbus = 5000; }
                if (epr_drops) { epr_shown = false; sink.epr_info = pd::EprInfo::None; }
                if (claim_drops) facts.claim_w = 0;
                last_attach_at = now;
                list_short();
                chain_until = now + chain_hold_ms;
                break;
            case Ev::Claim: facts.claim_w = 65; break;
            case Ev::EprList:
                if (epr_refuses) sink.epr_info = pd::EprInfo::Refused;
                else { epr_shown = true; sink.epr_info = pd::EprInfo::Got; }
                break;
            case Ev::Reply:
                switch (mode) {
                    case Mode::Grant: sink.state = pd::SinkState::Ready; sink.pos = last.pos; vbus = level_of(last); break;
                    case Mode::Reject: sink.state = pd::SinkState::Ready; sink.pos = 1; sink.result = pd::SinkResult::Rejected; break;
                    case Mode::NoPsRdy: break;
                    case Mode::Timeout: sink.state = pd::SinkState::Failed; sink.result = pd::SinkResult::Timeout; break;
                    case Mode::OutOfBand: sink.state = pd::SinkState::Ready; sink.pos = last.pos; break;
                    case Mode::Over: sink.state = pd::SinkState::Ready; sink.pos = last.pos; vbus = 40000; break;
                    case Mode::Reset: sink.state = pd::SinkState::Idle; sink.result = pd::SinkResult::HardReset; break;
                }
                break;
            case Ev::Release:
                sink.state = pd::SinkState::Ready; sink.pos = 1; sink.result = pd::SinkResult::None; vbus = 5000;
                break;
            case Ev::Wake:   // Rd on: the charger raises 5 V, lists, and the K2 takes the 5 V contract
                caps = offer; list_short(); last_attach_at = now; ++seq; sink.state = pd::SinkState::Ready; sink.pos = 1; sink.result = pd::SinkResult::None; vbus = 5000;
                break;
            case Ev::None: break;
        }
    }

    Input input() const {
        Input in;
        in.now = now;
        in.vbus_mv = vbus;
        in.caps = &caps;
        in.epr = epr_list.valid && epr_shown ? &epr_list : nullptr;
        in.facts = facts;
        in.caps_seq = seq;
        in.session = session;
        in.sink = sink;
        in.cap_mv = cap_mv;
        in.self_powered = self_powered;
        in.busy = busy;
        in.inline_link = inline_link;
        in.wakeable = wakeable;
        in.chain_busy = now < chain_until;
        in.before_chain = before;
        return in;
    }
    // A charger waiting on the plug that has not offered: no list, VBUS dark.
    void waiting() {
        caps = pd::SourceCaps{};
        vbus = 0;
        wakeable = true;
        sink.state = pd::SinkState::Idle;
    }

    Refusal start(std::initializer_list<std::uint8_t> seqs, bool confirmed = true) {
        std::vector<std::uint8_t> v(seqs);
        return r.start(*this, v, input(), confirmed);
    }
    // Runs until the runner stops or `ms` pass.
    void run(std::uint32_t ms = 120000) {
        for (std::uint32_t t = 0; t < ms && r.running(); t += 10) step();
    }
    void step() {
        now += 10;
        fire();
        if (late_at != 0 && now >= late_at) {   // the longer list; the sink asks its 5 V again at once
            late_at = 0;
            caps = late_full;
            ++seq;
        }
        r.poll(input());
    }
    int index_of(const std::string& prefix, std::size_t from = 0) const {
        for (std::size_t i = from; i < log.size(); ++i)
            if (log[i].compare(0, prefix.size(), prefix) == 0) return int(i);
        return -1;
    }
    int count_of(const std::string& prefix) const {
        int n = 0;
        for (const auto& l : log) if (l.compare(0, prefix.size(), prefix) == 0) ++n;
        return n;
    }
};

}  // namespace

static void test_refusals_touch_nothing() {
    {
        Sim s;
        CHECK_EQ(int(s.start({1}, false)), int(Refusal::NeedConfirm));
        CHECK_COND(!s.r.running());
        CHECK_COND(s.log.empty());
    }
    {
        Sim s;
        s.busy = true;
        CHECK_EQ(int(s.start({1})), int(Refusal::Busy));
        CHECK_COND(s.log.empty());
    }
    {
        Sim s;
        s.inline_link = true;
        CHECK_EQ(int(s.start({1})), int(Refusal::Inline));
        CHECK_COND(s.log.empty());
    }
    {
        Sim s;
        s.cap_mv = 0;
        CHECK_EQ(int(s.start({1})), int(Refusal::NoMonitor));
        s.cap_mv = 36000;
        s.vbus = -1;
        CHECK_EQ(int(s.start({1})), int(Refusal::NoMonitor));
    }
    {
        Sim s;
        s.vbus = 0;
        CHECK_EQ(int(s.start({1})), int(Refusal::NoSource));
        s.vbus = 5000;
        s.caps.valid = false;
        CHECK_EQ(int(s.start({1})), int(Refusal::NoSource));
        CHECK_COND(s.log.empty());
    }
    {
        Sim s;
        CHECK_EQ(int(s.start({})), int(Refusal::NoTwins));
        CHECK_EQ(int(s.start({1})), int(Refusal::None));
        CHECK_EQ(int(s.start({2})), int(Refusal::Busy));   // a run owns the link
    }
}

static void test_granted_pps() {
    Sim s;
    CHECK_EQ(int(s.start({1})), int(Refusal::None));
    CHECK_COND(s.r.running());
    s.run();
    CHECK_COND(!s.r.running());
    CHECK_COND(s.finished_called);
    CHECK_EQ(int(s.fin), int(Reason::Done));
    CHECK_EQ(int(s.r.slot(1).verdict), int(Verdict::Granted));
    CHECK_COND(s.r.slot(1).measured_mv == 11000);
    // What the run asked stays with the verdict: a later prediction (here AVS 15 V 2 A) takes its level from there.
    Outcome later;
    later.kind = Kind::Avs; later.mv = 15000; later.ma = 2000; later.mw = 30000;
    to_asked(s.r.slot(1), later);
    CHECK_EQ(int(later.mv), 11000); CHECK_EQ(int(later.ma), 3000); CHECK_EQ(int(later.mw), 33000);
    to_asked(Slot{}, later);
    CHECK_EQ(int(later.mw), 33000);
    // The request is what predict chose for the Pixel on this charger: PPS position 6, 11.00 V, 3.00 A
    CHECK_EQ(s.last.pos, 6u);
    CHECK_EQ(s.last.mv, 11000u);
    CHECK_EQ(s.last.ma, 3000u);
    // Order: impersonate, detach, attach, request, release, then the K2's own words back with a last attach cycle
    const int imp = s.index_of("impersonate Pixel"), det = s.index_of("detach"), att = s.index_of("attach"), req = s.index_of("request");
    const int rel = s.index_of("release"), none = s.index_of("impersonate none");
    CHECK_COND(imp == 0 && det > imp && att > det && req > att && rel > req && none > rel);
    CHECK_COND(s.index_of("detach", none) > none && s.index_of("attach", none) > none);
    CHECK_EQ(s.log.back() == "finished done", true);
    CHECK_EQ(s.count_of("request"), 1);
}

static void test_five_volts_needs_no_request() {
    Sim s;
    s.start({2});
    s.run();
    CHECK_EQ(int(s.r.slot(2).verdict), int(Verdict::Granted));
    CHECK_EQ(s.count_of("request"), 0);
    CHECK_EQ(s.count_of("release"), 0);
    CHECK_COND(s.r.slot(2).measured_mv >= 4750 && s.r.slot(2).measured_mv <= 5250);
}

static void test_skipped_touches_nothing() {
    // the monitor ceiling is 9 V: the Pixel's 11 V level is above it, so nothing is sent for it
    Sim s;
    s.cap_mv = 9000;
    s.start({1});
    s.run();
    CHECK_EQ(int(s.r.slot(1).verdict), int(Verdict::Skipped));
    CHECK_EQ(int(s.r.slot(1).skip), int(Skip::AboveCeiling));
    CHECK_EQ(s.count_of("chain"), 0);
    CHECK_EQ(s.count_of("detach"), 0);
    CHECK_EQ(s.count_of("attach"), 0);
    CHECK_EQ(s.count_of("impersonate"), 0);
    CHECK_EQ(int(s.fin), int(Reason::Done));
}

static void test_skipped_no_twin_and_no_prediction() {
    Sim s;
    s.twins[4] = twin_of({fx(12000, 3000)}, "Odd");   // PDO 1 is not 5 V: nothing usable
    s.start({9, 4, 2});
    s.run();
    CHECK_EQ(int(s.r.slot(9).skip), int(Skip::NoTwin));
    CHECK_EQ(int(s.r.slot(4).verdict), int(Verdict::Skipped));
    CHECK_EQ(int(s.r.slot(4).skip), int(Skip::NoPrediction));
    CHECK_EQ(int(s.r.slot(2).verdict), int(Verdict::Granted));
}

static void test_refused() {
    Sim s;
    s.mode = Mode::Reject;
    s.start({1});
    s.run();
    CHECK_EQ(int(s.r.slot(1).verdict), int(Verdict::Refused));
    CHECK_EQ(s.last.pos, 6u);
}

static void test_no_ps_rdy() {
    Sim s;
    s.mode = Mode::NoPsRdy;   // never answers: the backstop decides
    s.start({1});
    s.run();
    CHECK_EQ(int(s.r.slot(1).verdict), int(Verdict::NoPsRdy));
    Sim t;
    t.mode = Mode::Timeout;   // the engine says so itself
    t.start({1});
    t.run();
    CHECK_EQ(int(t.r.slot(1).verdict), int(Verdict::NoPsRdy));
}

static void test_out_of_band() {
    Sim s;
    s.mode = Mode::OutOfBand;   // contract Ready at the PPS level but VBUS stays at 5 V
    s.start({1});
    s.run();
    CHECK_EQ(int(s.r.slot(1).verdict), int(Verdict::OutOfBand));
    CHECK_COND(s.r.slot(1).measured_mv >= 4900 && s.r.slot(1).measured_mv <= 5100);
    CHECK_EQ(s.count_of("release"), 1);
}

static void test_unsafe_overvoltage_releases_at_once() {
    Sim s;
    s.mode = Mode::Over;   // 40 V on a 36 V monitor
    s.start({1});
    s.run();
    CHECK_EQ(int(s.r.slot(1).verdict), int(Verdict::Unsafe));
    CHECK_COND(s.r.slot(1).measured_mv >= 40000);
    CHECK_EQ(s.count_of("release"), 1);
    CHECK_EQ(int(s.fin), int(Reason::Done));
}

static void test_reset() {
    Sim s;
    s.mode = Mode::Reset;
    s.start({1});
    s.run();
    CHECK_EQ(int(s.r.slot(1).verdict), int(Verdict::Reset));
}

static void test_no_caps() {
    Sim s;
    s.no_caps = true;   // the charger never lists after the attach
    s.start({1});
    s.run();
    CHECK_EQ(int(s.r.slot(1).verdict), int(Verdict::NoCaps));
    CHECK_EQ(s.count_of("request"), 0);
    CHECK_EQ(int(s.fin), int(Reason::Done));
}

static void test_replan_on_the_fresh_list() {
    // The charger shows another list to the twin than to the K2: 5/9 V only. The Pixel's 9 V fixed level is what is requested.
    Sim s;
    s.caps_after = caps_of({fx(5000, 3000), fx(9000, 3000)});
    s.swap_caps = true;
    s.start({1});
    s.run();
    CHECK_EQ(int(s.r.slot(1).verdict), int(Verdict::Granted));
    CHECK_EQ(s.last.pos, 2u);
    CHECK_EQ(s.last.mv, 0u);
    CHECK_COND(s.r.slot(1).measured_mv == 9000);
}

static void test_replan_skips_when_the_list_has_nothing() {
    Sim s;
    s.caps_after = caps_of({fx(5000, 1500)});   // 5 V only: the Pixel falls to FiveV, which is a grant at 5 V without a request
    s.swap_caps = true;
    s.start({1});
    s.run();
    CHECK_EQ(s.count_of("request"), 0);
    CHECK_EQ(int(s.r.slot(1).verdict), int(Verdict::Granted));
}

static void test_request_errors_skip() {
    {
        Sim s;
        s.req_err = pd::Err::OverCap;
        s.start({1});
        s.run();
        CHECK_EQ(int(s.r.slot(1).verdict), int(Verdict::Skipped));
        CHECK_EQ(int(s.r.slot(1).skip), int(Skip::AboveCeiling));
    }
    {
        Sim s;
        s.req_err = pd::Err::BadChoice;
        s.start({1});
        s.run();
        CHECK_EQ(int(s.r.slot(1).skip), int(Skip::RequestRefused));
    }
    {
        Sim s;
        s.req_err = pd::Err::Inline;   // a sink appeared behind the K2: the run stops, it is not a verdict
        s.start({1});
        s.run();
        CHECK_EQ(int(s.fin), int(Reason::Busy));
        CHECK_COND(s.finished_called);
        CHECK_EQ(s.log.back() == "finished ports taken", true);
    }
}

static void test_several_twins_release_between() {
    Sim s;
    s.start({1, 3, 2});
    s.run();
    CHECK_EQ(int(s.r.slot(1).verdict), int(Verdict::Granted));
    CHECK_EQ(int(s.r.slot(3).verdict), int(Verdict::Granted));
    CHECK_EQ(int(s.r.slot(2).verdict), int(Verdict::Granted));
    CHECK_EQ(s.count_of("impersonate Pixel"), 1);
    CHECK_EQ(s.count_of("impersonate OP15"), 1);
    CHECK_EQ(s.count_of("impersonate Laptop"), 1);
    // the first twin is released before the second one's impersonation and detach
    const int rel1 = s.index_of("release");
    const int imp2 = s.index_of("impersonate OP15");
    CHECK_COND(rel1 >= 0 && imp2 > rel1);
    CHECK_EQ(s.r.done_count(), 3u);
    CHECK_EQ(s.r.count(), 3u);
    CHECK_EQ(s.count_of("impersonate none"), 1);   // the K2's own words back once, at the end
}

static void test_never_dark_detach_is_short() {
    Sim s;
    s.never_dark = true;   // a source that never drops VBUS (the detach cannot be seen)
    s.start({2, 2});
    const std::uint32_t t0 = s.now;
    s.run();
    CHECK_EQ(int(s.r.slot(2).verdict), int(Verdict::Granted));
    // first detach waits kDarkMs, the second only kDetachQuickMs, the restore cycle the same: well under 3 x kDarkMs
    CHECK_COND(s.now - t0 < kDarkMs + 4 * kDetachQuickMs + 4 * kCapsMs);
}

static void test_self_powered_holds_instead_of_detaching() {
    Sim s;
    s.self_powered = true;
    s.start({1});
    s.run();
    CHECK_EQ(int(s.r.slot(1).verdict), int(Verdict::Granted));
    CHECK_EQ(s.count_of("detach"), 0);
    CHECK_COND(s.count_of("hold") >= 1);
}

static void test_cancel_in_hold() {
    Sim s;
    s.start({1, 3});
    // run until the request is out and VBUS is at 11 V, then cancel
    for (int i = 0; i < 6000 && s.sink.pos != 6; ++i) s.step();
    CHECK_EQ(s.sink.pos, 6u);
    s.r.cancel();
    CHECK_COND(!s.r.running());
    CHECK_EQ(int(s.fin), int(Reason::Cancelled));
    CHECK_EQ(int(s.r.slot(1).verdict), int(Verdict::Cancelled));
    CHECK_EQ(s.count_of("release"), 1);
    CHECK_COND(s.index_of("impersonate none") > s.index_of("release"));
    CHECK_EQ(s.count_of("impersonate OP15"), 0);   // the second twin never started
    // cancel on an idle runner does nothing
    const std::size_t n = s.log.size();
    s.r.cancel();
    CHECK_EQ(s.log.size(), n);
}

static void test_cancel_in_dark_reattaches() {
    Sim s;
    s.start({1});
    s.step();
    CHECK_COND(s.index_of("detach") >= 0);
    CHECK_EQ(s.count_of("attach"), 0);
    s.r.cancel();
    CHECK_COND(s.index_of("attach") > s.index_of("detach"));
    CHECK_EQ(s.count_of("release"), 0);
    CHECK_EQ(int(s.fin), int(Reason::Cancelled));
    CHECK_COND(s.index_of("impersonate none") >= 0);
}

static void test_busy_mid_run_cancels() {
    Sim s;
    s.start({1});
    for (int i = 0; i < 100; ++i) s.step();
    s.busy = true;
    s.step();
    CHECK_COND(!s.r.running());
    CHECK_EQ(int(s.fin), int(Reason::Busy));
}

static void test_names() {
    CHECK_STR(name(Verdict::Granted), "granted");
    CHECK_STR(name(Verdict::NoPsRdy), "no PS_RDY");
    CHECK_STR(name(Skip::AboveCeiling), "above the monitor ceiling");
    CHECK_STR(name(Refusal::NeedConfirm), "confirm needed");
    CHECK_EQ(sizeof(Slot), 8u);
}

// ---- wake on prove: a charger that has not offered yet ----

static void test_may_wake_table() {
    using raguard::WaitKind;
    CHECK_COND(may_wake(WaitKind::ChargerWaiting, 0, false));       // a charger waiting for a sink: VBUS dark, Rp steady
    CHECK_COND(may_wake(WaitKind::Unknown, 5000, false));           // VBUS up and no list
    CHECK_COND(!may_wake(WaitKind::Unknown, 0, false));             // no history, nothing on the line
    CHECK_COND(!may_wake(WaitKind::Unknown, -1, false));
    CHECK_COND(!may_wake(WaitKind::NoSource, 0, false));
    CHECK_COND(!may_wake(WaitKind::DualRolePort, 0, false));        // a phone alone must not become a source
    CHECK_COND(!may_wake(WaitKind::DualRolePort, 5000, false));
    CHECK_COND(!may_wake(WaitKind::ChargerWaiting, 0, true));       // a sink sits behind the K2: its Rd stays alone
    CHECK_COND(!may_wake(WaitKind::Unknown, 5000, true));
}

static void test_wake_refusals_touch_nothing() {
    {
        Sim s;
        s.waiting();
        s.wakeable = false;                                          // a phone, or nothing: the old refusal
        CHECK_EQ(int(s.start({1})), int(Refusal::NoSource));
        CHECK_COND(s.log.empty());
    }
    {
        Sim s;
        s.waiting();
        CHECK_EQ(int(s.start({1}, false)), int(Refusal::NeedConfirm));   // the first press only arms: Rd is not presented
        CHECK_COND(!s.r.running());
        CHECK_COND(s.log.empty());
    }
    {
        Sim s;
        s.waiting();
        s.busy = true;
        CHECK_EQ(int(s.start({1})), int(Refusal::Busy));
        CHECK_COND(s.log.empty());
    }
    {
        Sim s;
        s.waiting();
        s.inline_link = true;
        CHECK_EQ(int(s.start({1})), int(Refusal::Inline));
        CHECK_COND(s.log.empty());
    }
    {
        Sim s;
        s.waiting();
        s.cap_mv = 0;
        CHECK_EQ(int(s.start({1})), int(Refusal::NoMonitor));
        CHECK_COND(s.log.empty());
    }
    {
        Sim s;
        s.waiting();
        s.wake_refused = true;                                       // the driver would not present Rd (a sink appeared)
        CHECK_EQ(int(s.start({1})), int(Refusal::Inline));
        CHECK_COND(!s.r.running());
        CHECK_EQ(s.count_of("unwake"), 0);
    }
}

static void test_wake_then_proof() {
    Sim s;
    s.waiting();
    CHECK_EQ(int(s.start({1})), int(Refusal::None));
    CHECK_COND(s.r.running());
    CHECK_COND(s.r.waking());
    CHECK_EQ(int(s.r.current()), 1);
    CHECK_EQ(s.log.size(), 1u);                                      // Rd presented, nothing else
    CHECK_COND(s.log[0] == "wake");
    s.run();
    CHECK_COND(s.r.woke());
    CHECK_COND(!s.r.waking());
    CHECK_EQ(int(s.fin), int(Reason::Done));
    CHECK_EQ(int(s.r.slot(1).verdict), int(Verdict::Granted));
    // Order: Rd, then the twin's words and the fresh attach, and only then a Request (never above 5 V before the caps).
    const int wake = s.index_of("wake"), imp = s.index_of("impersonate Pixel"), det = s.index_of("detach"), req = s.index_of("request");
    CHECK_COND(wake == 0 && imp > wake && det > imp && req > det);
    CHECK_EQ(s.count_of("wake"), 1);
    CHECK_EQ(s.count_of("unwake"), 0);                               // a finished run leaves the Rd to the owner (the page keeps it)
}

static void test_wake_skips_the_wake_when_a_list_exists() {
    Sim s;
    s.wakeable = true;                                               // caps are there: this is the ordinary proof
    CHECK_EQ(int(s.start({1})), int(Refusal::None));
    CHECK_COND(!s.r.waking());
    s.run();
    CHECK_COND(!s.r.woke());
    CHECK_EQ(s.count_of("wake"), 0);
    CHECK_EQ(int(s.r.slot(1).verdict), int(Verdict::Granted));
}

static void test_wake_no_offer_releases_and_says_so() {
    Sim s;
    s.waiting();
    s.wake_answers = false;                                          // legacy charger, or one that stays dark
    CHECK_EQ(int(s.start({1})), int(Refusal::None));
    const std::uint32_t t0 = s.now;
    s.run();
    CHECK_COND(s.now - t0 >= kWakeMs && s.now - t0 <= kWakeMs + 100);   // bounded, never forever
    CHECK_EQ(int(s.fin), int(Reason::NoOffer));
    CHECK_EQ(int(s.r.reason()), int(Reason::NoOffer));
    CHECK_STR(name(Reason::NoOffer), "no offer");
    CHECK_EQ(s.count_of("unwake"), 1);                               // Rd given back
    CHECK_EQ(int(s.r.slot(1).verdict), int(Verdict::NoCaps));
    CHECK_EQ(s.count_of("request"), 0);
    CHECK_EQ(s.count_of("impersonate"), 0);
    CHECK_EQ(s.count_of("detach"), 0);
    CHECK_COND(!s.r.running());
}

static void test_wake_cancel_gives_rd_back() {
    Sim s;
    s.waiting();
    s.start({1});
    for (int i = 0; i < 5; i++) s.step();                            // still waiting for the charger
    CHECK_COND(s.r.waking());
    s.r.cancel();
    CHECK_COND(!s.r.running());
    CHECK_EQ(int(s.fin), int(Reason::Cancelled));
    CHECK_EQ(s.count_of("unwake"), 1);
    CHECK_EQ(int(s.r.slot(1).verdict), int(Verdict::Cancelled));
    CHECK_EQ(s.count_of("attach"), 0);
    CHECK_EQ(s.count_of("request"), 0);
    CHECK_EQ(s.count_of("release"), 0);                              // nothing above 5 V was ever asked
}

static void test_wake_busy_mid_wake_cancels() {
    Sim s;
    s.waiting();
    s.start({1});
    s.step();
    s.inline_link = true;                                            // a sink appeared behind the K2
    s.step();
    CHECK_COND(!s.r.running());
    CHECK_EQ(int(s.fin), int(Reason::Busy));
    CHECK_EQ(s.count_of("unwake"), 1);
}

static void test_wake_then_skipped_twin_still_ends_done() {
    Sim s;
    s.waiting();
    s.cap_mv = 9000;                                                 // the Pixel's 11 V level is above the monitor: nothing is sent for it
    s.start({1});
    s.run();
    CHECK_EQ(int(s.fin), int(Reason::Done));
    CHECK_COND(s.r.woke());
    CHECK_EQ(int(s.r.slot(1).verdict), int(Verdict::Skipped));
    CHECK_EQ(int(s.r.slot(1).skip), int(Skip::AboveCeiling));
    CHECK_EQ(s.count_of("request"), 0);
    CHECK_EQ(s.count_of("detach"), 0);                               // nothing was impersonated: the wake is the whole run
}

// AVS and EPR levels: the twin is proven at the level predict() chose, the request carries the AVS voltage, an EPR level is asked by its
// position in the EPR list, the monitor ceiling keeps the proof under it, and a twin without the matching words is skipped.
static void test_avs_and_epr_levels() {
    constexpr std::uint32_t savs = 0xE0000000u | (300u << 10) | 500u;   // SPR AVS 9-20 V: 3 A to 15 V, 5 A to 20 V
    constexpr std::uint32_t twin_savs = 0xE0000000u | (200u << 10) | 225u;   // the device: 2 A / 2.25 A
    {   // SPR AVS: 20 V at the device's 2.25 A, position 3
        Sim s;
        s.caps = s.caps_after = caps_of({fx(5000, 3000), fx(9000, 3000), savs});
        s.twins[4] = twin_of({0x0A01912C, twin_savs}, "AvsPhone");
        CHECK_EQ(int(s.start({4})), int(Refusal::None));
        s.run();
        CHECK_EQ(int(s.r.slot(4).verdict), int(Verdict::Granted));
        CHECK_EQ(s.last.pos, 3u);
        CHECK_EQ(s.last.mv, 20000u);
        CHECK_EQ(s.last.ma, 2250u);
        CHECK_COND(s.r.slot(4).measured_mv == 20000);
    }
    {   // EPR: a 140 W charger's list beside its SPR one, a 5 A 50 V cable, a twin with EPR words: asked at position 8 (28 V 5 A)
        Sim s;
        s.caps = s.caps_after = caps_of({fx(5000, 3000), fx(9000, 3000), fx(20000, 5000)});
        s.epr_list = caps_of({fx(5000, 3000), fx(9000, 3000), fx(20000, 5000), 0, 0, 0, 0, fx(28000, 5000)});
        s.epr_list.epr = true;
        s.facts.cable_ma = 5000;
        s.facts.cable_mv = 50000;
        Twin t = twin_of({0x0A01912C, 0x0002D12C, fx(20000, 5000)}, "EprLaptop");
        t.num_epr = 1;
        t.epr[0] = fx(28000, 5000);
        s.twins[5] = t;
        CHECK_EQ(int(s.start({5})), int(Refusal::None));
        s.run();
        CHECK_EQ(int(s.r.slot(5).verdict), int(Verdict::Granted));
        CHECK_EQ(s.last.pos, 8u);
        CHECK_EQ(s.last.ma, 5000u);
        CHECK_COND(s.r.slot(5).measured_mv == 28000);
        // the Env was told which twin is impersonated before the attach (its EPR words travel with it)
        CHECK_COND(s.index_of("impersonate EprLaptop") < s.index_of("detach"));
        // the same twin without a cable that carries EPR: the 20 V level
        Sim u = s;
        u.facts.cable_mv = 20000;
        u.recorded.clear(); u.log.clear(); u.r = Runner{};
        CHECK_EQ(int(u.start({5})), int(Refusal::None));
        u.run();
        CHECK_EQ(u.last.pos, 3u);
        // and the monitor ceiling: a 48 V level on a 36 V monitor is skipped before anything is touched
        Sim w;
        w.caps = w.caps_after = s.caps;
        w.epr_list = caps_of({fx(5000, 3000), fx(9000, 3000), fx(20000, 5000), 0, 0, 0, 0, fx(28000, 5000), fx(48000, 5000)});
        w.epr_list.epr = true;
        w.facts = s.facts;
        Twin big = t;
        big.num_epr = 2;
        big.epr[1] = fx(48000, 5000);
        w.twins[6] = big;
        w.cap_mv = 36000;
        CHECK_EQ(int(w.start({6})), int(Refusal::None));
        w.run();
        CHECK_EQ(int(w.r.slot(6).verdict), int(Verdict::Skipped));
        CHECK_EQ(int(w.r.slot(6).skip), int(Skip::AboveCeiling));
        CHECK_EQ(w.count_of("request"), 0);
        // 48 V monitor: the same twin is proven at 48 V
        Sim x;
        x.caps = x.caps_after = w.caps;
        x.epr_list = w.epr_list;
        x.facts = w.facts;
        x.twins[6] = big;
        x.cap_mv = 48000;
        CHECK_EQ(int(x.start({6})), int(Refusal::None));
        x.run();
        CHECK_EQ(int(x.r.slot(6).verdict), int(Verdict::Granted));
        CHECK_EQ(x.last.pos, 9u);
    }
    {   // an EPR twin on a charger whose EPR list was not read: nothing EPR is asked, the 20 V level is
        Sim s;
        s.caps = s.caps_after = caps_of({fx(5000, 3000), fx(9000, 3000), fx(20000, 5000)});
        s.facts.cable_ma = 5000;
        s.facts.cable_mv = 50000;
        Twin t = twin_of({0x0A01912C, 0x0002D12C, fx(20000, 5000)}, "EprNoList");
        t.num_epr = 1;
        t.epr[0] = fx(28000, 5000);
        s.twins[5] = t;
        CHECK_EQ(int(s.start({5})), int(Refusal::None));
        s.run();
        CHECK_EQ(s.last.pos, 3u);
    }
}

// The hardware drops the charger's EPR list at every attach: after the twin's attach the run asks it again (once) before it plans, and an
// EPR level is proven only when the answer came. A refusal, a twin without EPR words or a cable at 20 V: never an EPR level, no hang.
static void test_epr_list_asked_after_the_attach() {
    const pd::SourceCaps spr = caps_of({fx(5000, 3000) | (1u << 23), fx(9000, 3000), fx(20000, 5000)});   // PDO 1: EPR capable
    const pd::SourceCaps epr = [&] {
        pd::SourceCaps e = caps_of({fx(5000, 3000) | (1u << 23), fx(9000, 3000), fx(20000, 5000), 0, 0, 0, 0, fx(28000, 5000)});
        e.epr = true;
        return e;
    }();
    Twin t = twin_of({0x0A01912C, 0x0002D12C, fx(20000, 5000)}, "EprLaptop");
    t.num_epr = 1;
    t.epr[0] = fx(28000, 5000);
    const auto rig = [&](Sim& s) {
        s.caps = s.caps_after = spr;
        s.epr_list = epr;
        s.epr_drops = true;
        s.facts.cable_ma = 5000;
        s.facts.cable_mv = 50000;
        s.twins[5] = t;
    };
    {   // the list read before START is gone after the attach: asked once, then pos 8
        Sim s;
        rig(s);
        CHECK_EQ(int(s.start({5})), int(Refusal::None));
        s.run();
        CHECK_EQ(int(s.r.slot(5).verdict), int(Verdict::Granted));
        CHECK_EQ(s.last.pos, 8u);
        CHECK_EQ(s.count_of("ask epr"), 2);   // for the plan, and again after the K2's own words are back (test_epr_list_comes_back_after_the_proof)
        CHECK_COND(s.index_of("attach") < s.index_of("ask epr") && s.index_of("ask epr") < s.index_of("request"));
    }
    {   // the charger refuses the question: the SPR plan (20 V), asked once
        Sim s;
        rig(s);
        s.epr_refuses = true;
        CHECK_EQ(int(s.start({5})), int(Refusal::None));
        s.run();
        CHECK_EQ(int(s.r.slot(5).verdict), int(Verdict::Granted));
        CHECK_EQ(s.last.pos, 3u);
        CHECK_EQ(s.count_of("ask epr"), 2);
    }
    {   // no answer at all (the sink's gate stays Pending): kEprListMs, then the SPR plan
        struct Mute : Sim { pd::Err ask_epr_list() override { log.push_back("ask epr"); sink.epr_info = pd::EprInfo::Pending; return pd::Err::Ok; } };
        Mute m;
        rig(m);
        CHECK_EQ(int(m.start({5})), int(Refusal::None));
        m.run();
        CHECK_EQ(int(m.r.slot(5).verdict), int(Verdict::Granted));
        CHECK_EQ(m.last.pos, 3u);
        CHECK_EQ(m.count_of("ask epr"), 2);
    }
    {   // a twin without EPR words, and a cable that carries 20 V only: nothing asked
        Sim s;
        rig(s);
        s.twins[5] = twin_of({0x0A01912C, 0x0002D12C, fx(20000, 5000)}, "SprLaptop");
        CHECK_EQ(int(s.start({5})), int(Refusal::None));
        s.run();
        CHECK_COND(s.count_of("ask epr") == 1 && s.index_of("ask epr") > s.index_of("impersonate none"));   // only the one after the restore
        CHECK_EQ(s.last.pos, 3u);
        Sim u;
        rig(u);
        u.facts.cable_mv = 20000;
        CHECK_EQ(int(u.start({5})), int(Refusal::None));
        u.run();
        CHECK_EQ(u.count_of("ask epr"), 0);
        CHECK_EQ(u.last.pos, 3u);
    }
}

// An attach drops the EPR list read beside the SPR one. The list the page showed before the proof is asked again after the last attach (the
// K2's own words back) and the run ends only then, so a prediction after the proof is the one before it (2026-12-21: EPR twins read
// "100W of 140W, limited by this charger" after a proof on a charger whose EPR list had been read).
static void test_epr_list_comes_back_after_the_proof() {
    const pd::SourceCaps spr = caps_of({fx(5000, 3000) | (1u << 23), fx(9000, 3000), fx(20000, 5000)});
    pd::SourceCaps epr = caps_of({fx(5000, 3000) | (1u << 23), fx(9000, 3000), fx(20000, 5000), 0, 0, 0, 0, fx(28000, 5000)});
    epr.epr = true;
    const auto rig = [&](Sim& s) {
        s.caps = s.caps_after = spr;
        s.epr_drops = true;
        s.facts.cable_ma = 5000;
        s.facts.cable_mv = 50000;
        s.twins[1] = twin_of({0x0A01912C, 0x0002D12C, fx(20000, 5000)}, "Spr");   // a twin that never uses EPR words
    };
    {   // list held at start: gone after the attaches, back when the run has ended
        Sim s;
        rig(s);
        s.epr_list = epr;
        CHECK_EQ(int(s.start({1})), int(Refusal::None));
        s.run();
        CHECK_EQ(int(s.fin), int(Reason::Done));
        CHECK_EQ(s.count_of("ask epr"), 1);
        CHECK_COND(s.index_of("ask epr") > s.index_of("impersonate none"));
        CHECK_COND(s.input().epr != nullptr && s.input().epr->num_pdos == 8);   // what predict() will be handed
        CHECK_EQ(s.log.back() == "finished done", true);
    }
    {   // refused or silent: the run still ends, Done (kEprListMs at most)
        Sim s;
        rig(s);
        s.epr_list = epr;
        s.epr_refuses = true;
        s.start({1});
        s.run();
        CHECK_EQ(int(s.fin), int(Reason::Done));
        CHECK_EQ(s.count_of("ask epr"), 1);
    }
    {   // no list was held at start: nothing is asked for the restore
        Sim s;
        rig(s);
        s.start({1});
        s.run();
        CHECK_EQ(s.count_of("ask epr"), 0);
        CHECK_EQ(int(s.fin), int(Reason::Done));
    }
    {   // several twins: one re-ask, after the last attach only
        Sim s;
        rig(s);
        s.epr_list = epr;
        s.twins[2] = twin_of({0x0A01912C, 0x0002D12C}, "Spr9");
        s.start({1, 2});
        s.run();
        CHECK_EQ(s.count_of("ask epr"), 1);
        CHECK_COND(s.index_of("ask epr") > s.index_of("impersonate none"));
    }
}

// The K2's own vendor chain (proactive Discover SVIDs, the 0x2717 chain) is no behaviour of the device being proven: a twin that does not
// declare SVID 0x2717 negotiates without it (2026-12-21: on a charger that lists 0x2717 the chain re-announced the list and every twin
// ended "link reset"). The Env is told before the first attach and told again on every way out.
static void test_the_chain_is_off_for_a_twin_without_the_svid() {
    Sim s;
    s.start({1});
    s.run();
    CHECK_EQ(int(s.r.slot(1).verdict), int(Verdict::Granted));
    const int off = s.index_of("chain off"), imp = s.index_of("impersonate Pixel"), det = s.index_of("detach"), on = s.index_of("chain on");
    CHECK_COND(off >= 0 && imp >= 0 && det > off);   // off before the first detach / attach of the twin
    CHECK_COND(on > s.index_of("release"));          // back on with the K2's own words, before the last attach
    CHECK_COND(on < s.index_of("detach", s.index_of("impersonate none")) || s.index_of("impersonate none") < on);
    CHECK_EQ(s.count_of("chain off"), 1);
    CHECK_EQ(s.log.back() == "finished done", true);
}

static void test_the_chain_stays_for_a_twin_that_declares_the_svid() {
    Sim s;
    Twin x = twin_of({0x3601912C, 0x0002D12C, 0xC0DC323C}, "Mi");
    x.decl.n_svids = 2;
    x.decl.svids[0] = 0xFF01;
    x.decl.svids[1] = 0x2717;
    s.twins[5] = x;
    s.start({5});
    s.run();
    CHECK_EQ(int(s.r.slot(5).verdict), int(Verdict::Granted));
    CHECK_EQ(s.count_of("chain off"), 0);
    CHECK_COND(s.index_of("chain on") >= 0 && s.index_of("chain on") < s.index_of("detach"));
    // an SVID list without it is not it
    Sim t;
    Twin y = x;
    y.decl.svids[1] = 0x05AC;
    t.twins[5] = y;
    t.start({5});
    t.run();
    CHECK_EQ(t.count_of("chain off"), 1);
}

static void test_the_chain_is_back_on_after_every_exit() {
    {   // cancel in the hold
        Sim s;
        s.mode = Mode::NoPsRdy;
        s.start({1});
        for (int i = 0; i < 2000 && s.index_of("request") < 0; ++i) s.step();
        CHECK_COND(s.count_of("chain off") == 1 && s.count_of("chain on") == 0);
        s.r.cancel();
        CHECK_EQ(s.count_of("chain on"), 1);
        CHECK_EQ(s.log.back() == "finished cancelled", true);
    }
    {   // cancel while dark
        Sim s;
        s.start({1});
        s.step();
        s.r.cancel();
        CHECK_EQ(s.count_of("chain off"), 1);
        CHECK_EQ(s.count_of("chain on"), 1);
    }
    {   // the ports taken mid-run
        Sim s;
        s.start({1});
        for (int i = 0; i < 20; ++i) s.step();
        s.busy = true;
        s.step();
        CHECK_EQ(int(s.fin), int(Reason::Busy));
        CHECK_EQ(s.count_of("chain on"), 1);
    }
    {   // a twin judged Reset, the run goes on to the next one and ends: on again, once
        Sim s;
        s.mode = Mode::Reset;
        s.start({1, 3});
        s.run();
        CHECK_EQ(s.count_of("chain on"), 1);
        CHECK_COND(s.index_of("chain on") > s.index_of("chain off"));
    }
    {   // a wake that finds no offer never touched the chain
        Sim s;
        s.waiting();
        s.wake_answers = false;
        s.start({1});
        s.run();
        CHECK_EQ(s.count_of("chain"), 0);
    }
}

// The source re-announces its list mid-hold (a vendor chain's last step, a budget change) and the sink answers with a Request for the same
// position: that is renegotiation, not a reset. The hold continues and is judged after the new PS_RDY. A Hard Reset is still Reset.
static void hold_until_granted_level(Sim& s) {
    for (int i = 0; i < 3000 && !(s.index_of("request") >= 0 && s.sink.state == pd::SinkState::Ready && s.sink.pos == s.last.pos && s.last.pos != 0); ++i) s.step();
}

static void test_reannounce_mid_hold_with_the_same_position_goes_on() {
    Sim s;
    s.start({1});
    hold_until_granted_level(s);
    for (int i = 0; i < 20; ++i) s.step();   // 200 ms in the band
    s.sink.state = pd::SinkState::Requesting;   // the source's new list: the sink re-requests position 6 (the pos stays)
    s.sink.result = pd::SinkResult::Ok;
    for (int i = 0; i < 5; ++i) s.step();
    s.sink.state = pd::SinkState::Transition;
    for (int i = 0; i < 5; ++i) s.step();
    CHECK_COND(s.r.running());
    s.sink.state = pd::SinkState::Ready;
    s.run();
    CHECK_EQ(int(s.r.slot(1).verdict), int(Verdict::Granted));
    CHECK_COND(s.r.slot(1).measured_mv == 11000);
    CHECK_EQ(s.count_of("request"), 1);   // the runner sent no request of its own for it
}

static void test_reannounce_mid_hold_at_five_volts_goes_on() {
    Sim s;
    s.start({2});
    // the 5 V proof: no request; wait for the attach, then the hold
    for (int i = 0; i < 3000 && s.index_of("attach") < 0; ++i) s.step();
    for (int i = 0; i < 400 && s.sink.state != pd::SinkState::Ready; ++i) s.step();
    for (int i = 0; i < 30; ++i) s.step();
    s.sink.state = pd::SinkState::Requesting;
    s.sink.pos = 1;
    for (int i = 0; i < 10; ++i) s.step();
    s.sink.state = pd::SinkState::Ready;
    s.run();
    CHECK_EQ(int(s.r.slot(2).verdict), int(Verdict::Granted));
}

static void test_a_renegotiation_that_never_ends_is_no_ps_rdy() {
    Sim s;
    s.start({1});
    hold_until_granted_level(s);
    s.sink.state = pd::SinkState::Requesting;
    s.sink.result = pd::SinkResult::Ok;
    s.run();   // it stays Requesting: not a reset (no Hard Reset happened) but no PS_RDY either
    CHECK_EQ(int(s.r.slot(1).verdict), int(Verdict::NoPsRdy));
}

static void test_hard_reset_mid_hold_stays_reset() {
    Sim s;
    s.start({1});
    hold_until_granted_level(s);
    s.sink.state = pd::SinkState::Idle;
    s.sink.pos = 0;
    s.sink.result = pd::SinkResult::HardReset;
    s.run();
    CHECK_EQ(int(s.r.slot(1).verdict), int(Verdict::Reset));
    // a renegotiation that ends in a Hard Reset
    Sim t;
    t.start({1});
    hold_until_granted_level(t);
    t.sink.state = pd::SinkState::Requesting;
    t.sink.result = pd::SinkResult::Ok;
    for (int i = 0; i < 5; ++i) t.step();
    t.sink.state = pd::SinkState::Idle;
    t.sink.pos = 0;
    t.sink.result = pd::SinkResult::HardReset;
    t.run();
    CHECK_EQ(int(t.r.slot(1).verdict), int(Verdict::Reset));
}

static void test_a_renegotiation_back_out_of_band_is_out_of_band() {
    Sim s;
    s.start({1});
    hold_until_granted_level(s);
    s.sink.state = pd::SinkState::Requesting;
    s.sink.result = pd::SinkResult::Ok;
    for (int i = 0; i < 5; ++i) s.step();
    s.sink.state = pd::SinkState::Ready;   // PS_RDY, but the new list's position sits at another voltage
    s.vbus = 7000;
    s.run();
    CHECK_EQ(int(s.r.slot(1).verdict), int(Verdict::OutOfBand));
}

// The source's power claim is dropped by an attach too, and the limiter of a prediction depends on it (the same list reads "limited by the
// cable" without it). A claim held at start is read again after the last attach, once the K2's own chain is quiet (a message in the source's
// re-announce slot draws a Hard Reset), and the run ends only then (2026-12-21).
static void test_claim_comes_back_after_the_proof() {
    const auto rig = [](Sim& s) {
        s.claim_drops = true;
        s.facts.claim_w = 65;
        s.chain_hold_ms = 900;
    };
    {
        Sim s;
        rig(s);
        s.start({1});
        s.run();
        CHECK_EQ(int(s.fin), int(Reason::Done));
        CHECK_EQ(s.count_of("ask claim"), 1);
        CHECK_COND(s.index_of("ask claim") > s.index_of("impersonate none"));
        CHECK_COND(s.claim_ask_at >= s.last_attach_at + 900);   // after the chain, never inside it
        CHECK_EQ(int(s.facts.claim_w), 65);
        CHECK_EQ(s.log.back() == "finished done", true);
    }
    {   // no claim at start: nothing is asked
        Sim s;
        rig(s);
        s.facts.claim_w = 0;
        s.start({1});
        s.run();
        CHECK_EQ(s.count_of("ask claim"), 0);
        CHECK_EQ(int(s.fin), int(Reason::Done));
    }
    {   // a source that never answers: the run still ends, Done, in bounded time
        Sim s;
        rig(s);
        s.claim_silent = true;
        s.start({1});
        s.run();
        CHECK_EQ(int(s.fin), int(Reason::Done));
        CHECK_EQ(s.count_of("ask claim"), 1);
    }
    {   // the claim survived the attaches (a source that re-sends it): nothing to ask
        Sim s;
        rig(s);
        s.claim_drops = false;
        s.start({1});
        s.run();
        CHECK_EQ(s.count_of("ask claim"), 0);
    }
    {   // a run that skips every twin touches nothing
        Sim s;
        rig(s);
        s.cap_mv = 9000;
        s.start({1});
        s.run();
        CHECK_EQ(s.count_of("ask claim"), 0);
    }
}

// The list in hand is the chain's (no AVS): a twin known by its Request alone, which asked AVS, is planned on the list from
// before it and proven on the attach that shows that list again.
static void test_a_twin_is_planned_on_the_list_from_before_the_chain() {
    Sim s;
    Twin t = twin_of({}, "Asked");
    t.rdo = 0x2004B028u;   // AVS 15 V 2 A
    t.rdo_pdo = 0xE004B12Cu;
    s.twins[4] = t;
    s.before = {0x0A01912Cu, 0x0002D12Cu, 0x0004B12Cu, 0x0006412Cu, 0xE004B12Cu};
    s.caps_after = caps_of({0x0A01912Cu, 0x0002D12Cu, 0x0004B12Cu, 0x0006412Cu, 0xE004B12Cu});
    s.swap_caps = true;
    CHECK_EQ(int(s.start({4})), int(Refusal::None));
    s.run();
    CHECK_EQ(int(s.r.slot(4).verdict), int(Verdict::Granted));
    CHECK_EQ(s.last.pos, 5u);
    CHECK_EQ(s.last.mv, 15000u);
}

// A proof of one twin after another on the same attach: each keeps its verdict until the charger changes.
static void test_a_second_proof_keeps_the_first_verdict() {
    Sim s;
    s.start({1});
    s.run();
    s.mode = Mode::Reject;
    CHECK_EQ(int(s.start({3})), int(Refusal::None));
    CHECK_EQ(int(s.r.slot(1).verdict), int(Verdict::Granted));   // while the second one runs too
    s.run();
    CHECK_EQ(int(s.r.slot(1).verdict), int(Verdict::Granted));
    CHECK_EQ(int(s.r.slot(3).verdict), int(Verdict::Refused));
    // proven again: its own old verdict goes at the start, the other stays
    s.mode = Mode::Grant;
    s.start({3});
    CHECK_EQ(int(s.r.slot(3).verdict), int(Verdict::None));
    s.run();
    CHECK_EQ(int(s.r.slot(3).verdict), int(Verdict::Granted));
    CHECK_EQ(int(s.r.slot(1).verdict), int(Verdict::Granted));
    // another attach since: nothing said about the last charger is left
    s.session += 2;
    s.start({2});
    CHECK_EQ(int(s.r.slot(1).verdict), int(Verdict::None));
    CHECK_EQ(int(s.r.slot(3).verdict), int(Verdict::None));
    s.run();
    // a charger that has to be woken has not listed: it may be another one
    s.waiting();
    CHECK_EQ(int(s.start({1})), int(Refusal::None));
    CHECK_EQ(int(s.r.slot(2).verdict), int(Verdict::None));
}

// Without a run the runner is told the attach there is now: the verdicts are about the charger on the attach the run ended on.
static void test_verdicts_go_with_the_attach() {
    const auto verdict = [](const Sim& s, int seq) { return s.r.slot(std::uint8_t(seq)).verdict; };
    {
        Sim s;
        s.start({1});
        s.run();
        s.r.attach_now(s.session, true);
        CHECK_EQ(int(verdict(s, 1)), int(Verdict::Granted));
        s.r.attach_now(s.session + 1, false);   // the charger left
        CHECK_EQ(int(verdict(s, 1)), int(Verdict::None));
    }
    {   // a woken charger whose Rd went back is detached by the K2: the verdict stays readable until a charger lists on another attach
        Sim s;
        s.waiting();
        s.start({1});
        s.run();
        s.r.rd_released();
        s.r.attach_now(s.session, true);       // the driver has not seen the detach yet
        s.r.attach_now(s.session + 1, false);
        s.r.attach_now(s.session + 2, false);   // its Rp alone
        CHECK_EQ(int(verdict(s, 1)), int(Verdict::Granted));
        s.r.attach_now(s.session + 2, true);
        CHECK_EQ(int(verdict(s, 1)), int(Verdict::None));
    }
    {   // stopped in the detach gap: the run's own attach comes after its end, what it proved before stays
        Sim s;
        s.start({1, 3});
        while (s.r.running() && s.r.current() != 3) s.step();
        CHECK_COND(s.log.back() == "detach");
        s.r.cancel();
        const std::uint32_t own = s.session + 2;
        s.r.attach_now(s.session, false);
        s.r.attach_now(own, false);
        s.r.attach_now(own, true);
        CHECK_EQ(int(verdict(s, 1)), int(Verdict::Granted));
        CHECK_EQ(int(verdict(s, 3)), int(Verdict::Cancelled));
        s.r.attach_now(own + 2, true);
        CHECK_EQ(int(verdict(s, 1)), int(Verdict::None));
        CHECK_EQ(int(verdict(s, 3)), int(Verdict::None));
    }
}

// A UGREEN 65W lists its fixed and PPS offers at the attach and adds the AVS one about 0.4 s later: the plan waits for it, on a list
// in hand, after a wake, and for every twin of the run; a charger that lists all at once costs no wait.
static void test_the_plan_waits_for_a_list_that_comes_in_two_steps() {
    Twin avs = twin_of({}, "Asked");
    avs.rdo = 0x2004B028u;   // AVS 15 V 2 A
    avs.rdo_pdo = 0xE004B12Cu;
    const pd::SourceCaps full = caps_of({0x0A01912Cu, 0x0002D12Cu, 0x0003C12Cu, 0x0004B12Cu, 0x0006412Cu, 0xC8DC323Cu, 0xE004B12Cu});
    for (const bool woken : {false, true}) {
        Sim s;
        s.twins[4] = s.twins[5] = avs;
        s.caps = s.caps_after = s.offer = full;
        s.late_from = 6;
        s.swap_caps = true;
        if (woken) s.waiting();
        CHECK_EQ(int(s.start({4, 5})), int(Refusal::None));
        s.run();
        CHECK_EQ(int(s.r.slot(4).verdict), int(Verdict::Granted));
        CHECK_EQ(int(s.r.slot(5).verdict), int(Verdict::Granted));
        CHECK_EQ(s.last.pos, 7u);
        CHECK_EQ(s.last.mv, 15000u);
    }
    {   // the list never grows back: the wait ends kListSettleMs after the attach, for each twin
        Sim s;
        s.caps_after = caps_of({0x0A01912Cu, 0x0002D12Cu, 0x0003C12Cu});
        s.swap_caps = true;
        s.start({1, 2});
        s.run();
        CHECK_EQ(int(s.r.slot(1).verdict), int(Verdict::Granted));
        CHECK_EQ(int(s.r.slot(2).verdict), int(Verdict::Granted));
    }
    {
        Sim s;
        s.caps_after = caps_of({0x0A01912Cu, 0x0002D12Cu, 0x0003C12Cu});
        s.swap_caps = true;
        s.start({1});
        while (s.r.running() && s.planned_at == 0) s.step();
        CHECK_COND(s.planned_at - s.last_attach_at >= 490 && s.planned_at - s.last_attach_at <= 520);
    }
    {   // the list the run started on, whole at once: no wait
        Sim s;
        s.start({1});
        while (s.r.running() && s.planned_at == 0) s.step();
        CHECK_COND(s.planned_at - s.last_attach_at <= 20);
    }
}

int main() {
    test_the_plan_waits_for_a_list_that_comes_in_two_steps();
    test_a_second_proof_keeps_the_first_verdict();
    test_verdicts_go_with_the_attach();
    test_a_twin_is_planned_on_the_list_from_before_the_chain();
    test_claim_comes_back_after_the_proof();
    test_epr_list_comes_back_after_the_proof();
    test_the_chain_is_off_for_a_twin_without_the_svid();
    test_the_chain_stays_for_a_twin_that_declares_the_svid();
    test_the_chain_is_back_on_after_every_exit();
    test_reannounce_mid_hold_with_the_same_position_goes_on();
    test_reannounce_mid_hold_at_five_volts_goes_on();
    test_a_renegotiation_that_never_ends_is_no_ps_rdy();
    test_hard_reset_mid_hold_stays_reset();
    test_a_renegotiation_back_out_of_band_is_out_of_band();
    test_avs_and_epr_levels();
    test_epr_list_asked_after_the_attach();
    test_may_wake_table();
    test_wake_refusals_touch_nothing();
    test_wake_then_proof();
    test_wake_skips_the_wake_when_a_list_exists();
    test_wake_no_offer_releases_and_says_so();
    test_wake_cancel_gives_rd_back();
    test_wake_busy_mid_wake_cancels();
    test_wake_then_skipped_twin_still_ends_done();
    test_refusals_touch_nothing();
    test_granted_pps();
    test_five_volts_needs_no_request();
    test_skipped_touches_nothing();
    test_skipped_no_twin_and_no_prediction();
    test_refused();
    test_no_ps_rdy();
    test_out_of_band();
    test_unsafe_overvoltage_releases_at_once();
    test_reset();
    test_no_caps();
    test_replan_on_the_fresh_list();
    test_replan_skips_when_the_list_has_nothing();
    test_request_errors_skip();
    test_several_twins_release_between();
    test_never_dark_detach_is_short();
    test_self_powered_holds_instead_of_detaching();
    test_cancel_in_hold();
    test_cancel_in_dark_reattaches();
    test_busy_mid_run_cancels();
    test_names();
    return test_report("test_twin_live");
}
