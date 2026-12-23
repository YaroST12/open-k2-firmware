// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/ui/ui_twin.hpp"
#include "k2/drivers/pill_hold.hpp"

#include <algorithm>

#include "k2/core/round.hpp"
#include "k2/core/storage.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/pd/pd_link.hpp"
#include "k2/pd/pd_passive.hpp"
#include "k2/pd/pd_source.hpp"
#include "k2/twin/learn.hpp"
#include "k2/twin/present.hpp"
#include "k2/twin/twin_hw.hpp"
#include "k2/twin/usbdata.hpp"
#include "k2/ui/home_model.hpp"
#include "k2/ui/text.hpp"
#include "k2/ui/twin_rows.hpp"
#include "k2/ui/ui.hpp"
#include "k2/ui/ui_elem.hpp"
#include "k2/ui/ui_pages.hpp"
#include "k2/ui/ui_style.hpp"

namespace k2 {

namespace {

namespace live = twin::live;
namespace present = twin::present;

// The fixed texts. Footers are one line of at most kFooterCells (font 16), notes one line of kNoteMaxPx (font 12); a text
// that does not fit fails the build, it is never cut.
constexpr const char *kLearnText = K2_P("Learn from device");
constexpr const char *kAskAgainText = K2_P("Ask charger again");
constexpr auto kActionText = strpack::texts<"Details", "Prove live", "Compat", "Re-learn from device", "Delete twin">;
constexpr auto kFooters = strpack::texts<
    "Asks the charger. Confirm", "Stopped. 5V back", "Tool or test running", "Load attached. Unplug it",
    "Power monitor not ready", "No charger to run against", "No twin yet. Learn one", "Twin learned", "Twin updated",
    "Already known", "Plug a device in alone", "Nothing to learn from", "Library full", "Twin not stored",
    "Reading the device", "Device did not answer", "Deletes this twin", "Twin deleted", "Saved as another twin",
    "Basis: its sink caps", "Basis: sniffed Request", "No charger. No prediction", "Twin not deleted",
    "Live proof running",
    // A charger that has not offered: the wake (docs/ui/UI_SYSTEM.md 9.9). The K2 presents Rd only after the confirm.
    "Wakes charger. Confirm", "Waking charger", "Charger has not offered", "Charger did not offer",
    "Stopped. Charger released",
    // Learning a device inline: the K2 resets the link and asks the device itself (docs/features/DEVICE_TWIN.md section 9).
    "Resets the link. Confirm", "Resetting the link", "Asking the device", "Stopped. Link reset", "Learned. Contract changed",
    "K2 runs on this VBUS", "K2 holds the contract", "No power. Add a charger",
    // The source Hard Resets on the first question: asking through this charger is not possible (docs/features/DEVICE_TWIN.md 9.1).
    "Charger resets when asked",
    // The same through a source that re-negotiates after the first question (a laptop port).
    "Charger restarts if asked",
    // A device inline, no charger list: the Hard Reset makes the charger list again (docs/features/DEVICE_TWIN.md section 5).
    "Asking the charger again", "Charger offered again", "Reset not sent",
    "Storage full",
    // A charger on the plug that is asleep (Rp, VBUS dark): Learn wakes it with the K2's own Rd, never inline.
    "Charger asleep. Waking",
    // A dual-role device learned alone (a power bank): inline it lists what it really draws.
    "Saved. Best done inline"
>;
constexpr int kFootWakeArm = 24, kFootWaking = 25, kFootSilent = 26, kFootNoOffer = 27, kFootWakeStop = 28;
constexpr int kFootIqArm = 29, kFootIqReset = 30, kFootIqAsk = 31, kFootIqStop = 32, kFootIqDiffers = 33, kFootIqSelf = 34,
              kFootIqOwn = 35, kFootNoPower = 36, kFootIqResets = 37, kFootIqRestarts = 38;
constexpr int kFootAskAgain = 39, kFootOfferedAgain = 40, kFootResetNot = 41, kFootStorageFull = 42, kFootAsleep = 43,
              kFootDrpAlone = 44;
constexpr auto kNotes = strpack::texts<
    "no charger to predict from", "", "live proof running", "",   // 1, 3: retired explainers (indices kept)
    "no contract, charger", "stopped", "charger sent no caps", "unsafe VBUS, stopped", "gets 100 of 240W, charger",
    "charger refused 20V", "no PS_RDY at 20V", "charger reset at 20V", "out of band 20.0V", "asks the charger for 20V5A",
    "asks for PPS 20.5V5A",
    "wakes the charger first", "waking the charger", "charger has not offered",
    "no charger. Device is source",
    "Best inline: K2 on a charger",   // Learn / Re-learn: charger on the top plug, device on the bottom port
    "skipped, nothing usable", "skipped, over monitor limit", "skipped, request not built", "skipped, twin unreadable"   // live::Skip 1..4
>;
constexpr int kNoteWakes = 15, kNoteWaking = 16, kNoteSilent = 17, kNoteDevice = 18, kNoteInline = 19, kNoteSkip = 19;   // + live::Skip
static_assert(static_cast<int>(live::Skip::NoTwin) == 4 && kNotes.size() == kNoteSkip + 5);
// What limits the contract (the Limit row's value).
constexpr auto kLimit = strpack::texts<"none", "device", "charger", "cable">;
static_assert(all_fit_p(kFooters, kSmallAdvPx, kFooterCells * static_cast<int>(kSmallAdvPx)), "a Device twins footer is wider than the footer line");
static_assert(all_fit_p(kNotes, kLabelAdv, kit::kNoteMaxPx), "a Device twins note is wider than the note box");
static_assert(all_fit_p(kActionText, kSmallAdvPx, 208 - ListView::kBarW - kit::kTextX), "a Device twins action runs into the scroll lane");
static_assert(fits_px_p(kSmallAdvPx, kLearnText, 208 - ListView::kBarW - kit::kTextX), "the Learn row text runs into the scroll lane");
static_assert(fits_px_p(kSmallAdvPx, kAskAgainText, 208 - ListView::kBarW - kit::kTextX), "the Ask charger again row text runs into the scroll lane");

// The runner's verdict as the kit's verdict cell shows it: a charger that said no or never answered is a fail, a run the
// user stopped and a twin the K2 skipped (nothing sent) are dim.
kit::Verdict cell_of(live::Verdict v) {
    switch (v) {
    case live::Verdict::Granted: return kit::Verdict::Pass;
    case live::Verdict::Cancelled: return kit::Verdict::Stopped;
    case live::Verdict::Skipped: return kit::Verdict::Skip;
    case live::Verdict::None: return kit::Verdict::None;
    default: return kit::Verdict::Fail;   // Refused, NoPsRdy, OutOfBand, NoCaps, Reset, Unsafe
    }
}

constexpr uint32_t kLearnWaitMs = 15000;   // an alone-Identify: contract wait (~650 ms) + the VDMs; generous

// Detail geometry (docs/ui/UI_SYSTEM.md 9.2): body lines from kBodyY, the action box under them.
// One KvTable: font-16 rows on the InfoBlock pitch (20 px), keys at x6, values from x66 (17 cells to x202).
constexpr kit::KvLayout kTwKv{0, kit::kInfoPitch, 6, nullptr, nullptr, static_cast<int16_t>(202 - 17 * 8), 17, Align::Left};
static_assert(6 + 7 * 8 < kTwKv.value_x, "the longest key (Charger) ends before the values");
// The same columns for a line that lays its whole row (the detail repaints line by line, not the body at once).
constexpr kit::KvLayout kTwLine{0, kit::kInfoPitch, 6, nullptr, nullptr, kTwKv.value_x, 17, Align::Left, true};
constexpr const char *kTwinWord = "Twin";   // the key of the open twin's own name
constexpr int16_t kCellY = 156, kCellH = 64;     // the armed ActionCell / the proof box (the charger test's START box)
static_assert(all_fit_p(kLimit, 8, 17 * 8), "a limit word fits the value box");
// How the proof's ask reads, by kind class: the Prove row's note (lower case) and the armed footer. A level (11V3A / 36V3.9A) follows.
constexpr int ask_class(twin::Kind k) {
    switch (k) {
    case twin::Kind::Pps: return 1;
    case twin::Kind::Avs: return 2;
    case twin::Kind::EprAvs: return 3;
    case twin::Kind::EprFixed: return 4;
    default: return 0;
    }
}
constexpr auto kAskNote = strpack::texts<"asks the charger for ", "asks for PPS up to ", "asks for AVS up to ",
                                    "asks EPR AVS up to ", "asks for EPR ">;
constexpr auto kAskFoot = strpack::texts<"Asks the charger for ", "Asks for PPS up to ", "Asks for AVS up to ",
                                    "Asks EPR AVS up to ", "Asks for EPR ">;
static_assert(all_fit_p(kAskNote, kLabelAdv, kit::kNoteMaxPx - 7 * kLabelAdv), "an ask note with its 36V3.9A level is wider than the note box");
static_assert(all_fit_p(kAskFoot, kSmallAdvPx, (kFooterCells - 3) * static_cast<int>(kSmallAdvPx)), "an ask footer with its level is wider than the footer line");
// A caution row of the detail's facts (rule 12): the charger lists SPR AVS after PPS. The key and the short value of the value box.
constexpr const char *kNoteKey = K2_P("Note");
constexpr const char *kAvsLate = K2_P("AVS after PPS");
static_assert(fits_px_p(kSmallAdvPx, kAvsLate, 17 * 8), "the AVS order caution fits the value box");
static_assert(fits_px_p(kLabelAdv, K2_P("AVS after PPS: may be unused"), kit::kNoteMaxPx), "the AVS order note fits the note box");

constexpr uint32_t kNoDraw = 0xFFFFFFFFu;   // no power monitor: the live draw is unknown
const char *limiter_word(twin::Limiter l) {
    switch (l) {
    case twin::Limiter::Charger: return K2_P("charger");
    case twin::Limiter::Cable: return K2_P("cable");
    default: return K2_P("device");
    }
}

// The charger's best offer (pd::better_offer) in the protocol-row format: "PD 20V 3A", "EPR 28V 5A" above 20 V,
// "PPS 21V 5A" / "AVS 28V 5A" for an APDO that carries more than every fixed level.
void put_top_offer(StrBufBase &b, const pd::SourceCaps &caps) {
    const pd::Pdo *best = nullptr;
    for (std::size_t i = 0; caps.valid && i < caps.num_pdos && i < caps.pdos.size(); i++) {
        const pd::Pdo &p = caps.pdos[i];
        if (p.type != pd::PdoType::Fixed && p.type != pd::PdoType::Pps && p.type != pd::PdoType::Avs) continue;
        if (p.max_mv && (!best || pd::better_offer(p, *best))) best = &p;
    }
    if (!best) return;
    b.fmt<"%s%lV %lA">(best->type == pd::PdoType::Pps ? K2_R("PPS ") : best->type == pd::PdoType::Avs ? K2_R("AVS ")
                       : best->max_mv > 20000 ? K2_R("EPR ") : K2_R("PD "), best->max_mv, pd::rated_ma(*best));
}

// The ink of a prediction (present::rating, the list marker's rule too): green all it needs, amber from 60 %, red below.
uint16_t grade_ink(const twin::Outcome &o) {
    switch (present::rating(o)) {
    case twin::Grade::Full: return kOk;
    case twin::Grade::Partial: return kCaution;
    case twin::Grade::Poor: break;
    }
    return kError;
}

}  // namespace

bool TwinPage::running() const { return twin_hw::live_running(); }

[[gnu::noinline]] const TwinPage::Entry *TwinPage::entry_by_seq(uint8_t seq) const {
    for (int i = 0; i < n_; i++)
        if (list_[static_cast<std::size_t>(i)].seq == seq) return &list_[static_cast<std::size_t>(i)];
    return nullptr;
}

void TwinPage::arm(Arm a) {
    arm_ = a;
    armed_until_ = ctx_.now + Ui::kConfirmWindowMs;
    note_.clear();
    note_until_ = 0;
}

void TwinPage::draw_static() {
    title_ = detail_ ? &rail::kTwin : &rail::kTwins;
    title_bar();
    if (details_) {
        det_sig_ = 0;   // update() lays the grid and the rows out and paints them
    } else if (detail_) {
        draw_next_ = 0;   // sample the live draw at once
        cell_.invalidate();
        vbus_sig_ = 0;
    } else {
        kit::RowList::clear_body_around(ctx_.content);
        pick_list_init(&TwinPage::row_fn, rows(), sel_);
    }
    invalidate();
}

void TwinPage::invalidate() {
    foot_.invalidate();
    toast_drawn_ = false;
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
    note_.clear();
    note_until_ = 0;
    hide_proof_ = false;
    proof_session_ = 0;
    started_ = false;
    iq_wait_ = false;
    renego_wait_ = false;
    renego_ok_ = false;
    detail_ = false;
    details_ = false;
    wake_ok_ = false;
    title_ = &rail::kTwins;
    reload();
    invalidate();
    ctx_.rows.restart();
    pick_list_init(&TwinPage::row_fn, rows(), sel_);
    compose_footer();
}

// Paged away or popped while this page's own proof is running: ask 5 V back and end it (a run the remote started is left alone).
// The Rd a woken charger's proof left on for the page goes back too: opening the page presents nothing, leaving it leaves nothing.
void TwinPage::leave() {
    if (started_ && running()) ctx_.ui->cancel_twin();
    twin_hw::wake_release();
    if (learn_wait_) fusb302::identify_abort();   // the read this page started: release the line, learn nothing
    learn_wait_ = false;
    if (iq_wait_) twin_hw::inline_cancel();       // the interrogation this page started: its final reset goes out, nothing is learned
    iq_wait_ = false;
    renego_wait_ = false;                         // the Hard Reset is already out; the charger relists without this page
    started_ = false;
    detail_ = false;
    details_ = false;
    title_ = &rail::kTwins;
}

// The library and the prediction per twin against the charger's list now. One flash read per twin, only when the library or the
// charger changed (update() compares the stamps), never while a row paints.
// Out of line: the seq list and a Twin copy would otherwise be inlined into Ui::tick's frame (stack budget, FRAME_MAX).
[[gnu::noinline]] void TwinPage::reload() {
    std::array<uint8_t, twin::kCapacity> seqs{};
    const unsigned found = storage::twin_list(seqs);
    n_ = 0;
    full_ = 0;
    have_caps_ = false;
    dev_src_ = twin_hw::source_is_device();   // a phone alone powering the K2: its 5 V is no charger's offer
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
    if (!dev_src_) put_top_offer(offer_, pd::active_caps());
    gen_ = storage::generation();
    stamp_ = twin_hw::predict_stamp();
    loaded_ = true;
    sel_ = std::clamp(sel_, 0, list_last());
    if (have_det) {
        det_ = det_copy;
        det_pdos_ = det_copy.num_pdos;
        det_want_mw_ = twin::want_mw(det_copy);
        build_info(det_copy);
    }
    det_sig_ = 0;
}

void TwinPage::say(const char *text, uint16_t color) {
    note_.set<"%s">(text);
    note_color_ = color;
    note_until_ = ctx_.now + 2500;
}

// The focused twin's note: the prediction ("gets 36 of 55W, cable"), or the proof on this charger ("proved 36W").
void TwinPage::entry_note(const Entry &e, bool running_this, StrBuf<40> &out) const {
    out.clear();
    if (!e.have) {   // no list to predict from: a charger waiting on the plug is a charger that has not offered yet
        if (running_this && twin_hw::live().waking()) out.put(kNotes[kNoteWaking]);
        else if (running_this) out.put(kNotes[2]);
        else out.put(dev_src_ ? kNotes[kNoteDevice] : wake_ok_ ? kNotes[kNoteSilent] : kNotes[0]);
        return;
    }
    if (running_this) {
        out.put(kNotes[2]);
        return;
    }
    const live::Slot &slot = twin_hw::live().slot(e.seq);
    twin::Outcome o = e.out;
    if (!hide_proof_ && cell_of(slot.verdict) != kit::Verdict::None) {
        live::to_asked(slot, o);
        switch (slot.verdict) {
        case live::Verdict::Skipped: out.put(kNotes[kNoteSkip + static_cast<int>(slot.skip)]); return;
        case live::Verdict::Granted: out.fmt<"proved %wW">(o.mw); return;
        case live::Verdict::Cancelled: out.put(kNotes[5]); return;
        case live::Verdict::NoCaps: out.put(kNotes[6]); return;
        case live::Verdict::Unsafe: out.put(kNotes[7]); return;
        case live::Verdict::OutOfBand:
            out.fmt<"out of band">();
            if (slot.measured_mv) {
                out.fmt<" %1V">(slot.measured_mv);
            }
            return;
        case live::Verdict::Refused: out.fmt<"charger refused ">(); break;
        case live::Verdict::NoPsRdy: out.fmt<"no PS_RDY at ">(); break;
        case live::Verdict::Reset: out.fmt<"charger reset at ">(); break;
        default: out.put(live::name(slot.verdict)); return;
        }
        out.fmt<"%lV">(o.mv);
        return;
    }
    if (o.kind == twin::Kind::None) {
        out.put(kNotes[4]);
    } else if (o.kind == twin::Kind::FiveV) {
        out.fmt<"5V only, %s">(limiter_word(o.limiter));
    } else {
        // observed: from the device's own Request, what it asked for. A predicted PPS contract is a range, so it says "up to":
        // the device picks its own voltage inside the overlap, the K2 does not claim one.
        const char *pw = present::prog_word(o.kind);
        if (o.observed) out.fmt<"asked ">();
        else if (pw) out.fmt<"%s up to ">(pw);
        else out.fmt<"gets ">();
        const uint32_t got = round::mw_to_w(o.mw), want = round::mw_to_w(o.want_mw);
        if (want > got) out.fmt<"%u of %uW, %s">(got, want, limiter_word(o.limiter));
        else out.fmt<"%u%s">(got, o.limiter == twin::Limiter::Device ? K2_R("W, device max") : K2_R("W, full"));
        // The longest forms ("EPR AVS up to 140W, device max") pass the note box: the limiter goes, the watts stay.
        const std::size_t cut = out.view().rfind(", ");
        if (out.view().size() > kit::kNoteMaxPx / kLabelAdv && cut != std::string_view::npos) out.truncate(cut);
    }
}

void TwinPage::build_row(int index, bool focused, kit::RowSpec &out) {
    if (details_) build_details_row(index, out);
    else if (detail_) build_action_row(index, focused, out);
    else build_list_row(index, focused, out);
}

// What a list row shows: the shape marker (or the verdict cell after a proof) and the full name; the note when focused.
void TwinPage::build_list_row(int index, bool focused, kit::RowSpec &out) {
    kit::reset(out);
    if (index == n_) {   // "Learn from device"
        out.marker = kit::Marker::Icon;
        out.icon = Icon::Chip;
        out.text = kLearnText;
        if (focused) out.note = kNotes[kNoteInline];   // the setup a learn needs (user 2026-12-01)
        return;
    }
    if (index == n_ + 1) {   // "Ask charger again": only while a device is inline and the charger listed nothing
        out.marker = kit::Marker::Icon;
        out.icon = Icon::Rotate;
        out.text = kAskAgainText;
        return;
    }
    const Entry &e = list_[static_cast<std::size_t>(index)];
    out.text = std::string_view(e.name.data());
    out.data = true;                                  // a name from the library: fitted by fit_data, counted
    const bool this_running = running() && twin_hw::live().current() == e.seq;
    const kit::Verdict cell = this_running ? kit::Verdict::Running
                              : hide_proof_ ? kit::Verdict::None
                                            : cell_of(twin_hw::live().slot(e.seq).verdict);
    if (this_running || cell != kit::Verdict::None) {
        out.marker = kit::Marker::Verdict;
        out.state = static_cast<uint8_t>(cell);
    } else if (e.have) {   // the detail page's colour rule (present::rating)
        out.marker = kit::Marker::Icon;
        out.marker_color = grade_ink(e.out);   // shape and colour both tell the grade: dot, diamond, ring
        out.icon = out.marker_color == kOk ? Icon::Full : out.marker_color == kCaution ? Icon::Partial : Icon::Poor;
    }
    if (!focused) return;
    entry_note(e, this_running, row_note_);
    out.note = row_note_.view();
}

// The Details page (docs/ui/UI_SYSTEM.md 9.10): the dim key, its value as the tail; a key-less row of its own text (the name, the
// vendor) is external data, fitted by fit_data.
int TwinPage::details_rows() const {
    twin_rows::Row r;
    return twin_rows::row(det_, -1, r);
}

void TwinPage::build_details_row(int index, kit::RowSpec &out) {
    kit::reset(out);
    twin_rows::row(det_, index, drow_);
    out.section_before = (drow_.flags & twin_rows::kFRule) != 0;
    if (drow_.flags & twin_rows::kFText) {
        out.text = drow_.val.view();
        out.data = true;
        return;
    }
    out.text = drow_.key;
    out.text_color = kDim;
    out.tail = drow_.val.view();
    out.tail_color = (drow_.flags & twin_rows::kFDim) ? kDim : kText;
    out.tail_units = (drow_.flags & twin_rows::kFUnits) != 0;
}

void TwinPage::grid_fn(void *self, int index, kit::ResultRowSpec &out) {
    auto *p = static_cast<TwinPage *>(self);
    twin_rows::grid_row(p->det_, index, out, p->gtxt_);
}

// One scroll index over the grid lines, then the rows: inside the grid, the grid starts at that line and the rows follow under
// it from their top; past it, the rows own the body. The grid is never pinned: a seven-level twin's grid can fill the body.
void TwinPage::layout_details() {
    const Surface &s = ctx_.content;
    kit::ResultRowSpec r;
    dgrid_n_ = twin_rows::grid_row(det_, -1, r, gtxt_);
    pick_list_init(&TwinPage::row_fn, details_rows(), -1);   // read-only: no focus, PLUS / MINUS move the window
    ctx_.rows.raw().set_offset(0);
    dmax_ = dgrid_n_ + ctx_.rows.state().max_offset();
    dfirst_ = std::clamp(dfirst_, 0, dmax_);   // a shorter record (reload) pulls the window back
    drows_y_ = kit::kBodyY;
    if (dfirst_ < dgrid_n_) {
        int y = kit::kBodyY;
        for (int i = dfirst_; i < dgrid_n_; i++) {
            twin_rows::grid_row(det_, i, r, gtxt_);
            if (i == dfirst_) r.section = false;
            y += kit::result_row_h(r);
        }
        // Rows only when one fits under the grid; else the grid takes the body to the bottom.
        const bool rows_fit = y <= kFooterY - kit::kRowH - kit::kFocusExtra;
        drows_y_ = static_cast<int16_t>(rows_fit ? y : kFooterY);
        dgrid_.init(s, kit::kBodyY, drows_y_, &TwinPage::grid_fn, this);
        dgrid_.set_count(dgrid_n_);
        dgrid_.set_first(dfirst_);
        if (rows_fit) {
            ctx_.rows.init(s, drows_y_, &TwinPage::row_fn, this);
            ctx_.rows.select(-1);
        }
    } else {
        ctx_.rows.raw().set_offset(dfirst_ - dgrid_n_);
    }
    ctx_.rows.invalidate();
}

void TwinPage::show_details(bool on) {
    details_ = on;
    dfirst_ = 0;
    ctx_.rows.restart();
    if (!on) det_sig_ = 0;   // the detail body and its action list repaint, Details still focused
    repaint();
}

// The detail's action rows: Details (drills in), Prove live (the verdict cell once proved), Re-learn from device, Delete twin.
void TwinPage::build_action_row(int index, bool focused, kit::RowSpec &out) {
    kit::reset(out);
    out.text = kActionText[std::clamp(index, 0, kActions - 1)];
    if (index == kActDetails || index == kActCompat) {
        out.chevron = true;
        return;
    }
    index--;   // the rows below keep their own order
    const Entry *e = det_entry();
    if (index == 0) {
        if (e && !hide_proof_) {
            const kit::Verdict cell = cell_of(twin_hw::live().slot(e->seq).verdict);
            if (cell != kit::Verdict::None) {
                out.marker = kit::Marker::Verdict;
                out.state = static_cast<uint8_t>(cell);
            }
        }
        const bool provable = e && e->have && e->out.kind != twin::Kind::None && e->out.kind != twin::Kind::FiveV;   // (an EPR level too)
        const bool wakes = e && !e->have && wake_ok_ && !running();   // no list yet, a charger on the plug: the proof wakes it first
        if (!provable && !wakes) out.text_color = kDim;
        if (!focused) return;
        row_note_.clear();
        if (!e) {
            row_note_.put(kNotes[0]);
        } else if (!e->have) {
            if (wakes && out.marker != kit::Marker::Verdict) row_note_.put(kNotes[kNoteWakes]);
            else entry_note(*e, running(), row_note_);
        } else if (out.marker == kit::Marker::Verdict) {
            entry_note(*e, false, row_note_);
        } else if (provable) {
            row_note_.put(kAskNote[ask_class(e->out.kind)]);   // a range: the proof asks for its top, the device would pick lower
            row_note_.fmt<"%lV %lA">(e->out.mv, e->out.ma);
        } else {
            entry_note(*e, false, row_note_);
        }
        out.note = row_note_.view();
        return;
    }
    if (index == kActLearn - 1 && focused) out.note = kNotes[kNoteInline];   // the setup a learn needs; Delete: no note
}

void TwinPage::row_fn(void *self, int index, bool focused, kit::RowSpec &out) {
    static_cast<TwinPage *>(self)->build_row(index, focused, out);
}

// The one fact for the footer: the last result or refusal for a moment, else the read or run in flight, the armed confirm,
// then (list) the last run's tally or what this charger does for the stored devices, (detail) what the prediction rests on.
void TwinPage::compose_footer() {
    foot_text_.clear();
    foot_tone_ = FooterTone::Info;
    if (note_.view().size()) {
        foot_tone_ = footer_tone_of(note_color_);
        foot_text_.put(note_.view());
        return;
    }
    if (learn_wait_) {
        foot_text_.put(kFooters[14]);
        return;
    }
    if (iq_wait_) {   // the resets drop VBUS: say which step the link is in
        const pd::IqPhase p = twin_hw::inline_status().phase;
        const bool resetting = p == pd::IqPhase::Reset1 || p == pd::IqPhase::Sniff1 || p == pd::IqPhase::Reset2 || p == pd::IqPhase::Sniff2;
        foot_text_.put(kFooters[resetting ? kFootIqReset : kFootIqAsk]);
        return;
    }
    if (renego_wait_) {
        foot_text_.put(kFooters[kFootAskAgain]);
        return;
    }
    if (running()) {
        if (detail_) {
            foot_text_.put(twin_hw::live().waking() ? kFooters[kFootWaking] : kFooters[23]);
            return;
        }
        if (twin_hw::live().waking()) {
            foot_text_.put(kFooters[kFootWaking]);
            return;
        }
        const live::Runner &r = twin_hw::live();
        foot_text_.fmt<"Live proof %u of %u">(std::min<unsigned>(r.done_count() + 1, r.count()), r.count());
        return;
    }
    if (arm_ == Arm::Prove) {
        foot_tone_ = FooterTone::Caution;
        const Entry *e = det_entry();
        if (e && e->have) {
            foot_text_.fmt<"%s%lV">(kAskFoot[ask_class(e->out.kind)], e->out.mv);
        } else {
            foot_text_.put(wake_ok_ ? kFooters[kFootWakeArm] : kFooters[0]);
        }
        return;
    }
    if (arm_ == Arm::Delete || arm_ == Arm::Learn || arm_ == Arm::Renego) {
        foot_tone_ = FooterTone::Caution;
        foot_text_.put(kFooters[arm_ == Arm::Delete ? 16 : kFootIqArm]);   // Learn and Renego both reset the link
        return;
    }
    if (detail_) {
        const Entry *e = det_entry();
        if (!e || !e->have) foot_text_.put(wake_ok_ ? kFooters[kFootSilent] : kFooters[21]);
        else foot_text_.put(e->out.observed ? kFooters[20] : kFooters[19]);
        return;
    }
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
        foot_text_.fmt<"%u of %u proved">(granted, ran);
        return;
    }
    if (n_ > 0 && have_caps_ && offer_.view().size()) {
        foot_text_.fmt<"%s: %u of %u full">(offer_.c_str(), static_cast<uint32_t>(full_), static_cast<uint32_t>(n_));
        return;
    }
    if (n_ > 0 && !have_caps_ && wake_ok_) {   // a charger waits on the plug: it has not offered yet, not "no charger"
        foot_text_.put(kFooters[kFootSilent]);
        return;
    }
    char buf[32];
    present::footer(static_cast<unsigned>(n_), static_cast<unsigned>(full_), have_caps_, buf);
    foot_text_.put(buf);
}

void TwinPage::learn() { learned(twin_hw::learn_from_identify(std::string_view{}, true), false); }

// What a learn stored, or why it stored nothing. `contract_changed`: an interrogation's renegotiated contract differs from the
// first one (the device asked differently once it was asked): learned, but said in amber.
void TwinPage::learned(const twin_hw::Learned &r, bool contract_changed) {
    switch (r.how) {
    case twin_hw::Learn::Ok:
        if (detail_ && r.store.seq != det_seq_) say(kFooters[18], kCaution);   // another device answered: this twin is kept
        else if (contract_changed) say(kFooters[kFootIqDiffers], kCaution);
        else if (!r.store.unchanged && twin_hw::learned_drp_alone(r)) say(kFooters[kFootDrpAlone], kCaution);
        else say(r.store.unchanged ? kFooters[9] : r.store.existed ? kFooters[8] : kFooters[7], r.store.unchanged ? kDim : kOk);
        reload();
        if (!detail_)
            if (const Entry *e = entry_by_seq(r.store.seq)) sel_ = static_cast<int>(e - list_.data());
        break;
    case twin_hw::Learn::NotReady: say(kFooters[10], kCaution); break;
    case twin_hw::Learn::NotInline:
    case twin_hw::Learn::NoContract: say(kFooters[11], kCaution); break;
    case twin_hw::Learn::Store: say(r.store.err == twin::Err::Full ? kFooters[12] : r.store.err == twin::Err::Floor ? kFooters[kFootStorageFull] : kFooters[13], kCaution); break;
    }
}

// OK on Learn (or Re-learn). A device alone on the K2 (a dual-role phone: VBUS dark, no source caps, the toggling Rp) is read
// first: the page starts the same Identify as Who's attached > Sink and learns when it ends (update()). Anything else
// learns from the last Identify, as before (a sink behind the K2 inline, a device identified a moment ago).
// A device inline behind a charger is asked on that link (learn_inline, after a confirm: the run resets the link twice). With
// no device inline, none alone, VBUS dark and no Identify to learn from, nothing can be asked: the footer says to add a charger.
void TwinPage::learn_row(uint32_t now_ms) {
    const pd::Link &link = ctx_.ui->link();
    const bool inline_link = link.inline_mode() || ctx_.inline_mode;
    const int32_t vbus = ctx_.pm_online ? ctx_.vbus_fast_mv : -1;
    // A dual-role device powering the K2 alone (a phone's own 5 V) is read the same way; a charger never is.
    const bool alone = pd::identify_alone(inline_link, ctx_.pm_online, vbus, fusb302::caps_this_attach(), link.wait_kind()) ||
                       twin_hw::source_is_device();
    const bool dark = vbus >= 0 && vbus < pd::kDetachVbusMv && !pd::active_caps().valid;   // no VBUS and no charger listing
    const twin::LearnPath path = twin::learn_path(alone, inline_link, fusb302::identify_current(), dark);
    if (path != twin::LearnPath::Interrogate) arm_ = Arm::None;   // the device left the link between the two presses
    switch (path) {
    case twin::LearnPath::Identify:
        if (ctx_.ui->identify(now_ms) == Ui::IdResult::Started) {
            learn_wait_ = true;
            learn_wait_until_ = now_ms + kLearnWaitMs;
            note_.clear();
            note_until_ = 0;
            return;
        }
        break;
    case twin::LearnPath::Interrogate: learn_inline(); return;
    case twin::LearnPath::NoPower:
        // A charger asleep behind the plug (steady Rp, VBUS dark, K2 the sink, nothing inline): wake it as `pd attach` does. No Rp: nothing to wake.
        if (!inline_link && twin_hw::can_wake(ctx_.ui->twin_ctx(now_ms)) && ctx_.ui->wake_source()) {
            say(kFooters[kFootAsleep], kDim);
            return;
        }
        say(kFooters[kFootNoPower], kCaution);
        return;
    case twin::LearnPath::LastIdentify: break;
    }
    learn();
}

// OK on Learn with a device inline. Like Prove live, the first press asks without the confirm: a real refusal (a tool running,
// the K2's own contract, the K2 powered from this VBUS) is said at once, "needs the confirm" arms for kConfirmWindowMs.
void TwinPage::learn_inline() {
    const bool confirm = arm_ == Arm::Learn && static_cast<int32_t>(ctx_.now - armed_until_) < 0;
    arm_ = Arm::None;
    switch (twin_hw::inline_start(std::string_view{}, true, confirm, ctx_.ui->twin_ctx(ctx_.now))) {
    case pd::IqRefusal::None:
        iq_wait_ = true;
        note_.clear();
        note_until_ = 0;
        break;
    case pd::IqRefusal::NeedConfirm:
        arm(Arm::Learn);
        break;
    case pd::IqRefusal::Running:
    case pd::IqRefusal::BadSpoof:   // the page never asks for a spoof (shell and host only)
    case pd::IqRefusal::Busy: say(kFooters[2], kCaution); break;
    case pd::IqRefusal::SelfPowered: say(kFooters[kFootIqSelf], kCaution); break;
    case pd::IqRefusal::OwnContract: say(kFooters[kFootIqOwn], kCaution); break;
    case pd::IqRefusal::NoCc:
    case pd::IqRefusal::NotInline: say(kFooters[11], kCaution); break;
    }
}

// OK on "Ask charger again" (a device inline, the charger listed nothing). Same shape as the interrogation: the first OK arms
// (the Hard Reset drops VBUS under the device), a real refusal is said at once, the second OK within kConfirmWindowMs sends the
// one inline Hard Reset (the lab override of `pd reset --inline --confirm`: it makes the charger send its list again, which the
// K2 sniffs). update() then waits for the list.
void TwinPage::renegotiate() {
    const bool confirm = arm_ == Arm::Renego && static_cast<int32_t>(ctx_.now - armed_until_) < 0;
    arm_ = Arm::None;
    const twin_hw::LiveCtx c = ctx_.ui->twin_ctx(ctx_.now);
    if (c.busy || c.owners_busy || running()) {
        say(kFooters[2], kCaution);
        return;
    }
    if (!confirm) {
        arm(Arm::Renego);
        return;
    }
    if (!ctx_.ui->trigger_hard_reset(ctx_.now, true)) {   // the driver refused (no CC): nothing went out
        say(kFooters[kFootResetNot], kCaution);
        return;
    }
    renego_wait_ = true;
    renego_until_ = ctx_.now + kRenegWaitMs;
    note_.clear();
    note_until_ = 0;
}

// Every tick: the wait for the charger's list after the Hard Reset, and whether the "Ask charger again" row shows (a device
// inline behind a charger that listed nothing, and nothing else owns the link). Not inlined: Ui::tick's frame is near its limit.
[[gnu::noinline]] void TwinPage::renego_poll(uint32_t now_ms) {
    if (renego_wait_) {   // the Hard Reset is out: the charger lists again, or it does not
        if (pd::active_caps().valid) {
            renego_wait_ = false;
            say(kFooters[kFootOfferedAgain], kOk);
        } else if (static_cast<int32_t>(now_ms - renego_until_) >= 0) {
            renego_wait_ = false;
            say(kFooters[kFootNoOffer], kCaution);
        }
    }
    const bool renego_ok = (ctx_.ui->link().inline_mode() || ctx_.inline_mode) && !pd::active_caps().valid && !running() &&
                           !learn_wait_ && !iq_wait_;
    if (renego_ok != renego_ok_) {
        renego_ok_ = renego_ok;
        ctx_.rows.invalidate();
    }
}

// The interrogation is over: what it learned (twin_hw::inline_poll learned and saved it), else the device never answered.
void TwinPage::learn_inline_end() {
    iq_wait_ = false;
    const twin_hw::InlineLearn &l = twin_hw::inline_learn();
    // A source that Hard Resets or renegotiates on the first question is the cause to name, not a device that stayed silent.
    const pd::IqWhy why = twin_hw::inline_status().why;
    const int silent = why == pd::IqWhy::SourceResets ? kFootIqResets : why == pd::IqWhy::SourceRestarts ? kFootIqRestarts : 15;
    if (!l.done) {
        say(kFooters[silent], kCaution);
        return;
    }
    if (l.result.how == twin_hw::Learn::NoContract) {   // nothing answered, nothing sniffed
        say(kFooters[silent], kCaution);
        return;
    }
    learned(l.result, twin_hw::inline_status().match == pd::IqMatch::Differs);
}

// The Identify this page started is over (or ran out of time): learn from it, or say the device never answered.
void TwinPage::learn_wait_end() {
    learn_wait_ = false;
    if (fusb302::identify_busy()) fusb302::identify_abort();
    if (fusb302::identify_status().state == pd::IdState::Done && fusb302::identify_current()) learn();
    else say(kFooters[15], kCaution);
}

// OK on Prove live. The first press asks the runner without the confirm: its refusal is the real one (a test running, a device
// inline, no monitor, no charger), and "needs the confirm" arms the cell for kConfirmWindowMs. The second press starts it.
void TwinPage::run_entry(const Entry &e) {
    const std::array<uint8_t, 1> seqs{e.seq};
    const bool confirm = arm_ == Arm::Prove && static_cast<int32_t>(ctx_.now - armed_until_) < 0;
    arm_ = Arm::None;
    // keep_wake: a charger woken for this proof keeps its Rd after the run, so the list stays on screen; leave() gives it back.
    switch (twin_hw::live_start(seqs, confirm, ctx_.ui->twin_ctx(ctx_.now), true)) {
    case live::Refusal::None:
        started_ = true;
        hide_proof_ = false;
        note_.clear();
        note_until_ = 0;
        break;
    case live::Refusal::NeedConfirm:
        arm(Arm::Prove);
        break;
    case live::Refusal::Busy: say(kFooters[2], kCaution); break;
    case live::Refusal::Inline: say(kFooters[3], kCaution); break;
    case live::Refusal::NoMonitor: say(kFooters[4], kCaution); break;
    case live::Refusal::NoSource: say(kFooters[5], kCaution); break;
    case live::Refusal::NoTwins: say(kFooters[6], kCaution); break;
    }
}

void TwinPage::open_detail() {
    const Entry &e = list_[static_cast<std::size_t>(sel_)];
    twin::Twin det{};
    if (!storage::twin_get(e.seq, det)) return;
    detail_ = true;
    det_seq_ = e.seq;
    det_pdos_ = det.num_pdos;
    det_want_mw_ = twin::want_mw(det);
    det_ = det;
    details_ = false;
    act_ = kActProve;   // the page opens on its main action, as before Details came
    first_ = 0;
    arm_ = Arm::None;
    note_.clear();
    note_until_ = 0;
    build_info(det);
    repaint();
}

void TwinPage::close_detail() {
    detail_ = false;
    details_ = false;
    arm_ = Arm::None;
    if (const Entry *e = entry_by_seq(det_seq_)) sel_ = static_cast<int>(e - list_.data());
    sel_ = std::clamp(sel_, 0, list_last());
    ctx_.rows.restart();
    repaint();
}

void TwinPage::delete_twin() {
    arm_ = Arm::None;
    const twin::Err err = storage::twin_remove(det_seq_);
    reload();
    if (err != twin::Err::Ok) {
        say(kFooters[22], kCaution);
        return;
    }
    say(kFooters[17], kOk);
    close_detail();
}

// ---- detail layout ----------------------------------------------------------------------------------------------------------

// The InfoBlock texts of the open twin, two columns under the Source / device header: the charger's offer on the left (its
// fixed span, then its PPS range), the device's wants on the right (its fixed levels, then its PPS range).
// Rows: fixed levels, PPS ranges (only when either side lists one). USB stays off the screen (unreliable); the shell has it.
void TwinPage::build_info(const twin::Twin &det) {
    info_n_ = 0;
    auto add = [&](const StrBuf<24> &l, const StrBuf<24> &r) {
        auto &lv = info_l_[static_cast<std::size_t>(info_n_)];
        auto &rv = info_r_[static_cast<std::size_t>(info_n_)];
        lv.clear();
        rv.clear();
        lv.put(l.view());
        rv.put(r.view());
        info_n_++;
    };
    auto range = [](StrBuf<24> &b, const char *tag, uint32_t lo, uint32_t hi, uint32_t ma) {
        b.fmt<"%s%l-%lV %lA">(tag, lo, hi, ma);
    };
    // Right column, wants: the device's sink PDOs. The range row takes its PPS range, else its first variable or battery one.
    StrBuf<24> wfixed, wpps, fixed, pps;
    pd::Pdo wr{};
    for (std::size_t i = 0; i < det.num_pdos && i < det.pdos.size(); i++) {
        const pd::Pdo p = pd::decode_pdo(det.pdos[i]);
        if (p.type == pd::PdoType::Fixed) {
            if (wfixed.view().size()) wfixed.put_char(' ');
            wfixed.fmt<"%lV">(p.max_mv);
        } else if (wr.type == pd::PdoType::Unknown || (p.type == pd::PdoType::Pps && wr.type != pd::PdoType::Pps)) {
            wr = p;
        }
    }
    if (wr.type != pd::PdoType::Unknown) twin_rows::put_range(wpps, wr, kTwKv.value_chars);
    // Left column, offer: the charger's list now, as this device is offered it.
    const pd::SourceCaps caps = twin_hw::offered(det);
    uint32_t lo = 0, hi = 0, ma = 0, mw = 0, plo = 0, phi = 0, pma = 0, nfixed = 0;
    StrBuf<40> levels;                                       // the fixed voltages, "5 9 15 20V" (V once, on the last)
    for (std::size_t i = 0; caps.valid && !dev_src_ && i < caps.num_pdos && i < caps.pdos.size(); i++) {
        const pd::Pdo &p = caps.pdos[i];
        if (p.type == pd::PdoType::Fixed) {
            lo = lo ? std::min<uint32_t>(lo, p.max_mv) : p.max_mv;
            hi = std::max<uint32_t>(hi, p.max_mv);
            ma = std::max<uint32_t>(ma, p.max_ma);
            mw = std::max<uint32_t>(mw, p.max_mw);
            nfixed++;
            levels.fmt<"%s%l">(levels.view().size() ? K2_R(" ") : K2_R(""), p.max_mv);
        } else if (p.type == pd::PdoType::Pps && static_cast<uint32_t>(p.max_mv - p.min_mv) > phi - plo) {
            plo = p.min_mv, phi = p.max_mv, pma = p.max_ma;
        }
    }
    if (nfixed == 1) {                                       // one level: it and its own current
        fixed.fmt<"%lV %lA">(hi, ma);
    } else if (nfixed > 1) {
        levels.put_char('V');
        // The list when it fits the value box; else a span with the best power. Never the largest current: no
        // single level need carry it, and "5-20V 3A" reads as a PPS range.
        if (levels.view().size() <= kTwKv.value_chars) {   // at most 17 characters: fits the 23 of the buffer
            fixed.put(levels.view());
        } else {
            fixed.fmt<"%l-%lV %wW">(lo, hi, mw);
        }
    }
    if (phi) range(pps, "PPS ", plo, phi, pma);
    if (fixed.view().empty()) fixed.fmt<"none">();    // no charger listing (or a device as the source): dim, never "--"
    if (wfixed.view().empty()) wfixed.fmt<"none">();
    add(fixed, wfixed);
    if (!pps.view().empty() || !wpps.view().empty()) add(pps, wpps);
}

std::string_view TwinPage::empty_word(int line) const {
    if (line != 3) return "none";
    if (have_caps_ && !dev_src_) return K2_PSV("no contract");        // the list's word for Kind::None
    return wake_ok_ && !dev_src_ ? K2_PSV("not offered") : K2_PSV("no charger");   // a charger waiting on the plug is not "no charger"
}

int16_t TwinPage::line_h(int i) const {
    (void)i;
    return kTwKv.pitch;
}

// The action box sits under the last body line; lines scroll off the top (whole lines) until the focused action row fits.
// While a cell is armed or a proof runs, the box is the charger test's START box (y156, 64 px) and the lines above it stay put.
void TwinPage::layout_detail() {
    if (arm_ != Arm::None || running()) {
        first_ = 0;
        box_y_ = kCellY;
        return;
    }
    const int n = line_count();
    for (first_ = 0; first_ < n; first_++) {
        int y = kit::kBodyY;
        for (int i = first_; i < n; i++) y += line_h(i);
        if (y + (act_ + 1) * kit::kRowH + kit::kFocusExtra <= kFooterY) {
            box_y_ = static_cast<int16_t>(y);
            return;
        }
    }
    box_y_ = kit::kBodyY;
}

// One KvTable row of the detail (docs/ui/UI_SYSTEM.md 9.2): Source, Gets, Wants, Limit, then the charger's and the device's
// facts. Painted only when what it says differs from `sig` (what the panel shows there). False: the pass has no room for it.
bool TwinPage::paint_line(int i, int16_t y, uint32_t &sig) {
    const Surface &s = ctx_.content;
    const Entry *e = det_entry();
    const bool have = e && e->have && e->out.kind != twin::Kind::None;
    std::string_view key, v;
    uint16_t ink = kText;
    bool ours = true;
    StrBuf<8> num;
    StrBuf<16> lv;   // the level after line 1's watts, in its unit colours
    switch (i) {
    case 0:   // the twin's name (external data: fitted, never a gate failure)
        key = kTwinWord;
        if (e) v = std::string_view(e->name.data());
        ours = false;
        break;
    case 1: {   // "33W 11V3A": the watts in the prediction's grade ink (present::rating), the level in its unit colours
        const live::Slot &slot = twin_hw::live().slot(e ? e->seq : 0);
        const bool proved = e && !hide_proof_ && slot.verdict == live::Verdict::Granted;
        twin::Outcome o = e ? e->out : twin::Outcome{};
        if (proved) live::to_asked(slot, o);
        // A prediction built from the device's own Request is what it asked for (its contract's power), not what it draws.
        const bool asked = e && e->have && e->out.observed;
        key = proved ? K2_P("Proved") : asked ? K2_P("Asked") : "Gets";
        if (have) num.fmt<"%wW">(o.mw);
        else num.put(empty_word(1));
        v = num.view();
        ink = have ? grade_ink(o) : kDim;
        if (have) lv.fmt<" %lV %lA">(o.mv, o.ma);
        break;
    }
    case 2: {   // what the device wants; no sink PDOs learned: its live draw stands there instead, never "0W"
        ink = e && e->have && det_pdos_ ? grade_ink(e->out) : kText;
        const bool unknown = det_pdos_ == 0;
        if (!unknown) num.fmt<"%wW">(det_want_mw_);
        else if (draw_mw_ == kNoDraw) { num.fmt<"none">(); ink = kDim; }
        else if (draw_mw_ < 10000) num.fmt<"%1W">(static_cast<int32_t>(draw_mw_));
        else num.fmt<"%wW">(draw_mw_);
        key = unknown ? K2_P("Draws") : K2_P("Wants");
        v = num.view();
        break;
    }
    case 3: {   // what limits the contract
        key = K2_P("Limit");
        v = empty_word(3);
        if (have) v = kLimit[static_cast<int>(e->out.limiter) & 3];
        else ink = kDim;
        break;
    }
    default: {   // the AVS order caution (when it applies), the charger's offer rows, then the device's wants rows; "none" (nothing known) is dim
        int k = i - 4;
        if (late_lines()) {
            if (k == 0) {
                key = kNoteKey;
                v = kAvsLate;
                ink = kCaution;
                ours = false;
                break;
            }
            k--;
        }
        const bool dev = k >= info_n_;
        const auto idx = static_cast<std::size_t>(dev ? k - info_n_ : k);
        if (idx >= info_l_.size()) return true;
        v = dev ? info_r_[idx].view() : info_l_[idx].view();
        if (v.empty()) v = "none";
        ink = v == "none" || v.ends_with(" none") ? kDim : kText;
        key = idx ? "" : dev ? K2_P("Device") : K2_P("Charger");
        ours = false;
        break;
    }
    }
    const uint32_t h = mix(mix(mix(mix_u32(ink, 1), key), v), lv.view()) | 1u;
    if (h == sig) return true;
    if (ctx_.budget && !ctx_.budget->admit(s.w * kTwKv.pitch)) return false;
    sig = h;
    kit::kv_row_tail(s, kTwLine, y, key, v, ink, ours, lv.view());
    return true;
}

// The detail body, the box first (it answers the key), then the lines, as many as the pass has room for. A line repaints when what it says changed, the box under the lines when it moved or became another thing
// (the action rows, the armed cell, the proof); between those only the RowList, the drain bar and the proof's VBUS move.
void TwinPage::paint_detail(uint32_t now_ms) {
    layout_detail();
    const Entry *e = det_entry();
    const bool run = running();
    uint32_t sig = mix_u32(static_cast<uint32_t>(first_) | (static_cast<uint32_t>(box_y_) << 8) |
                           (static_cast<uint32_t>(arm_) << 16) | (static_cast<uint32_t>(run) << 20));
    // While a proof runs the lines hold still: the charger's list comes and goes with every re-attach, and the verdict, the list
    // and the notes repaint once, when it ends. Only the box's Step / Asked and VBUS rows move meanwhile.
    if (!run) {
        sig = mix_u32(sig, (static_cast<uint32_t>(hide_proof_) << 1) | static_cast<uint32_t>(wake_ok_));
        sig = mix_u32(sig, gen_ ^ (stamp_ << 1));
        if (e) sig = mix_u32(sig, static_cast<uint32_t>(twin_hw::live().slot(e->seq).verdict) + 1);
        // A twin with no sink PDOs shows the live draw instead of "wants": sampled once a second, in 0.1 W steps, so line 1
        // repaints only when the figure moves.
        if (e && det_pdos_ == 0) {
            if (draw_next_ == 0 || static_cast<int32_t>(now_ms - draw_next_) >= 0) {
                draw_next_ = now_ms + 1000;
                if (draw_next_ == 0) draw_next_ = 1;
                const int32_t p = ctx_.pm.power_mw < 0 ? -ctx_.pm.power_mw : ctx_.pm.power_mw;
                draw_mw_ = ctx_.pm_online ? round::snap_u32(static_cast<uint32_t>(p), 100u) : kNoDraw;
            }
        }
    }
    sig |= 2;   // 0: nothing is on the panel, 1: a part of it
    const Surface &s = ctx_.content;
    if (det_sig_ == 0) {   // the panel holds none of the detail (invalidate): every line and the box paint again
        det_sig_ = 1;
        box_sig_ = 0;
        line_sig_.fill(0);
        gfx_fill(s, 0, kit::kBelowBar, s.w, static_cast<int16_t>(kit::kBodyY - kit::kBelowBar), kBg);
    }
    // The box is cleared and set up again only when it moved or holds another thing: action rows, the armed cell, the proof.
    // (never 0: box_y_ is below the lines)
    const uint32_t box = (static_cast<uint32_t>(box_y_) << 2) | (arm_ != Arm::None ? 2u : static_cast<uint32_t>(run));
    if (box != box_sig_) {
        if (ctx_.budget && !ctx_.budget->admit(s.w * (kFooterY - box_y_), true, true)) return;
        box_sig_ = box;
        cell_.init(s, kCellY, kCellH);
        vbus_sig_ = 0;
        step_sig_ = 0;
        // What the new content leaves of the box is cleared: under the armed cell, around the proof's two rows, under the list.
        int16_t from = static_cast<int16_t>(kCellY + kCellH);
        if (arm_ == Arm::None && run) {
            gfx_fill(s, 0, kCellY, s.w, 4, kBg);
            from = static_cast<int16_t>(kCellY + 4 + 2 * kit::kInfoPitch);
        } else if (arm_ == Arm::None) {
            from = kit::list_end(box_y_);
            ctx_.rows.init(s, box_y_, &TwinPage::row_fn, this);
            ctx_.rows.restart();
            ctx_.rows.invalidate();
        }
        gfx_fill(s, 0, from, s.w, static_cast<int16_t>(kFooterY - from), kBg);
    }
    if (arm_ != Arm::None) {
        pg::draw_countdown(cell_, arm_ == Arm::Prove ? K2_PSV("PROVE?") : arm_ == Arm::Delete ? K2_PSV("DELETE?") : arm_ == Arm::Learn ? K2_PSV("LEARN?") : K2_PSV("RESET?"),
                           armed_until_, now_ms);
    } else if (run) {
        if (vbus_sig_ == 0 || static_cast<int32_t>(now_ms - vbus_next_) >= 0) {
            StrBuf<12> v;
            pg::put_unit_or_dash(v, ctx_.pm_online && ctx_.vbus_fast_mv >= 0, ctx_.vbus_fast_mv, 2, 'V');
            // "Step: waking the charger" until it lists, then "Asked: 11V 3A"; the row repaints only when its text changes.
            const bool waking = twin_hw::live().waking();   // Rd is on, the charger has not listed yet: nothing is asked of it
            StrBuf<24> asked;
            asked.put_char(waking ? 'w' : 'a');
            if (waking) {
                asked.put(kFooters[kFootWaking]);
            } else if (e && e->have) {
                asked.fmt<"%lV %lA">(e->out.mv, e->out.ma);
            }
            static constexpr kit::KvLayout kInfoKv{0, kit::kInfoPitch, kit::kInfoTagX, nullptr, nullptr, kit::kInfoValueX, 21, Align::Left, true};
            const uint32_t ss = pg::mix_str(asked.view()) | 1u;
            const auto room = [&] { return !ctx_.budget || ctx_.budget->admit(s.w * kit::kInfoPitch, true, true); };
            if (ss != step_sig_) {
                if (!room()) return;
                kit::kv_row(s, kInfoKv, static_cast<int16_t>(kCellY + 4), waking ? "Step" : K2_PSV("Asked"), asked.view().substr(1), kText);
                step_sig_ = ss;
            }
            const uint32_t vs = pg::mix_str(v.view()) | 1u;
            if (vs != vbus_sig_ && !room()) return;
            if (vs != vbus_sig_) kit::kv_row(s, kInfoKv, static_cast<int16_t>(kCellY + 24), "VBUS", v.view(), kVolt);
            vbus_sig_ = vs;
            vbus_next_ = now_ms + 250;   // at most 4 updates a second
        }
    } else {
        ctx_.rows.set_count(kActions);
        ctx_.rows.select(act_);
        ctx_.rows.draw(now_ms, ctx_.budget);
    }
    if (sig != det_sig_ || (!run && e && det_pdos_ == 0 && draw_mw_ != draw_sig_mw_)) {
        int16_t y = kit::kBodyY;
        std::size_t at = 0;
        for (int i = first_; i < line_count() && at < line_sig_.size(); i++, at++) {
            const int16_t h = line_h(i);
            if (y + h > box_y_) break;
            if (!paint_line(i, y, line_sig_[at])) return;   // the next pass goes on from here
            y = static_cast<int16_t>(y + h);
        }
        for (; at < line_sig_.size(); at++) line_sig_[at] = 0;
        gfx_fill(s, 0, y, s.w, static_cast<int16_t>(box_y_ - y), kBg);   // (black over black stays off the wire)
        det_sig_ = sig;
        draw_sig_mw_ = draw_mw_;
    }
}

bool TwinPage::on_event(Event e) {
    if (e.press != Press::Short) return false;
    switch (e.button) {
    case Button::Back:
        if (details_) {
            show_details(false);
            return true;
        }
        if (learn_wait_) {                            // stop the read; nothing is learned
            learn_wait_ = false;
            fusb302::identify_abort();
            say(kFooters[1], kDim);
            update(ctx_.now);
            return true;
        }
        if (iq_wait_) {                               // stop the interrogation; its final reset still goes out, nothing is learned
            iq_wait_ = false;
            twin_hw::inline_cancel();
            say(kFooters[kFootIqStop], kDim);
            update(ctx_.now);
            return true;
        }
        if (running()) {
            const bool was_waking = twin_hw::live().waking();   // cancelled before the list came: the charger's Rd goes back at once
            ctx_.ui->cancel_twin();
            say(kFooters[was_waking ? kFootWakeStop : 1], kDim);
            update(ctx_.now);
            return true;
        }
        if (arm_ != Arm::None) {                      // BACK disarms
            arm_ = Arm::None;
            update(ctx_.now);
            return true;
        }
        if (detail_) {
            close_detail();
            return true;
        }
        return false;                                 // the list, idle: the Ui pops the page
    case Button::Plus:
    case Button::Minus:
        if (details_) {
            const int was = dfirst_;
            dfirst_ = std::clamp(dfirst_ + (e.button == Button::Plus ? 1 : -1), 0, dmax_);
            if (dfirst_ == was) return true;
            if (std::min(was, dfirst_) < dgrid_n_) {
                const int16_t prev_drows_y = drows_y_;
                layout_details();
                if (drows_y_ < kFooterY && drows_y_ != prev_drows_y) {
                    const int16_t end = kit::list_end(drows_y_);
                    if (end < kFooterY) gfx_fill(ctx_.content, 0, end, ctx_.content.w, static_cast<int16_t>(kFooterY - end), kBg);
                }
            } else {
                ctx_.rows.raw().set_offset(dfirst_ - dgrid_n_);   // the rows alone scroll
            }
            update(ctx_.now);
            return true;
        }
        if (running() || learn_wait_ || iq_wait_) return true;
        arm_ = Arm::None;                             // a cursor move disarms
        if (detail_) act_ = std::clamp(act_ + (e.button == Button::Plus ? 1 : -1), 0, kActions - 1);
        else sel_ = std::clamp(sel_ + (e.button == Button::Plus ? 1 : -1), 0, list_last());
        update(ctx_.now);
        return true;
    case Button::Ok:
        if (details_ || running() || learn_wait_ || iq_wait_ || renego_wait_) return true;
        if (!detail_) {
            if (sel_ > n_) renegotiate();
            else if (sel_ == n_) learn_row(ctx_.now);
            else open_detail();
        } else if (arm_ == Arm::Delete) {
            if (static_cast<int32_t>(ctx_.now - armed_until_) < 0) {
                delete_twin();
                return true;
            }
            arm_ = Arm::None;
        } else if (act_ == kActDetails) {
            show_details(true);
            return true;
        } else if (act_ == kActProve) {
            if (const Entry *d = det_entry()) run_entry(*d);
        } else if (act_ == kActCompat) {
            if (const Entry *d = det_entry()) ctx_.ui->open_compat(Ui::CompatSeed::sink(d->seq), ctx_.now);
            return true;
        } else if (act_ == kActLearn) {
            learn_row(ctx_.now);
        } else {
            arm(Arm::Delete);
        }
        update(ctx_.now);
        return true;
    }
    return false;
}

Strip TwinPage::labels() const {
    if (details_) return list_strip(base_labels(), dfirst_, dmax_ + 1);   // OK blank: nothing to act on
    Strip l = list_strip(base_labels(), detail_ ? act_ : sel_, detail_ ? kActions : list_last() + 1);
    sl::Id ok = sl::None;
    if (running() || learn_wait_ || iq_wait_) {
        l[Button::Back] = sl::Stop;
    } else if (arm_ != Arm::None) {
        ok = sl::Confirm;
    } else if (!detail_) {
        ok = sel_ > n_ ? sl::Ask : sel_ == n_ ? sl::Learn : sl::Open;
    } else {
        ok = (act_ == kActDetails || act_ == kActCompat) ? sl::Open : act_ == kActProve ? sl::Run : act_ == kActLearn ? sl::Learn : sl::Delete;
    }
    l[Button::Ok] = ok;
    return l;
}

void TwinPage::update(uint32_t now_ms) {
    title_badge(false);
    if (note_until_ && static_cast<int32_t>(now_ms - note_until_) >= 0) {
        note_until_ = 0;
        note_.clear();
    }
    if (arm_ != Arm::None && static_cast<int32_t>(now_ms - armed_until_) >= 0) arm_ = Arm::None;   // the confirm window ran out
    if (started_ && !running()) {
        started_ = false;
        if (twin_hw::live().reason() == live::Reason::NoOffer) say(kFooters[kFootNoOffer], kCaution);   // the woken charger never listed
    }
    const bool wake_ok = twin_hw::can_wake(ctx_.ui->twin_ctx(now_ms));
    // A charger waits on the plug (or left): the lines, notes and footers that say so repaint by what they hold.
    if (wake_ok != wake_ok_ && !running()) {   // (held while a proof runs: every re-attach flips it)
        wake_ok_ = wake_ok;
    }
    if (learn_wait_ && (!fusb302::identify_busy() || static_cast<int32_t>(now_ms - learn_wait_until_) >= 0)) learn_wait_end();
    if (iq_wait_ && !twin_hw::inline_running()) learn_inline_end();   // the sequencer bounds its own time (pd::kIqTotalMs)
    renego_poll(now_ms);
    // The verdicts hold on the attach the run ended on. The prediction moves there too (the run ends on the tick the source's claim is
    // back, and a charger may add offers later), so the stamp alone does not say another charger.
    if (running()) {
        hide_proof_ = false;
        proof_session_ = 0;
    } else if (proof_session_ == 0) {
        proof_session_ = fusb302::session();
    }
    if (!loaded_ || gen_ != storage::generation() || stamp_ != twin_hw::predict_stamp()) {
        const bool charger_changed = loaded_ && stamp_ != twin_hw::predict_stamp();
        reload();
        if (charger_changed && !running() && fusb302::session() != proof_session_) hide_proof_ = true;   // another list on another attach
    }
    // The rows predict from the charger's list: the driver drops a contract nobody uses after 30 s, and the list with it.
    if (have_caps_ && !dev_src_) fusb302::sink_in_use();
    if (detail_ && !det_entry()) {                   // the open twin left the library (the shell deleted it)
        close_detail();
        return;
    }
    // The floating pill draws over its own last one; only when it goes does the page under it come back (Ui::restore_pills).
    compose_footer();
    const bool has_toast = foot_tone_ != FooterTone::Info && !foot_text_.view().empty();
    bool foot_changed = false;
    {
        uint32_t sg = mix_u32(static_cast<uint32_t>(foot_tone_) * 31u + 1u);
        sg = mix(sg, foot_text_.view());
        foot_changed = !foot_.valid || foot_.needs(sg);
        foot_.sig = sg;
        foot_.valid = true;
    }
    if (toast_drawn_ && !has_toast) {
        lcd::pill_hold.drop(false, lcd::Pill::Status);
        toast_drawn_ = false;
    }
    if (details_) {
        if (det_sig_ == 0) {   // opened, scrolled or reloaded: lay out again over a clean body
            pg::clear_body(ctx_.content, kit::kBelowBar);
            layout_details();
            det_sig_ = 1;
        }
        if (dfirst_ < dgrid_n_) dgrid_.draw();
        if (drows_y_ < kFooterY) ctx_.rows.draw(now_ms, ctx_.budget);
    } else if (detail_) {
        paint_detail(now_ms);
    } else {
        sel_ = std::clamp(sel_, 0, list_last());
        ctx_.rows.set_count(rows());
        ctx_.rows.select(sel_);
        ctx_.rows.draw(now_ms, ctx_.budget);
    }
    if (has_toast && (!toast_drawn_ || foot_changed)) {
        draw_toast(ctx_.content, foot_tone_, foot_text_.view());
        toast_drawn_ = true;
    }
}

}  // namespace k2
