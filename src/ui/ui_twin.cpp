// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/ui/ui_twin.hpp"

#include <algorithm>

#include "k2/core/storage.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/pd/pd_link.hpp"
#include "k2/pd/pd_source.hpp"
#include "k2/twin/learn.hpp"
#include "k2/twin/present.hpp"
#include "k2/twin/twin_hw.hpp"
#include "k2/ui/home_model.hpp"
#include "k2/ui/text.hpp"
#include "k2/ui/ui.hpp"
#include "k2/ui/ui_elem.hpp"
#include "k2/ui/ui_pages.hpp"
#include "k2/ui/ui_style.hpp"

namespace k2 {

namespace {

namespace live = twin::live;
namespace present = twin::present;

constexpr const char *kLearnText = K2_P("Learn from device");
constexpr const char *kActionText[] = {K2_P("Prove live"), K2_P("Re-learn"), K2_P("Delete twin")};

enum Foot : uint8_t {
    kFootProveArm, kFootStopped, kFootBusy, kFootInline, kFootNoMon, kFootNoSrc, kFootNoTwin,
    kFootLearned, kFootUpdated, kFootKnown, kFootPlugAlone, kFootNothing, kFootFull, kFootNotStored,
    kFootReading, kFootNoAnswer, kFootDelArm, kFootDeleted, kFootOtherTwin,
    kFootBasisCaps, kFootBasisReq, kFootNoPred, kFootNotDel, kFootRunning,
    kFootWakeArm, kFootWaking, kFootSilent, kFootNoOffer, kFootWakeStop,
    kFootIqArm, kFootIqReset, kFootIqAsk, kFootIqStop, kFootIqDiffers,
    kFootIqSelf, kFootIqOwn, kFootNoPower, kFootIqResets,
};

constexpr const char *kFooters[] = {
    K2_P("Asks charger. Confirm"), K2_P("Stopped. 5 V back"), K2_P("Tool or test running"),
    K2_P("Device inline: unplug it"), K2_P("Power monitor not ready"), K2_P("No charger to run against"),
    K2_P("No twin yet. Learn one"), K2_P("Twin learned"), K2_P("Twin updated"), K2_P("Already known"),
    K2_P("Plug a device in alone"), K2_P("Nothing to learn from"), K2_P("Library full"), K2_P("Twin not stored"),
    K2_P("Reading the device"), K2_P("Device did not answer"), K2_P("Deletes this twin"), K2_P("Twin deleted"),
    K2_P("Saved as another twin"), K2_P("Basis: its sink caps"), K2_P("Basis: sniffed Request"),
    K2_P("No charger: no predict"), K2_P("Twin not deleted"), K2_P("Live proof running"),
    K2_P("Wakes charger. Confirm"), K2_P("Waking charger"), K2_P("Charger has not offered"),
    K2_P("Charger did not offer"), K2_P("Stopped. Charger released"), K2_P("Resets the link. Confirm"),
    K2_P("Resetting the link"), K2_P("Asking the device"), K2_P("Stopped. Link reset"),
    K2_P("Learned. Contract changed"), K2_P("K2 runs on this VBUS"), K2_P("K2 holds the contract"),
    K2_P("No power: add a charger"), K2_P("Charger resets on ask"),
};
constexpr const char *kLimit[] = {K2_P("full"), K2_P("device max"), K2_P("charger"), K2_P("cable")};

static_assert(all_fit_p(kFooters, kSmallAdvPx, kFooterCells * static_cast<int>(kSmallAdvPx)), "twin footer overflow");
static_assert(all_fit_p(kActionText, kSmallAdvPx, 208 - ListView::kBarW - kit::kTextX), "twin action overflow");
static_assert(fits_px_p(kSmallAdvPx, kLearnText, 208 - ListView::kBarW - kit::kTextX), "twin learn overflow");

constexpr uint32_t kLearnWaitMs = 15000;
constexpr int16_t kDetPitch = 18;
constexpr int16_t kBoxY = 114;   // 18 px header + 5 * 18 px kv rows + 6 px gap; fits 208 landscape & 240 portrait

kit::Verdict cell_of(live::Verdict v) {
    switch (v) {
    case live::Verdict::Granted: return kit::Verdict::Pass;
    case live::Verdict::Cancelled: return kit::Verdict::Stopped;
    case live::Verdict::Skipped:
    case live::Verdict::None: return kit::Verdict::None;
    default: return kit::Verdict::Fail;
    }
}

void put_level(StrBufBase &b, uint32_t milli, char unit) {
    char t[12];
    const int n = home::fmt_level(t, milli);
    b.put(std::string_view(t, static_cast<std::size_t>(n))).put_char(unit);
}
void put_w(StrBufBase &b, uint32_t mw) { b.put_u32((mw + 500) / 1000).put_char('W'); }

void put_top_offer(StrBufBase &b, const pd::SourceCaps &caps) {
    const pd::Pdo *best = nullptr;
    for (std::size_t i = 0; caps.valid && i < caps.num_pdos && i < caps.pdos.size(); i++) {
        const pd::Pdo &p = caps.pdos[i];
        if (p.type != pd::PdoType::Fixed) continue;
        if (!best || p.max_mw > best->max_mw || (p.max_mw == best->max_mw && p.max_mv > best->max_mv)) best = &p;
    }
    if (!best) return;
    b.put(best->max_mv > 20000 ? "EPR " : "PD ");
    put_level(b, best->max_mv, 'V');
    put_level(b, best->max_ma, 'A');
}

uint16_t grade_ink(const twin::Outcome &o, uint32_t want) {
    const twin::Grade g = twin::grade(o, want);
    return g == twin::Grade::Full ? kOk : g == twin::Grade::Partial ? kCaution : kError;
}

}  // namespace

bool TwinPage::running() const { return twin_hw::live_running(); }

const TwinPage::Entry *TwinPage::entry_by_seq(uint8_t seq) const {
    for (int i = 0; i < n_; i++)
        if (list_[static_cast<std::size_t>(i)].seq == seq) return &list_[static_cast<std::size_t>(i)];
    return nullptr;
}

void TwinPage::draw_static() {
    title_ = detail_ ? rail::kTwin : rail::kTwins;
    has_icon_ = !detail_;
    title_bar();
    if (detail_) {
        pg::clear_body(ctx_.content, kit::kBelowBar);
        det_sig_ = 0;
        cell_.invalidate();
        vbus_sig_ = 0;
    } else {
        kit::RowList::clear_body_around(ctx_.content);
        ctx_.rows.init(ctx_.content, kit::kBodyY, &TwinPage::row_fn, this);
        ctx_.rows.set_count(rows());
        ctx_.rows.select(sel_);
    }
    invalidate();
}

void TwinPage::invalidate() {
    foot_.invalidate();
    ctx_.rows.invalidate();
    det_sig_ = 0;
    cell_.invalidate();
}

void TwinPage::repaint() {
    draw_static();
    update(ctx_.now);
}

void TwinPage::enter() {
    loaded_ = false;
    sel_ = 0;
    arm_ = Arm::None;
    clear_note();
    hide_proof_ = false;
    started_ = false;
    iq_wait_ = false;
    detail_ = false;
    wake_ok_ = false;
    title_ = rail::kTwins;
    has_icon_ = true;
    reload();
    invalidate();
    ctx_.rows.init(ctx_.content, kit::kBodyY, &TwinPage::row_fn, this);
    ctx_.rows.set_count(rows());
    ctx_.rows.select(sel_);
    compose_footer();
}

void TwinPage::leave() {
    if (started_ && running()) ctx_.ui->cancel_twin();
    twin_hw::wake_release();
    if (learn_wait_) fusb302::identify_abort();
    learn_wait_ = false;
    if (iq_wait_) twin_hw::inline_cancel();
    iq_wait_ = false;
    started_ = false;
    detail_ = false;
    title_ = rail::kTwins;
    has_icon_ = true;
}

[[gnu::noinline]] void TwinPage::reload() {
    std::array<uint8_t, twin::kCapacity> seqs{};
    const unsigned found = storage::twin_list(seqs);
    n_ = 0;
    full_ = 0;
    have_caps_ = false;
    twin::Twin t, det_copy;
    bool have_det = false;
    for (unsigned i = 0; i < found && i < seqs.size(); i++) {
        if (!storage::twin_get(seqs[i], t)) continue;
        Entry &e = list_[static_cast<std::size_t>(n_++)];
        e.seq = seqs[i];
        e.name = t.name;
        e.out = {};
        e.have = twin_hw::predict(t, e.out);
        if (e.have) {
            have_caps_ = true;
            if (present::is_full(e.out)) full_++;
        }
        if (detail_ && e.seq == det_seq_) { det_copy = t; have_det = true; }
    }
    offer_.clear();
    put_top_offer(offer_, pd::active_caps());
    gen_ = storage::generation();
    stamp_ = twin_hw::predict_stamp();
    loaded_ = true;
    sel_ = std::clamp(sel_, 0, n_);
    if (have_det) {
        det_pdos_ = det_copy.num_pdos;
        det_want_mw_ = twin::want_mw(det_copy);
        build_caps_summary(det_copy);
    }
    det_sig_ = 0;
}

void TwinPage::clear_note() { note_.clear(); note_until_ = 0; }

bool TwinPage::check_confirm(Arm a) {
    const bool ok = arm_ == a && static_cast<int32_t>(ctx_.now - armed_until_) < 0;
    arm_ = Arm::None;
    return ok;
}

void TwinPage::arm_confirm(Arm a) {
    arm_ = a;
    armed_until_ = ctx_.now + Ui::kConfirmWindowMs;
    clear_note();
}

void TwinPage::say(std::string_view text, uint16_t color) {
    note_.clear();
    note_.put(text);
    note_color_ = color;
    note_until_ = ctx_.now + 2500;
}

void TwinPage::entry_note(const Entry &e, bool running_this, StrBuf<40> &out) const {
    out.clear();
    if (running_this) {
        out.put(twin_hw::live().waking() ? K2_P("waking charger") : K2_P("live proof running"));
        return;
    }
    if (!e.have) {
        out.put(wake_ok_ ? K2_P("charger has not offered") : K2_P("no charger to predict"));
        return;
    }
    const live::Slot &slot = twin_hw::live().slot(e.seq);
    const twin::Outcome &o = e.out;
    if (!hide_proof_ && cell_of(slot.verdict) != kit::Verdict::None) {
        char buf[28];
        present::proof(slot.verdict, slot.measured_mv, o, buf);
        out.put(buf);
        return;
    }
    char buf[24];
    present::summary(o, buf);
    out.put(buf);
    if (o.kind != twin::Kind::None) out.put(", ").put(kLimit[static_cast<unsigned>(o.limiter)]);
}

void TwinPage::build_row(int index, bool focused, kit::RowSpec &out) {
    out = kit::RowSpec{};
    if (detail_) {
        out.text = kActionText[std::clamp(index, 0, kActions - 1)];
        const Entry *e = det_entry();
        if (index == 0) {
            if (e && !hide_proof_) {
                const kit::Verdict cell = cell_of(twin_hw::live().slot(e->seq).verdict);
                if (cell != kit::Verdict::None) { out.marker = kit::Marker::Verdict; out.state = static_cast<uint8_t>(cell); }
            }
            const bool provable = e && e->have && e->out.kind != twin::Kind::None && e->out.kind != twin::Kind::FiveV;
            const bool wakes = e && !e->have && wake_ok_ && !running();
            if (!provable && !wakes) out.text_color = kDim;
            if (focused) {
                row_note_.clear();
                if (e && provable && out.marker != kit::Marker::Verdict) {
                    row_note_.put(e->out.kind == twin::Kind::Pps ? K2_P("asks PPS ") : K2_P("asks "));
                    put_level(row_note_, e->out.mv, 'V');
                    put_level(row_note_, e->out.ma, 'A');
                } else if (e) {
                    entry_note(*e, running(), row_note_);
                }
                out.note = row_note_.view();
            }
        } else if (focused) {
            out.note = index == 1 ? K2_P("reads device on K2") : K2_P("removes from K2");
        }
        return;
    }
    if (index == n_) {
        out.marker = kit::Marker::Icon;
        out.icon = Icon::Chip;
        out.text = kLearnText;
        if (focused) out.note = K2_P("reads device on K2");
        return;
    }
    const Entry &e = list_[static_cast<std::size_t>(index)];
    out.text = std::string_view(e.name.data());
    out.data = true;
    const bool this_running = running() && twin_hw::live().current() == e.seq;
    const kit::Verdict cell = this_running ? kit::Verdict::Running
                              : hide_proof_ ? kit::Verdict::None
                                            : cell_of(twin_hw::live().slot(e.seq).verdict);
    if (this_running || cell != kit::Verdict::None) {
        out.marker = kit::Marker::Verdict;
        out.state = static_cast<uint8_t>(cell);
    } else if (e.have && e.out.kind == twin::Kind::None) {
        out.marker = kit::Marker::Verdict;
        out.state = static_cast<uint8_t>(kit::Verdict::None);
    } else if (e.have) {
        out.marker = kit::Marker::Level;
        const bool full = present::is_full(e.out);
        out.state = e.out.kind == twin::Kind::FiveV ? 0 : full ? 2 : 1;
        out.marker_color = full && e.out.kind != twin::Kind::FiveV ? kText : kCaution;
    }
    if (focused) { entry_note(e, this_running, row_note_); out.note = row_note_.view(); }
}

void TwinPage::row_fn(void *self, int index, bool focused, kit::RowSpec &out) {
    static_cast<TwinPage *>(self)->build_row(index, focused, out);
}

void TwinPage::compose_footer() {
    foot_text_.clear();
    foot_tone_ = FooterTone::Info;
    if (!note_.view().empty()) {
        foot_tone_ = footer_tone_of(note_color_);
        foot_text_.put(note_.view());
        return;
    }
    int fi = -1;
    if (learn_wait_) fi = kFootReading;
    else if (iq_wait_) {
        const pd::IqPhase p = twin_hw::inline_status().phase;
        fi = (p == pd::IqPhase::Reset1 || p == pd::IqPhase::Sniff1 || p == pd::IqPhase::Reset2 || p == pd::IqPhase::Sniff2)
                 ? kFootIqReset : kFootIqAsk;
    } else if (running()) {
        if (twin_hw::live().waking()) fi = kFootWaking;
        else if (detail_) fi = kFootRunning;
        else {
            const live::Runner &r = twin_hw::live();
            foot_text_.put(K2_P("Live proof ")).put_u32(std::min<unsigned>(r.done_count() + 1, r.count())).put(" of ").put_u32(r.count());
            return;
        }
    } else if (arm_ != Arm::None) {
        foot_tone_ = FooterTone::Caution;
        fi = arm_ == Arm::Delete ? kFootDelArm : arm_ == Arm::Learn ? kFootIqArm : (wake_ok_ ? kFootWakeArm : kFootProveArm);
    } else if (detail_) {
        const Entry *e = det_entry();
        fi = (!e || !e->have) ? (wake_ok_ ? kFootSilent : kFootNoPred) : (e->out.observed ? kFootBasisReq : kFootBasisCaps);
    }
    if (fi >= 0) { foot_text_.put(kFooters[fi]); return; }
    unsigned ran = 0, granted = 0;
    if (!hide_proof_) {
        for (int i = 0; i < n_; i++) {
            const live::Verdict v = twin_hw::live().slot(list_[static_cast<std::size_t>(i)].seq).verdict;
            if (v == live::Verdict::None || v == live::Verdict::Skipped) continue;
            ran++;
            if (v == live::Verdict::Granted) granted++;
        }
    }
    if (ran > 0) {
        foot_tone_ = granted == ran ? FooterTone::Ok : FooterTone::Caution;
        foot_text_.put_u32(granted).put(" of ").put_u32(ran).put(K2_P(" proved"));
        return;
    }
    if (n_ > 0 && have_caps_ && !offer_.view().empty()) {
        foot_text_.put(offer_.view()).put(": ").put_u32(static_cast<uint32_t>(full_)).put(" of ").put_u32(static_cast<uint32_t>(n_)).put(K2_P(" full"));
        return;
    }
    if (n_ > 0 && !have_caps_ && wake_ok_) { foot_text_.put(kFooters[kFootSilent]); return; }
    char buf[32];
    present::footer(static_cast<unsigned>(n_), static_cast<unsigned>(full_), have_caps_, buf);
    foot_text_.put(buf);
}

void TwinPage::learn() { learned(twin_hw::learn_from_identify(std::string_view{}, true), false); }

void TwinPage::learned(const twin_hw::Learned &r, bool contract_changed) {
    switch (r.how) {
    case twin_hw::Learn::Ok:
        if (detail_ && r.store.seq != det_seq_) say(kFooters[kFootOtherTwin], kCaution);
        else if (contract_changed) say(kFooters[kFootIqDiffers], kCaution);
        else say(kFooters[r.store.unchanged ? kFootKnown : r.store.existed ? kFootUpdated : kFootLearned], r.store.unchanged ? kDim : kOk);
        reload();
        if (!detail_)
            if (const Entry *e = entry_by_seq(r.store.seq)) sel_ = static_cast<int>(e - list_.data());
        break;
    case twin_hw::Learn::NotReady: say(kFooters[kFootPlugAlone], kCaution); break;
    case twin_hw::Learn::NotInline:
    case twin_hw::Learn::NoContract: say(kFooters[kFootNothing], kCaution); break;
    case twin_hw::Learn::Store: say(kFooters[r.store.err == twin::Err::Full ? kFootFull : kFootNotStored], kCaution); break;
    }
}

void TwinPage::learn_row(uint32_t now_ms) {
    const pd::Link &link = ctx_.ui->link();
    const bool inline_link = link.inline_mode() || ctx_.inline_mode;
    const int32_t vbus = ctx_.pm_online ? ctx_.vbus_fast_mv : -1;
    const bool alone = pd::identify_alone(inline_link, ctx_.pm_online, vbus, fusb302::caps_this_attach(), link.wait_kind());
    const bool dark = vbus >= 0 && vbus < pd::kDetachVbusMv && !pd::active_caps().valid;
    const twin::LearnPath path = twin::learn_path(alone, inline_link, fusb302::identify_current(), dark);
    if (path != twin::LearnPath::Interrogate) arm_ = Arm::None;
    switch (path) {
    case twin::LearnPath::Identify:
        if (ctx_.ui->identify(now_ms) == Ui::IdResult::Started) {
            learn_wait_ = true;
            learn_wait_until_ = now_ms + kLearnWaitMs;
            clear_note();
            return;
        }
        break;
    case twin::LearnPath::Interrogate: learn_inline(); return;
    case twin::LearnPath::NoPower: say(kFooters[kFootNoPower], kCaution); return;
    case twin::LearnPath::LastIdentify: break;
    }
    learn();
}

void TwinPage::learn_inline() {
    const bool confirm = check_confirm(Arm::Learn);
    switch (twin_hw::inline_start(std::string_view{}, true, confirm, ctx_.ui->twin_ctx(ctx_.now))) {
    case pd::IqRefusal::None: iq_wait_ = true; clear_note(); break;
    case pd::IqRefusal::NeedConfirm: arm_confirm(Arm::Learn); break;
    case pd::IqRefusal::SelfPowered: say(kFooters[kFootIqSelf], kCaution); break;
    case pd::IqRefusal::OwnContract: say(kFooters[kFootIqOwn], kCaution); break;
    case pd::IqRefusal::NoCc:
    case pd::IqRefusal::NotInline: say(kFooters[kFootNothing], kCaution); break;
    default: say(kFooters[kFootBusy], kCaution); break;
    }
}

void TwinPage::learn_inline_end() {
    iq_wait_ = false;
    const twin_hw::InlineLearn &l = twin_hw::inline_learn();
    const pd::IqWhy why = twin_hw::inline_status().why;
    const int silent = (why == pd::IqWhy::SourceResets || why == pd::IqWhy::SourceRestarts) ? kFootIqResets : kFootNoAnswer;
    if (!l.done || l.result.how == twin_hw::Learn::NoContract) { say(kFooters[silent], kCaution); return; }
    learned(l.result, twin_hw::inline_status().match == pd::IqMatch::Differs);
}

void TwinPage::learn_wait_end() {
    learn_wait_ = false;
    if (fusb302::identify_busy()) fusb302::identify_abort();
    if (fusb302::identify_status().state == pd::IdState::Done && fusb302::identify_current()) learn();
    else say(kFooters[kFootNoAnswer], kCaution);
}

void TwinPage::run_entry(const Entry &e) {
    const std::array<uint8_t, 1> seqs{e.seq};
    const bool confirm = check_confirm(Arm::Prove);
    const live::Refusal r = twin_hw::live_start(seqs, confirm, ctx_.ui->twin_ctx(ctx_.now), true);
    if (r == live::Refusal::None) { started_ = true; hide_proof_ = false; clear_note(); }
    else if (r == live::Refusal::NeedConfirm) arm_confirm(Arm::Prove);
    else say(kFooters[static_cast<int>(r)], kCaution);
}

void TwinPage::open_detail() {
    const Entry &e = list_[static_cast<std::size_t>(sel_)];
    twin::Twin det{};
    if (!storage::twin_get(e.seq, det)) return;
    detail_ = true;
    det_seq_ = e.seq;
    det_pdos_ = det.num_pdos;
    det_want_mw_ = twin::want_mw(det);
    act_ = 0;
    arm_ = Arm::None;
    clear_note();
    build_caps_summary(det);
    repaint();
}

void TwinPage::close_detail() {
    detail_ = false;
    arm_ = Arm::None;
    if (const Entry *e = entry_by_seq(det_seq_)) sel_ = static_cast<int>(e - list_.data());
    sel_ = std::clamp(sel_, 0, n_);
    ctx_.rows.restart();
    repaint();
}

void TwinPage::delete_twin() {
    arm_ = Arm::None;
    const twin::Err err = storage::twin_remove(det_seq_);
    reload();
    if (err != twin::Err::Ok) { say(kFooters[kFootNotDel], kCaution); return; }
    say(kFooters[kFootDeleted], kOk);
    close_detail();
}

void TwinPage::build_caps_summary(const twin::Twin &det) {
    det_wants_.clear();
    det_offer_.clear();
    bool has_pps = false;
    for (std::size_t i = 0; i < det.num_pdos && i < det.pdos.size(); i++) {
        const pd::Pdo p = pd::decode_pdo(det.pdos[i]);
        if (p.type == pd::PdoType::Fixed) {
            if (!det_wants_.view().empty()) det_wants_.put_char(' ');
            put_level(det_wants_, p.max_mv, 'V');
        } else if (p.type == pd::PdoType::Pps) has_pps = true;
    }
    if (has_pps) det_wants_.put(det_wants_.view().empty() ? "PPS" : K2_P(" +PPS"));
    if (det_wants_.view().empty()) det_wants_.put("--");

    const pd::SourceCaps &caps = pd::active_caps();
    uint32_t lo = 0, hi = 0, ma = 0, mw = 0, nfixed = 0;
    bool cpps = false;
    for (std::size_t i = 0; caps.valid && i < caps.num_pdos && i < caps.pdos.size(); i++) {
        const pd::Pdo &p = caps.pdos[i];
        if (p.type == pd::PdoType::Fixed) {
            lo = lo ? std::min<uint32_t>(lo, p.max_mv) : p.max_mv;
            hi = std::max<uint32_t>(hi, p.max_mv);
            ma = std::max<uint32_t>(ma, p.max_ma);
            mw = std::max<uint32_t>(mw, p.max_mw);
            nfixed++;
        } else if (p.type == pd::PdoType::Pps) cpps = true;
    }
    if (nfixed == 1) { put_level(det_offer_, hi, 'V'); put_level(det_offer_, ma, 'A'); }
    else if (nfixed > 1) { put_level(det_offer_, lo, '-'); put_level(det_offer_, hi, 'V'); det_offer_.put_char(' '); put_w(det_offer_, mw); }
    if (cpps && !det_offer_.view().empty()) det_offer_.put(K2_P(" +PPS"));
    if (det_offer_.view().empty()) det_offer_.put("--");
}

void TwinPage::paint_detail(uint32_t now_ms) {
    const Entry *e = det_entry();
    const bool run = running();
    uint32_t sig = mix_u32((static_cast<uint32_t>(arm_) << 4) | (static_cast<uint32_t>(run) << 8) |
                           (static_cast<uint32_t>(hide_proof_) << 1) | static_cast<uint32_t>(wake_ok_));
    if (!run) {
        sig = mix_u32(sig, gen_ ^ (stamp_ << 1));
        if (e) sig = mix_u32(sig, static_cast<uint32_t>(twin_hw::live().slot(e->seq).verdict) + 1);
    }
    if (sig == 0) sig = 1;
    const Surface &s = ctx_.content;
    const int16_t cell_y = static_cast<int16_t>(s.h - 68);
    if (sig != det_sig_) {
        det_sig_ = sig;
        gfx_fill(s, 0, kit::kBelowBar, s.w, static_cast<int16_t>(s.h - kit::kBelowBar), kBg);
        char fb[kFitBuf];
        const char *nm = e ? e->name.data() : "";
        gfx_text(s, kSmall, 6, kit::kBodyY, fit_data(kSmall, nm, static_cast<int16_t>(s.w - 12), fb), kText, kBg);
        gfx_fill(s, 6, static_cast<int16_t>(kit::kBodyY + 17), static_cast<int16_t>(s.w - 12), 1, kRule);

        const kit::KvLayout kv{0, kDetPitch, 6, nullptr, nullptr, 72, 19, Align::Right, true};
        const bool have = e && e->have && e->out.kind != twin::Kind::None;
        const bool proved = e && !hide_proof_ && twin_hw::live().slot(e->seq).verdict == live::Verdict::Granted;

        StrBuf<24> val;
        uint16_t p_ink = kFaint;
        if (have) {
            p_ink = grade_ink(e->out, det_pdos_ ? det_want_mw_ : e->out.want_mw);
            put_w(val, e->out.mw);
            if (det_pdos_) { val.put(" / "); put_w(val, det_want_mw_); }
        } else {
            val.put("--");
        }
        kit::kv_row(s, kv, static_cast<int16_t>(kit::kBodyY + 20), proved ? K2_P("Proved") : K2_P("Power"), val.view(), p_ink);

        val.clear();
        if (have) {
            if (e->out.kind == twin::Kind::Pps) val.put("PPS ");
            put_level(val, e->out.mv, 'V');
            put_level(val, e->out.ma, 'A');
        } else {
            val.put("--");
        }
        kit::kv_row(s, kv, static_cast<int16_t>(kit::kBodyY + 20 + kDetPitch), K2_P("Contract"), val.view(), have ? kVolt : kFaint);

        val.clear();
        if (have) {
            val.put(kLimit[static_cast<unsigned>(e->out.limiter)]);
            if (e->out.limiter == twin::Limiter::Cable) { val.put_char(' '); put_level(val, e->out.ma, 'A'); }
        } else {
            val.put("--");
        }
        kit::kv_row(s, kv, static_cast<int16_t>(kit::kBodyY + 20 + 2 * kDetPitch), K2_P("Limit"), val.view(), have ? kDim : kFaint);
        kit::kv_row(s, kv, static_cast<int16_t>(kit::kBodyY + 20 + 3 * kDetPitch), K2_P("Offer"), det_offer_.view(), kText);
        kit::kv_row(s, kv, static_cast<int16_t>(kit::kBodyY + 20 + 4 * kDetPitch), K2_P("Wants"), det_wants_.view(), kText);

        cell_.init(s, cell_y, 64);
        vbus_sig_ = 0;
        step_sig_ = 0;
        if (arm_ == Arm::None && !run) {
            ctx_.rows.init(s, kBoxY, &TwinPage::row_fn, this);
            ctx_.rows.restart();
            ctx_.rows.invalidate();
        }
    }
    if (arm_ != Arm::None) {
        const int32_t left = std::max<int32_t>(0, static_cast<int32_t>(armed_until_ - now_ms));
        StrBuf<24> sub;
        sub.put(K2_P("closes in ")).put_u32(static_cast<uint32_t>((left + 999) / 1000)).put_char('s');
        cell_.draw_armed(K2_P("CONFIRM"), sub.view(), std::clamp<int>(left * 1000 / static_cast<int32_t>(Ui::kConfirmWindowMs), 0, 1000));
    } else if (run) {
        if (vbus_sig_ == 0 || static_cast<int32_t>(now_ms - vbus_next_) >= 0) {
            StrBuf<12> v;
            pg::put_unit_or_dash(v, ctx_.pm_online && ctx_.vbus_fast_mv >= 0, ctx_.vbus_fast_mv, 2, 'V');
            const bool waking = twin_hw::live().waking();
            StrBuf<24> asked;
            if (waking) asked.put(kFooters[kFootWaking]);
            else if (e && e->have) { put_level(asked, e->out.mv, 'V'); put_level(asked, e->out.ma, 'A'); }
            static constexpr kit::KvLayout kInfoKv{0, kit::kInfoPitch, kit::kInfoTagX, nullptr, nullptr, kit::kInfoValueX, 21, Align::Left, true};
            const uint32_t ss = pg::mix_str(asked.view()) | 1u;
            if (ss != step_sig_) {
                kit::kv_row(s, kInfoKv, static_cast<int16_t>(cell_y + 4), waking ? "Step" : K2_P("Asked"), asked.view(), kText);
                step_sig_ = ss;
            }
            const uint32_t vs = pg::mix_str(v.view()) | 1u;
            if (vs != vbus_sig_) kit::kv_row(s, kInfoKv, static_cast<int16_t>(cell_y + 24), "VBUS", v.view(), kVolt);
            vbus_sig_ = vs;
            vbus_next_ = now_ms + 250;
        }
    } else {
        ctx_.rows.set_count(kActions);
        ctx_.rows.select(act_);
        ctx_.rows.draw(now_ms, ctx_.budget);
    }
}

bool TwinPage::on_event(Event e) {
    if (e.press != Press::Short) return false;
    switch (e.button) {
    case Button::Back:
        if (learn_wait_) { learn_wait_ = false; fusb302::identify_abort(); say(kFooters[kFootStopped], kDim); }
        else if (iq_wait_) { iq_wait_ = false; twin_hw::inline_cancel(); say(kFooters[kFootIqStop], kDim); }
        else if (running()) {
            const bool was_waking = twin_hw::live().waking();
            ctx_.ui->cancel_twin();
            say(kFooters[was_waking ? kFootWakeStop : kFootStopped], kDim);
        } else if (arm_ != Arm::None) { arm_ = Arm::None; }
        else if (detail_) { close_detail(); return true; }
        else return false;
        break;
    case Button::Plus:
    case Button::Minus:
        if (running() || learn_wait_ || iq_wait_) return true;
        arm_ = Arm::None;
        if (detail_) act_ = std::clamp(act_ + (e.button == Button::Plus ? 1 : -1), 0, kActions - 1);
        else sel_ = std::clamp(sel_ + (e.button == Button::Plus ? 1 : -1), 0, n_);
        break;
    case Button::Ok:
        if (running() || learn_wait_ || iq_wait_) return true;
        if (!detail_) {
            if (sel_ == n_) learn_row(ctx_.now);
            else open_detail();
        } else if (arm_ == Arm::Delete) {
            if (check_confirm(Arm::Delete)) { delete_twin(); return true; }
        } else if (act_ == 0) {
            if (const Entry *d = det_entry()) run_entry(*d);
        } else if (act_ == 1) {
            learn_row(ctx_.now);
        } else {
            arm_confirm(Arm::Delete);
        }
        break;
    default: return false;
    }
    update(ctx_.now);
    return true;
}

Strip TwinPage::labels() const {
    Strip l = list_strip(base_labels(), detail_ ? act_ : sel_, detail_ ? kActions : n_ + 1);
    sl::Id ok = sl::None;
    if (running() || learn_wait_ || iq_wait_) l[Button::Back] = sl::Stop;
    else if (arm_ != Arm::None) ok = sl::Confirm;
    else if (!detail_) ok = sel_ == n_ ? sl::Learn : sl::Open;
    else ok = act_ == 0 ? sl::Run : act_ == 1 ? sl::Learn : sl::Delete;
    l[Button::Ok] = ok;
    return l;
}

void TwinPage::update(uint32_t now_ms) {
    title_badge(false);
    if (note_until_ && static_cast<int32_t>(now_ms - note_until_) >= 0) clear_note();
    if (arm_ != Arm::None && static_cast<int32_t>(now_ms - armed_until_) >= 0) arm_ = Arm::None;
    if (started_ && !running()) {
        started_ = false;
        if (twin_hw::live().reason() == live::Reason::NoOffer) say(kFooters[kFootNoOffer], kCaution);
    }
    const bool wake_ok = twin_hw::can_wake(ctx_.ui->twin_ctx(now_ms));
    if (wake_ok != wake_ok_ && !running()) { wake_ok_ = wake_ok; ctx_.rows.invalidate(); det_sig_ = 0; }
    if (learn_wait_ && (!fusb302::identify_busy() || static_cast<int32_t>(now_ms - learn_wait_until_) >= 0)) learn_wait_end();
    if (iq_wait_ && !twin_hw::inline_running()) learn_inline_end();
    if (!loaded_ || gen_ != storage::generation() || stamp_ != twin_hw::predict_stamp()) {
        const bool charger_changed = loaded_ && stamp_ != twin_hw::predict_stamp();
        reload();
        if (charger_changed && !running()) hide_proof_ = true;
    }
    if (running()) hide_proof_ = false;
    if (detail_ && !det_entry()) { close_detail(); return; }
    compose_footer();
    {
        uint32_t sg = mix_u32(static_cast<uint32_t>(foot_tone_) * 31u + 1u);
        sg = mix(sg, foot_text_.view());
        if (foot_.valid && foot_.needs(sg)) {
            draw_footer(ctx_.content, FooterTone::Info, {});
            ctx_.rows.invalidate();
            det_sig_ = 0;
        }
        foot_.sig = sg;
        foot_.valid = true;
    }
    if (detail_) paint_detail(now_ms);
    else {
        sel_ = std::clamp(sel_, 0, n_);
        ctx_.rows.set_count(rows());
        ctx_.rows.select(sel_);
        ctx_.rows.draw(now_ms, ctx_.budget);
    }
    if (foot_tone_ != FooterTone::Info && !foot_text_.view().empty())
        draw_toast(ctx_.content, foot_tone_, foot_text_.view());
}

}  // namespace k2
