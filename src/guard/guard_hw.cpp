// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The power guard on the K2: see k2/guard/guard_hw.hpp.
#include "k2/guard/guard_hw.hpp"

#include <cstdlib>
#include <new>

#include "k2/core/log.hpp"
#include "k2/core/port_cable.hpp"
#include "k2/core/remote.hpp"
#include "k2/drivers/dpdm.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/drivers/power_monitor.hpp"
#include "k2/drivers/usb.hpp"
#include "k2/fastcharge/fastcharge.hpp"
#include "k2/fastcharge/fctrig.hpp"
#include "k2/pd/link.hpp"
#include "k2/pd/pd_source.hpp"
#include "k2/ui/ui.hpp"

namespace k2::guard::hw {

namespace {
// What a warm reset cuts short (Service::marks), kept over the reset: magic | marks.
__attribute__((section(".noinit"))) std::uint32_t g_mark;
constexpr std::uint32_t kMagic = 0x4B324700;

alignas(Service) std::uint8_t g_raw[sizeof(Service)];
struct State {
    bool inited;
    CutState cut;
    SupplyState supply;
    Mode mode;
    bool limit;
    std::uint32_t fast_at;
};
constinit State g_st{};

// Behind a sink: what an inline reset would reach (inline_own). A K2 that rebooted under a running charge holds no
// contract, but its CC line still reads Rp.
Own inline_link(std::int32_t mv) {
    const bool session = fastcharge::vooc_live().seen || (mv > 5500 && fastcharge::raised_by_dpdm(fastcharge::lines()));
    return inline_own(fusb302::contract().valid, session, fusb302::active_cc() != 0);
}

Own owner(const pd::SinkStatus& sk, Ui& ui, std::int32_t mv) {
    if (fctrig::status().state != fc::State::Idle) return Own::Fc;
    if (ui.link().inline_mode() || fusb302::trigger_refusal() != pd::TriggerRefusal::None) return inline_link(mv);
    if (fusb302::cmd_detached()) return Own::None;
    return sk.state == pd::SinkState::Ready || sk.held || fusb302::own_rd() ? Own::Pd : Own::None;
}

// The guard cut the output by itself: said on whatever page is up.
void tell(const Service& s, Ui& ui, std::uint32_t now) {
    const Rule rule = ended_rule(s);
    StrBuf<32> t;
    if (rule == Rule::None) return;
    t.put(rule == Rule::Fuse ? K2_R("Fuse tripped") : rule == Rule::Limit ? K2_R("Charge limit") : K2_R("Supply stopped"));
    const Say say = say_of(s.cut().state(), s.cut().resets(), s.facts().ma);
    switch (say) {
    case Say::Off: t.put(K2_R(". Output off")); break;
    case Say::Stopped: t.put(K2_R(". Current stopped")); break;
    case Say::At5V: t.put(K2_R(". Still 5V")); break;
    case Say::Unplug: t.put(K2_R(". Unplug it")); break;
    case Say::Nothing: if (rule == Rule::Limit) t.put(K2_R(" reached")); break;
    }
    ui.note_guard(say == Say::At5V || say == Say::Unplug ? FooterTone::Error : FooterTone::Caution, t.view(), now);
}

void log_changes(const Service& s, Ui& ui, std::uint32_t now) {
    const Cut& c = s.cut();
    const Supply& p = s.supply();
    if (c.state() != g_st.cut) {
        if (g_st.cut == CutState::Idle || !c.busy()) {
            const Fuse& u = s.supply_latched() ? s.supply_fuse() : s.fuse();
            K2LOG("[GUARD] cut=%u resets=%u ms=%u fuse=%u mv=%d ma=%d over_ms=%u gap_ms=%u\n", unsigned(c.state()), unsigned(c.resets()),
                  unsigned(c.took_ms()), unsigned(u.why()), int(u.trip_mv()), int(u.trip_ma()), unsigned(u.over_ms()), unsigned(u.gap_ms()));
        }
        g_st.cut = c.state();
        if (c.state() >= CutState::Off) tell(s, ui, now);
    }
    if (p.state() != g_st.supply || p.mode() != g_st.mode) {
        g_st.supply = p.state();
        g_st.mode = p.mode();
        K2LOG("[SUPPLY] state=%u mode=%u end=%u set=%u/%u pos=%u req=%u\n", unsigned(p.state()), unsigned(p.mode()), unsigned(p.why()),
              unsigned(p.set_mv()), unsigned(p.set_ma()), unsigned(p.level().pos), unsigned(p.req_mv()));
    }
    const Limiter& l = s.limiter();
    if (l.on() != g_st.limit) {
        g_st.limit = l.on();
        K2LOG("[LIMIT] on=%u why=%u uwh=%u uah=%u s=%u\n", unsigned(l.on()), unsigned(l.why()), unsigned(l.uwh()), unsigned(l.uah()),
              unsigned(l.secs()));
    }
}
}  // namespace

Service& service() {
    if (!g_st.inited) {
        new (g_raw) Service();
        g_st.inited = true;
    }
    return *std::launder(reinterpret_cast<Service*>(g_raw));
}

void init(bool warm_reset) {
    const std::uint32_t m = g_mark;
    g_mark = kMagic;
    if (!warm_reset || (m & 0xFFFFFF00u) != kMagic || !(m & 0xFFu)) return;
    K2LOG("[GUARD] a reset ended marks=%u\n", unsigned(m & 0xFFu));
    service().rebooted(std::uint8_t(m));
}

void fast(std::uint32_t now) {
    if (!g_st.inited || now - g_st.fast_at < kFastMs || !service().wants_fast()) return;
    g_st.fast_at = now;
    const auto m = power::sample_now();
    if (m && service().fast(now, m->vbus_mv, std::abs(m->current_ma)) && service().facts().own == Own::Pd) fusb302::sink_release();
}

void poll(std::uint32_t now, Remote& remote, Ui& ui) {
    Service& s = service();
    g_st.fast_at = now;
    const pd::SinkStatus& sk = fusb302::sink_status();
    Facts f;
    f.now = now;
    if (const auto m = power::read_raw()) { f.meter = true; f.mv = m->vbus_mv; f.ma = std::abs(m->current_ma); }
    f.busy = ui.run_busy() || ui.twin_live_busy() || fctrig::scan_running() || fctrig::svooc_running() || fusb302::listen_active();
    f.host = usb::configured();
    f.own = owner(sk, ui, f.mv);
    f.detached = fusb302::cmd_detached();
    f.ready = sk.state == pd::SinkState::Ready;
    f.negotiating = !f.ready && sk.state != pd::SinkState::Idle && sk.state != pd::SinkState::Failed;
    f.epr = sk.epr_mode;
    f.pos = sk.pos;
    f.c_mv = f.ready ? sk.mv : 0;
    f.c_ma = sk.ma;
    f.r_mv = fusb302::xiaomi_trace().req_mv;   // every Request that went out, whatever the source
    f.resets = std::uint16_t(sk.hard_resets + sk.source_hard_resets);
    f.cap_mv = std::uint32_t(power::max_request_mv());
    f.caps = &fusb302::caps();
    f.info = &fusb302::epr_info_list();

    const Act a = s.poll(f);
    switch (a.k) {
    case Act::K::None: break;
    case Act::K::Release: ui.trigger_release(now); break;
    case Act::K::Detach: remote.pd_detach(); break;
    case Act::K::FcStop: ui.stop_fc(now); break;
    case Act::K::Clamp: dpdm::start_reset(); break;
    case Act::K::HardReset: fusb302::sink_hard_reset(true); break;
    case Act::K::Attach: {
        const auto r = remote.pd_attach(a.mv, a.ma, true, {port_cable::kKeep}, true);
        if (r.status != remote::Status::Ok) s.refused(r.status == remote::Status::Busy);
        break;
    }
    case Act::K::Request: {
        const pd::Err e = pd::is_fake() ? pd::Err::NoCaps : fusb302::sink_request({a.pos, a.mv, a.ma}, true);
        if (e != pd::Err::Ok) s.refused(e == pd::Err::Busy);
        break;
    }
    }
    link::set_own_output(s.own_output());
    log_changes(s, ui, now);
    g_mark = kMagic | s.marks();
}

}  // namespace k2::guard::hw
