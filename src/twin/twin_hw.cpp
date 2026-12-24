// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/twin/twin_hw.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <new>

#include "k2/core/log.hpp"
#include "k2/core/loop_guard.hpp"
#include "k2/core/storage.hpp"
#include "k2/core/strpack.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/pd/emk_spoof.hpp"
#include "k2/pd/pd_link.hpp"
#include "k2/pd/pd_source.hpp"
#include "k2/pd/power_source.hpp"
#include "k2/twin/usbdata.hpp"

namespace k2::twin_hw {
namespace {

static_assert(twin::kMaxSinkPdos <= 7, "pd::Sink answers Get_Sink_Cap with at most seven objects");

// The module state in one object (one literal-pool base per function); zero-initialised and constinit, so it stays in .bss.
struct ModuleState {
    bool run_inited{};
    bool inline_inited{};
    bool inline_spoof = false;   // the run's own spoof is armed (disarmed by inline_poll once the run is over)
    bool iq_marked = false;
    std::uint32_t iq_session = 0;
    std::size_t inline_name_n = 0;
    // The words the sink engine answers Get_Sink_Cap with while a twin is impersonated: the engine keeps the pointer, not a copy.
    std::array<std::uint32_t, twin::kMaxSinkPdos> words{};
    std::array<std::uint32_t, twin::kMaxEprPdos> epr_words{};   // the twin's EPR objects, same lifetime
};
constinit ModuleState g_st;

twin::live::Runner& run_obj();

// The Rd a run presented to a silent charger goes back.
void rd_back() {
    fusb302::rd_for_run(false);
    run_obj().rd_released();
    K2LOG("[TWIN] wake: Rd released\n");
}

#ifdef __arm__
}  // namespace

bool HwEnv::load(std::uint8_t seq, twin::Twin& out) { return storage::twin_get(seq, out); }

void HwEnv::impersonate(const twin::Twin* t) {
    if (t == nullptr || t->num_pdos == 0) {   // a twin made from a sniffed Request has no sink PDOs: the K2's own go out
        fusb302::sink_cap_override(nullptr, 0);
        return;
    }
    g_st.words = t->pdos;
    g_st.epr_words = t->epr;
    fusb302::sink_cap_override(g_st.words.data(), t->num_pdos, g_st.epr_words.data(), t->num_epr);
}

void HwEnv::detach() { fusb302::unit_detach(); }
void HwEnv::attach() { fusb302::unit_attach(false); }
void HwEnv::hold() { fusb302::unit_hold(false); }
pd::Err HwEnv::request(pd::Choice c) { return fusb302::sink_request(c, true); }
pd::Err HwEnv::ask_epr_list() { return fusb302::epr_info_request(false); }
pd::Err HwEnv::ask_claim() { return fusb302::request_source_cap_ext(); }
void HwEnv::release() { fusb302::sink_release(); }
void HwEnv::vendor_chain(bool allowed) { fusb302::set_proactive_discover(allowed); }

void HwEnv::record(std::uint8_t seq, const twin::live::Slot& s) {
    K2LOG("[TWIN] live #%u %s %u mV skip=%u\n", unsigned(seq), twin::live::name(s.verdict), unsigned(s.measured_mv),
          unsigned(s.skip));
}

bool HwEnv::wake() {
    if (!fusb302::rd_for_run(true)) return false;
    woke_ = true;
    K2LOG("[TWIN] wake: Rd presented to a silent charger\n");
    return true;
}
void HwEnv::unwake() {
    if (!woke_) return;
    woke_ = false;
    rd_back();
}

void HwEnv::finished(twin::live::Reason why) {
    fusb302::set_run_owner(false);   // the sleeping-port wake may act again
    fusb302::ra_run_release();       // the Ra mode stays on; a later real detach drops it
    K2LOG("[TWIN] live end %s\n", twin::live::name(why));
    if (!woke_) return;   // no Rd of ours (never woken, or unwake() gave it back already)
    woke_ = false;
    if (keep_wake_ && (why == twin::live::Reason::Done || why == twin::live::Reason::Cancelled)) {
        held_ = true;   // the page keeps the list on screen until wake_release()
        return;
    }
    rd_back();
}

namespace {
#else
class HwEnv final : public twin::live::Env {
public:
    bool load(std::uint8_t seq, twin::Twin& out) override { return storage::twin_get(seq, out); }

    void impersonate(const twin::Twin* t) override {
        if (t == nullptr || t->num_pdos == 0) {   // a twin made from a sniffed Request has no sink PDOs: the K2's own go out
            fusb302::sink_cap_override(nullptr, 0);
            return;
        }
        g_st.words = t->pdos;
        g_st.epr_words = t->epr;
        fusb302::sink_cap_override(g_st.words.data(), t->num_pdos, g_st.epr_words.data(), t->num_epr);
    }

    void detach() override { fusb302::unit_detach(); }
    void attach() override { fusb302::unit_attach(false); }
    void hold() override { fusb302::unit_hold(false); }
    pd::Err request(pd::Choice c) override { return fusb302::sink_request(c, true); }
    pd::Err ask_epr_list() override { return fusb302::epr_info_request(false); }
    pd::Err ask_claim() override { return fusb302::request_source_cap_ext(); }
    void release() override { fusb302::sink_release(); }
    // Off while a twin that does not declare 0x2717 is proven: the sink's proactive Discover SVIDs is what opens the Xiaomi chain on a
    // source that lists it. It is a flag read once per PS_RDY, so setting it before the attach covers the whole twin.
    void vendor_chain(bool allowed) override { fusb302::set_proactive_discover(allowed); }

    void record(std::uint8_t seq, const twin::live::Slot& s) override {
        K2LOG("[TWIN] live #%u %s %u mV skip=%u\n", unsigned(seq), twin::live::name(s.verdict), unsigned(s.measured_mv),
              unsigned(s.skip));
    }

    // A silent charger is woken with the K2's own Rd (rd_for_run): the START path then takes its 5 V contract on the first caps,
    // the run owns the line like a charger-test unit. False when a sink is inline.
    bool wake() override {
        if (!fusb302::rd_for_run(true)) return false;
        woke_ = true;
        K2LOG("[TWIN] wake: Rd presented to a silent charger\n");
        return true;
    }
    void unwake() override {
        if (!woke_) return;
        woke_ = false;
        rd_back();
    }

    void finished(twin::live::Reason why) override {
        fusb302::set_run_owner(false);   // the sleeping-port wake may act again
        fusb302::ra_run_release();       // the Ra mode stays on; a later real detach drops it
        K2LOG("[TWIN] live end %s\n", twin::live::name(why));
        if (!woke_) return;   // no Rd of ours (never woken, or unwake() gave it back already)
        woke_ = false;
        if (keep_wake_ && (why == twin::live::Reason::Done || why == twin::live::Reason::Cancelled)) {
            held_ = true;   // the page keeps the list on screen until wake_release()
            return;
        }
        rd_back();
    }

    void keep_wake(bool keep) { keep_wake_ = keep; }
    bool held() const { return held_; }
    void drop_held() { held_ = false; }

private:
    bool woke_ = false;        // this run presented the Rd and has not given it back
    bool keep_wake_ = false;   // the starter (the page) takes the Rd over when the run ends
    bool held_ = false;        // the run ended and left the Rd to the page
};
#endif

HwEnv g_env;
alignas(twin::live::Runner) std::uint8_t g_run_raw[sizeof(twin::live::Runner)];

twin::live::Runner& run_obj() {
    if (!g_st.run_inited) {
        new (g_run_raw) twin::live::Runner();
        g_st.run_inited = true;
    }
    return *std::launder(reinterpret_cast<twin::live::Runner*>(g_run_raw));
}

twin::live::Input make_input(const LiveCtx& c) {
    twin::live::Input in;
    in.now = c.now;
    in.vbus_mv = c.vbus_fast_mv;
    in.caps = &fusb302::caps();   // the real list, never the debug fake one
    in.before_chain = fusb302::xiaomi_trace().replaced();
    in.epr = &fusb302::epr_info_list();   // the EPR list read beside it (invalid until asked: the run asks after each attach)
    in.caps_seq = fusb302::caps_count();
    in.session = fusb302::session();
    in.sink = fusb302::sink_status();
    in.facts = facts_now();
    in.cap_mv = c.cap_mv;
    in.self_powered = fusb302::self_powered() || power_source::bus_powered();   // as the charger test judges it
    in.chain_busy = fusb302::xiaomi_chain_active();
    in.busy = c.busy || loopguard::locked();   // the HID-cable loop 5 V lock: refused to start (Busy), a run is cancelled to 5 V
    in.inline_link = c.inline_link;
    in.wakeable = !pd::is_fake() && twin::live::may_wake(fusb302::wait_kind(), c.vbus_fast_mv, c.inline_link);
    return in;
}

// A name for the library: empty = auto. Too long or with bytes the library rejects = left for it to refuse (Err::Invalid).
void put_name(twin::Twin& t, std::string_view name) {
    if (name.empty()) return;
    t.name = {};
    std::memcpy(t.name.data(), name.data(), std::min<std::size_t>(name.size(), twin::kNameMax));
}

// In place: a by-value Learned (a whole Twin) in and out cost the learners two more Twins of frame on the main loop's deepest path.
void save_learned(Learned& out, std::string_view name, bool save) {
    put_name(out.twin, name);
    if (!save) {
        out.how = Learn::Ok;
        return;
    }
    out.store = storage::twin_save(out.twin);
    out.how = out.store.err == twin::Err::Ok ? Learn::Ok : Learn::Store;
}

}  // namespace

twin::Facts facts_now() {
    twin::Facts f;
    const pd::ExtInfo& ex = fusb302::ext();
    if (ex.caps_ext.valid) f.claim_w = ex.caps_ext.pdp_w;
    const pd::CableLimits& cab = fusb302::physical_cable();
    if (cab.observed) {   // an unread cable is "unknown", not the 3 A / 20 V default
        f.cable_ma = cab.max_ma;
        f.cable_mv = cab.max_mv;
    }
    return f;
}

bool source_is_device() {
    const pd::SourceCaps& caps = pd::active_caps();
    return pd::source_is_device(fusb302::inline_mode(), caps.valid, caps.num_pdos ? caps.pdos[0].raw : 0u);
}

bool predict(const twin::Twin& t, twin::Outcome& out) {
    if (!pd::active_caps().valid || source_is_device()) return false;   // the debug fake list too: `twin predict` is a calculation
    out = twin::predict(t, offered(t), facts_now(), &fusb302::epr_info_list());   // the EPR list read beside an SPR one (invalid: none)
    return true;
}

pd::SourceCaps offered(const twin::Twin& t) {
    std::span<const std::uint32_t> before;
    if (!pd::is_fake()) before = fusb302::xiaomi_trace().replaced();
    return twin::live::offered_caps(t, pd::active_caps(), before);
}

std::uint32_t predict_stamp() {
    const pd::SourceCaps& caps = pd::active_caps();
    std::uint32_t h = caps.valid ? 2166136261u : 0u;
    const auto mix = [&h](std::uint32_t v) { h = (h ^ v) * 16777619u; };
    if (caps.valid) {
        mix(caps.num_pdos);
        for (std::size_t i = 0; i < caps.num_pdos && i < caps.pdos.size(); ++i) mix(caps.pdos[i].raw);
        const twin::Facts f = facts_now();
        mix(f.claim_w);
        mix(f.cable_ma);
        mix(f.cable_mv);
        const pd::SourceCaps& e = fusb302::epr_info_list();   // a list heard later moves EPR levels in or out of the predictions
        if (e.valid && e.epr) {
            mix(e.num_pdos);
            for (std::size_t i = 7; i < e.num_pdos && i < e.pdos.size(); ++i) mix(e.pdos[i].raw);
        }
    }
    return h;
}

void log_predict(std::uint8_t seq, const twin::Outcome& o) {
    K2LOG("[TWIN] predict #%u kind=%u %u mV %u mA want=%u mW lim=%u obs=%u\n", unsigned(seq), unsigned(o.kind), unsigned(o.mv),
          unsigned(o.ma), unsigned(o.want_mw), unsigned(o.limiter), unsigned(o.observed));
}

bool can_wake(const LiveCtx& ctx) {
    return !fusb302::caps().valid && make_input(ctx).wakeable;
}

void wake_release() {
    if (!g_env.held()) return;
    g_env.drop_held();
    rd_back();
}

twin::live::Refusal live_start(std::span<const std::uint8_t> seqs, bool confirmed, const LiveCtx& ctx, bool keep_wake) {
    if (pd::is_fake()) return twin::live::Refusal::NoSource;   // a fake list has no charger behind it
    fusb302::set_run_owner(true);
    fusb302::ra_run_own();   // with the Ra mode on, the spoofed cable survives the run's Hard Reset and re-attach (no-op otherwise)
    g_env.keep_wake(keep_wake);
    const twin::live::Refusal r = run_obj().start(g_env, seqs, make_input(ctx), confirmed);
    K2LOG("[TWIN] live start n=%u -> %s\n", unsigned(seqs.size()), twin::live::name(r));
    if (r != twin::live::Refusal::None) { fusb302::set_run_owner(false); fusb302::ra_run_release(); }   // a started run that already ended cleared it itself
    else fusb302::reread_take_over();   // the run owns the link: a pd-reread attach is the run's, its release timer must not fire
    return r;
}

void live_poll(const LiveCtx& ctx) {
    if (!g_st.run_inited || !run_obj().running()) return;
    run_obj().poll(make_input(ctx));
}

void live_cancel() {
    if (g_st.run_inited && run_obj().running()) run_obj().cancel();
}

void live_idle() {
    if (g_st.run_inited) run_obj().attach_now(fusb302::session(), fusb302::caps().valid && fusb302::caps_this_attach());
}

bool live_running() { return g_st.run_inited && run_obj().running(); }

void live_forget(std::uint8_t seq) { run_obj().forget(seq); }

const twin::live::Runner& live() { return run_obj(); }

// The three learners hold a whole Twin (and by-value copies of it); out of line so they never inline into Ui::tick's frame (FRAME_MAX).
[[gnu::noinline]] Learned learn_from_identify(std::string_view name, bool save) {
    Learned out;
    const pd::IdStatus& st = fusb302::identify_status();
    if (st.state != pd::IdState::Done || !fusb302::identify_current()) return out;   // how = NotReady
    const pd::VdmInfo& vdm = fusb302::sink_vdm();
    const pd::SourceCaps& caps = fusb302::caps();
    const std::uint8_t rev = caps.valid ? caps.spec_rev : 2;   // the revision Identify itself spoke (fusb302.cpp identify start)
    if (!twin::from_identify(fusb302::identify_identity(), st, rev, std::span<const std::uint16_t>(vdm.svids.data(), vdm.num_svids),
                             out.twin))
        return out;   // finished without a single sink PDO: nothing to predict from
    save_learned(out, name, save);
    K2LOG("[TWIN] learn identify -> %u vid=%04x pdos=%u modes=%u\n", unsigned(out.how), unsigned(out.twin.vid),
          unsigned(out.twin.num_pdos), unsigned(out.twin.decl.n_modes));
    return out;
}

[[gnu::noinline]] Learned learn_from_sniff(std::string_view name, bool save) {
    Learned out;
    if (!(fusb302::inline_mode() || fusb302::far_sink_seen())) {
        out.how = Learn::NotInline;
        return out;
    }
    out.how = Learn::NoContract;
    const pd::VdmInfo& vdm = fusb302::sink_vdm();
    if (!twin::from_sniffed(fusb302::contract(), fusb302::caps(), vdm, fusb302::sink_caps(), out.twin)) return out;
    // What the wire configured (Enter_USB, Thunderbolt / DisplayPort Enter_Mode): kept only when something was negotiated.
    twin::make_observed(fusb302::usb_link(-1, -1), fusb302::usb_raw(), out.twin.vid, out.twin.obs);
    save_learned(out, name, save);
    K2LOG("[TWIN] learn sniff -> %u vid=%04x pdos=%u obs=%u\n", unsigned(out.how), unsigned(out.twin.vid), unsigned(out.twin.num_pdos),
          unsigned(out.twin.obs.valid));
    return out;
}

namespace {
alignas(InlineLearn) std::uint8_t g_inline_raw[sizeof(InlineLearn)];
std::array<char, twin::kNameMax + 1> g_inline_name{};

InlineLearn& inline_obj() {
    if (!g_st.inline_inited) {
        new (g_inline_raw) InlineLearn();
        g_st.inline_inited = true;
    }
    return *std::launder(reinterpret_cast<InlineLearn*>(g_inline_raw));
}

pd::IqRefusal inline_start_with(std::string_view name, bool save, bool confirmed, const LiveCtx& ctx, const emrec::Record* rec,
                                const emk_quirk::Quirks* quirks) {
    pd::IqFacts f;
    f.confirmed = confirmed;
    f.busy = ctx.busy || ctx.owners_busy || live_running() || loopguard::locked();
    f.self_powered = power_source::bus_powered();   // the driver adds its own pinned-Rd self power
    f.spoof = rec != nullptr;
    if (rec != nullptr && (!emk_spoof::usable(*rec, *quirks) || emk_spoof::active())) {   // a spoof somebody else armed stays theirs
        K2LOG("[TWIN] learn inline start refused: spoof %s\n", emk_spoof::active() ? "busy" : K2_P("not usable"));
        return pd::IqRefusal::BadSpoof;
    }
    const pd::IqRefusal r = fusb302::interrogate_start(f);
    K2LOG("[TWIN] learn inline start save=%u spoof=%u -> %s\n", unsigned(save), unsigned(f.spoof), pd::iq_refusal_name(r));
    if (r != pd::IqRefusal::None) return r;
    mark_interrogated();
    InlineLearn& inl = inline_obj();
    inl = InlineLearn{};
    inl.pending = true;
    inl.save = save;
    g_st.inline_name_n = std::min<std::size_t>(name.size(), twin::kNameMax);
    std::memcpy(g_inline_name.data(), name.data(), g_st.inline_name_n);
    // Armed after the start succeeded (the driver refuses a start while any spoof is armed). The record was checked above.
    if (rec != nullptr) g_st.inline_spoof = emk_spoof::arm_run(*rec, *quirks) == emk_spoof::Err::Ok;
    return r;
}
}  // namespace

pd::IqRefusal inline_start(std::string_view name, bool save, bool confirmed, const LiveCtx& ctx) {
    return inline_start_with(name, save, confirmed, ctx, nullptr, nullptr);
}

pd::IqRefusal inline_start_cable(std::string_view name, bool save, bool confirmed, const LiveCtx& ctx, bool saved, std::uint16_t id) {
    emlib::Entry ent;
    emk_quirk::Quirks quirks;
    emrec::Record rec;
    if (saved) {
        if (!storage::lib_get(id, ent, quirks)) return pd::IqRefusal::BadSpoof;
        rec = ent.rec;
    } else {
        if (!emrec::builtin_id_known(id)) return pd::IqRefusal::BadSpoof;   // builtin_cable() maps the retired ids
        rec = emrec::builtin_cable(id);
        emk_quirk::builtin_quirks(id, quirks);
    }
    return inline_start_with(name, save, confirmed, ctx, &rec, &quirks);
}

[[gnu::noinline]] void inline_poll() {
    if (g_st.inline_spoof && !fusb302::interrogate_running()) {   // the run is over (done, cancelled, aborted or detached)
        emk_spoof::disarm();
        g_st.inline_spoof = false;
    }
    if (!g_st.inline_inited) return;
    InlineLearn& inl = inline_obj();
    if (!inl.pending || fusb302::interrogate_running()) return;
    inl.pending = false;
    inl.done = true;
    inl.result = learn_from_interrogated(std::string_view(g_inline_name.data(), g_st.inline_name_n), inl.save);
}

namespace {
}  // namespace

void mark_interrogated() {
    g_st.iq_session = fusb302::session();
    g_st.iq_marked = true;
}

[[gnu::noinline]] Learned learn_from_interrogated(std::string_view name, bool save) {
    Learned out;
    out.how = Learn::NoContract;
    if (twin::from_interrogated(fusb302::interrogate_status(), out.twin)) save_learned(out, name, save);
    K2LOG("[TWIN] learn inline -> %u vid=%04x pdos=%u req=%u rev=%08x ext=%u\n", unsigned(out.how), unsigned(out.twin.vid),
          unsigned(out.twin.num_pdos), unsigned(out.twin.has_request()), unsigned(out.twin.revision), unsigned(out.twin.sink_ext_len));
    return out;
}

[[gnu::noinline]] SaveOut save_held(const LiveCtx& ctx, bool confirmed) {
    SaveOut o;
    const pd::IqStatus& iq = fusb302::interrogate_status();
    const bool iq_current = g_st.iq_marked && g_st.iq_session == fusb302::session() && !fusb302::interrogate_running() &&
                            iq.phase != pd::IqPhase::Idle && iq.ok_mask != 0;
    const pd::Contract& c = fusb302::contract();
    const pd::SinkCapsSeen& sc = fusb302::sink_caps();
    const bool sniffed = c.valid && c.ready && sc.valid && sc.n > 0 && fusb302::sink_vdm().identity.valid;
    const bool id_done = fusb302::identify_current() && fusb302::identify_status().state == pd::IdState::Done;
    Learned l;
    switch (twin::save_from(id_done, iq_current, sniffed, ctx.inline_link || fusb302::inline_mode())) {
    case twin::SaveFrom::Identify: l = learn_from_identify(std::string_view{}); break;
    case twin::SaveFrom::Interrogated: l = learn_from_interrogated(std::string_view{}); break;
    case twin::SaveFrom::Sniffed: l = learn_from_sniff(std::string_view{}); break;
    case twin::SaveFrom::Ask:
        o.refusal = inline_start(std::string_view{}, true, confirmed, ctx);
        o.what = o.refusal == pd::IqRefusal::None          ? SaveOut::What::Asking
               : o.refusal == pd::IqRefusal::NeedConfirm ? SaveOut::What::NeedConfirm
                                                          : SaveOut::What::Refused;
        return o;
    case twin::SaveFrom::Nothing: return o;
    }
    o.what = SaveOut::What::Saved;
    o.how = l.how;
    o.store = l.store;
    o.drp_alone = learned_drp_alone(l);
    return o;
}

bool learned_drp_alone(const Learned& l) {
    return l.how == Learn::Ok && l.twin.method == twin::Method::Alone && fusb302::identify_status().dual_role != 0;
}

void inline_cancel() {
    const bool pending = g_st.inline_inited && inline_obj().pending;
    if (!pending && !fusb302::interrogate_running()) return;
    if (g_st.inline_inited) inline_obj().pending = false;   // a stopped run teaches nothing
    fusb302::interrogate_abort();
}

bool inline_running() { return (g_st.inline_inited && inline_obj().pending) || fusb302::interrogate_running(); }

const InlineLearn& inline_learn() { return inline_obj(); }

const pd::IqStatus& inline_status() { return fusb302::interrogate_status(); }

}  // namespace k2::twin_hw
