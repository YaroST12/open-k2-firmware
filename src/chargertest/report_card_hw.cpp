// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Report card store bound to the real volume, see k2/chargertest/report_card_hw.hpp.
#include "k2/core/log.hpp"
#include "k2/chargertest/report_card_hw.hpp"

#include <array>

#include "k2/drivers/fs_flash.hpp"
#include "k2/chargertest/session_store.hpp"
#include "k2/core/scratch.hpp"
#include "k2/drivers/systick.hpp"
#include "k2/core/version.hpp"
#include "k2/core/strpack.hpp"
#include "k2/core/change_events.hpp"

namespace k2::report_card::hw {
namespace {
static_assert(kWork <= scratch::kSize, "the card store's work area is in the scratch arena");
std::span<std::uint8_t> arena() { return {scratch::arena(), kWork}; }
Store g_store(fs::instance(), arena);
// The module state in one object (one literal-pool base per function); zero-initialised and constinit, so it stays in .bss.
struct ModuleState {
    bool ready = false;
    bool full = false;   // a merge refused for room: no retry (and no log line) each pass until the volume frees
    WriterLock lock;   // the stepped write under way (Scope)
    std::uint32_t gen = 0;
};
constinit ModuleState g_st;
bool g_quiet = true;   // the main loop's last may_write: a rename or delete waits for it (no database write mid-run)
void bumped(std::uint8_t what = events::kCards) {   // a card write: the generation the pages cache on, the host's change event
    ++g_st.gen;
    events::mark(what);
}
[[gnu::noinline]] Err written(Err e, std::uint8_t what = events::kCards) {
    if (e == Err::Ok) bumped(what);
    else K2LOG("[CARD] write refused: %d\n", int(e));
    return e;
}
// A write while another owner's stepped write is under way: it waits (answers as for a held arena), or drops it when it went stale.
bool locked_out() {
    const std::uint32_t now = systick::millis();
    switch (g_st.lock.gate(g_store.busy(), now)) {
    case WriterLock::Gate::Open: return false;
    case WriterLock::Gate::Wait: return true;
    case WriterLock::Gate::Drop: break;
    }
    K2LOG("[CARD] stepped write of owner %u dropped: no step for %u ms\n", unsigned(g_st.lock.owner()), unsigned(g_st.lock.idle_ms(now)));
    g_store.abandon();
    g_st.lock.dropped();
    return false;
}
// Every call leases the arena; one that finds it held (a ripple stream between two loop passes) reads as no card. A write also
// waits for another owner's stepped write (K2_CARD_WRITE); a read does not (it sees the committed files).
#define K2_CARD_LEASE(tag, busy)        \
    if (scratch::held()) return busy;   \
    const scratch::Lease lease(tag)
#define K2_CARD_WRITE(tag, busy)                        \
    if (scratch::held() || locked_out()) return busy;   \
    const scratch::Lease lease(tag)
}  // namespace

Scope::Scope(Owner o) {
    g_st.lock.enter(o);
    g_store.stepped(true);
}
Scope::~Scope() {
    g_store.stepped(false);
    g_st.lock.leave(g_store.busy(), systick::millis());
}
bool busy() { return g_store.busy(); }
void abandon(Owner o) {
    if (!g_store.busy() || (o != Owner::None && g_st.lock.owner() != o)) return;
    K2LOG("[CARD] stepped write of owner %u dropped\n", unsigned(g_st.lock.owner()));
    g_store.abandon();
    g_st.lock.dropped();
}

std::span<std::uint8_t> work() { return arena(); }
Store& store() { return g_store; }
bool ready() { return g_st.ready; }
bool full() { return g_st.full; }

void open(bool ready) {
    g_st.ready = ready;
    g_store.invalidate();
    if (!ready) return;
    K2_CARD_LEASE(K2_P("card.open"), );
    if (g_store.staged()) K2LOG("[CARD] boot merge of a staged card -> %d\n", int(g_store.merge()));
}

bool poll(bool may_write, bool pass_taken) {
    g_quiet = may_write;
    g_st.lock.pass(may_write, systick::millis());
    if (!may_write || pass_taken || !g_st.ready) return false;
    if (g_st.full && !fs::instance().keeps_floor()) return false;
    const Scope scope(Owner::Merge);   // first: past the merge's own lock
    K2_CARD_WRITE(K2_P("card.merge"), false);
    if (g_store.tag_pending()) {   // the last save's list tag: its own pass, one flash write
        const Err t = g_store.flush_tag();
        if (t == Err::Again) return true;   // one flash step a pass
        K2LOG("[CARD] tagged the run's list -> %d\n", int(t));
        if (t == Err::Ok) bumped();
        return true;
    }
    if (!g_store.staged()) { g_st.full = false; return false; }
    const Err e = g_store.merge_step();   // one flash write a pass: the card, its steps, the run file
    if (e == Err::Again) return true;     // one flash step a pass
    g_st.full = e == Err::Full;
    if (e == Err::Ok && g_store.merging()) return true;
    K2LOG("[CARD] merged the run's card -> %d\n", int(e));
    if (e == Err::Ok) bumped();
    return true;
}

std::size_t list(std::span<Card> out) {
    K2_CARD_LEASE(K2_P("card.list"), 0);
    return g_store.list(out);
}
std::size_t numbers(std::span<std::uint16_t> out) {
    K2_CARD_LEASE(K2_P("card.numbers"), 0);
    return g_store.numbers(out);
}
std::size_t numbers_with_lists(std::span<std::uint16_t> out, std::uint64_t& multi) {
    K2_CARD_LEASE(K2_P("card.lists"), 0);
    return g_store.numbers_with_lists(out, &multi);
}
std::size_t all_numbers(std::span<std::uint16_t> out) {
    K2_CARD_LEASE(K2_P("card.all"), 0);
    return g_store.all_numbers(out);
}
bool list_of(std::uint16_t card_no, std::uint32_t& sid, ListTag& t) {
    K2_CARD_LEASE(K2_P("card.listof"), false);
    return g_store.list_of(card_no, sid, t);
}
std::size_t group(std::uint16_t card_no, std::span<std::uint16_t> out) {
    K2_CARD_LEASE(K2_P("card.group"), 0);
    return g_store.group(card_no, out);
}
bool last_list(std::uint32_t sid, std::uint8_t cls, ListTag& t) {
    K2_CARD_LEASE(K2_P("card.lastlist"), false);
    return g_store.last_list(sid, cls, t);
}
std::uint16_t entry_for(const Identity& id) {
    K2_CARD_LEASE(K2_P("card.entry"), 0);
    return g_store.entry_for(id);
}
[[gnu::noinline]] bool load_caps(std::uint16_t card_no, pd::SourceCaps& out, std::uint16_t& pdp_w) {
    out = pd::SourceCaps{};
    pdp_w = 0;
    K2_CARD_LEASE(K2_P("card.caps"), false);
    std::uint32_t sid = 0;
    ListTag tag;
    if (!g_store.list_of(card_no, sid, tag) || tag.n == 0) return false;
    Card card;
    const bool have_card = g_store.get(card_no, card);
    if (tag.clamped && have_card) unclamp_v1(tag, card);
    to_source_caps(tag, out, have_card ? card.spec_rev : 2);
    pdp_w = have_card && card.id.pdp_w != 0 ? std::uint16_t(card.id.pdp_w) : tag.w;
    return out.valid;
}
std::uint32_t generation() { return g_st.gen; }
bool find(std::uint32_t fp, Card& c) {
    K2_CARD_LEASE(K2_P("card.find"), false);
    return g_store.find(fp, c);
}
bool get(std::uint16_t card_no, Card& c) {
    K2_CARD_LEASE(K2_P("card.get"), false);
    return g_store.get(card_no, c);
}
std::span<const std::uint8_t> ext(std::uint16_t card_no) {
    if (!scratch::held()) {   // the block lives in the caller's lease: without one it would outlive the arena's contract
        K2LOG("[CARD] Deep block read refused: no scratch lease held\n");
        return {};
    }
    return g_store.ext(card_no, {scratch::arena() + kExtOff, deep::kMaxBlob});
}
std::span<const std::uint8_t> steps_blob(std::uint16_t card_no, std::span<std::uint8_t> buf) {
    K2_CARD_LEASE(K2_P("card.sblob"), {});
    return g_store.steps_blob(card_no, buf);
}
std::size_t steps(std::uint16_t card_no, std::span<ct::Step> out, ct::DeepChecks* deep) {
    K2_CARD_LEASE(K2_P("card.steps"), 0);
    return g_store.steps(card_no, out, deep);
}
Err steps_chunk(std::uint16_t card_no, std::uint8_t chunk, std::size_t chunk_sz, std::span<std::uint8_t> out, std::size_t& n_out) {
    n_out = 0;
    K2_CARD_LEASE(K2_P("card.schunk"), Err::Busy);
    return g_store.steps_chunk(card_no, chunk, chunk_sz, out, n_out);
}
Err deep_chunk(std::uint16_t card_no, std::uint8_t chunk, std::size_t chunk_sz, std::span<std::uint8_t> out, std::size_t& n_out) {
    n_out = 0;
    K2_CARD_LEASE(K2_P("card.dchunk"), Err::Busy);
    return g_store.deep_chunk(card_no, chunk, chunk_sz, out, n_out);
}
[[gnu::noinline]] Err put(Card& c, Card& prev, bool& had, std::span<const std::uint8_t> blk, std::span<const ct::Step> steps_list,
                          std::span<const std::uint8_t> prov, std::uint8_t dropped, const ct::DeepChecks* deep) {   // the caller owns the previous Card: no second one on this stack
    if (g_st.ready && (scratch::held() || locked_out())) return Err::Busy;   // the caller keeps the card and retries on its next pass (no log per try)
    Err e = Err::Flash;
    if (g_st.ready) {
        const scratch::Lease lease(K2_R("card.put"));
        e = g_store.stage(c, prev, had, blk, steps_list, prov, dropped, deep);
    }
    K2LOG("[CARD] save #%u fp=%08x runs=%u times=%u -> %d\n", unsigned(c.card_no), unsigned(c.id.fp), unsigned(c.runs), unsigned(c.times), int(e));
    return written(e);
}
Err put(Card& c) {
    Card prev;
    bool had = false;
    return put(c, prev, had);
}
Err put_spec(Card& seed, std::span<const std::uint8_t> blob) {
    if (!g_st.ready || !g_quiet) return written(Err::Flash);
    K2_CARD_WRITE(K2_P("card.spec"), Err::Busy);
    const Err e = g_store.put_spec(seed, blob);
    K2LOG("[CARD] spec section fp=%08x -> %d\n", unsigned(seed.id.fp), int(e));
    return written(e, events::kCards | events::kPdSpec);
}
Err put_spec_fill(Card& seed, SpecFill fill, void* ctx) {
    if (!g_st.ready || !g_quiet) return written(Err::Flash);
    K2_CARD_WRITE(K2_P("card.spec"), Err::Busy);
    const Err e = g_store.put_spec(seed, fill, ctx);
    K2LOG("[CARD] spec section fp=%08x -> %d\n", unsigned(seed.id.fp), int(e));
    return written(e, events::kCards | events::kPdSpec);
}
Err spec_card(Card& seed, bool& wrote) {
    wrote = false;
    if (!g_st.ready || !g_quiet) return written(Err::Flash);
    K2_CARD_WRITE(K2_P("card.spec"), Err::Busy);
    const Err e = g_store.spec_card(seed, wrote);
    if (e == Err::Again) return e;
    if (wrote) bumped();   // a new card, or the last save's tag first
    return e;
}
Err spec_section(std::uint16_t card_no, SpecFill fill, void* ctx) {
    if (!g_st.ready || !g_quiet) return written(Err::Flash);
    K2_CARD_WRITE(K2_P("card.spec"), Err::Busy);
    const Err e = g_store.spec_section(card_no, fill, ctx);
    if (e == Err::Again) return e;
    K2LOG("[CARD] spec section card=%u -> %d\n", unsigned(card_no), int(e));
    return written(e, events::kCards | events::kPdSpec);
}
Err trim_step(std::uint16_t keep) {
    if (!g_st.ready || !g_quiet) return Err::Flash;
    K2_CARD_WRITE(K2_P("card.trim"), Err::Busy);
    if (!g_store.trim_step(keep)) return Err::NotFound;
    if (g_store.busy()) return Err::Ok;   // the cap's write goes on next call
    bumped(events::kCards | events::kPdSpec);
    return Err::Ok;
}
bool prov_of(std::uint16_t card_no, std::span<std::uint8_t, kSideProv> out, bool spec) {
    K2_CARD_LEASE(K2_P("card.prov"), false);
    return spec ? g_store.spec_prov(card_no, out) : g_store.prov_of(card_no, out);
}
bool ident_of(std::uint16_t card_no, std::span<std::uint8_t, kSideIdent> out) {
    K2_CARD_LEASE(K2_P("card.ident"), false);
    return g_store.ident_of(card_no, out);
}
bool writable() { return g_st.ready && g_quiet && !scratch::held() && !locked_out(); }
bool has_spec(std::uint16_t card_no) {
    K2_CARD_LEASE(K2_P("card.hspec"), false);
    return g_store.has_spec(card_no);
}
bool each_row(RowVisit v, void* ctx) {
    K2_CARD_LEASE(K2_P("card.rows"), false);
    g_store.each_row(v, ctx);
    return true;
}
bool last_ct(const Identity& id, std::uint16_t& card_no) {
    K2_CARD_LEASE(K2_P("card.lct"), false);
    card_no = g_store.last_ct(id);
    return true;
}
bool last_spec(std::uint16_t& card_no) {
    K2_CARD_LEASE(K2_P("card.lspec"), false);
    card_no = g_store.last_spec();
    return true;
}
Err put_run(std::uint16_t card_no, std::size_t total, fs::Fs::Fill fill, void* ctx, bool trim) {
    if (!g_st.ready || !g_quiet) return written(Err::Flash);
    K2_CARD_WRITE(K2_P("card.run"), Err::Busy);
    const Err e = g_store.put_run(card_no, total, fill, ctx, trim);
    if (e == Err::Again) return e;
    K2LOG("[CARD] spec run no=%u bytes=%u -> %d\n", unsigned(card_no), unsigned(total), int(e));
    return written(e, events::kCards | events::kPdSpec);
}
std::size_t run_size(std::uint16_t card_no) { return g_st.ready ? g_store.run_size(card_no) : 0; }
std::size_t run_read(std::uint16_t card_no, std::size_t off, std::span<std::uint8_t> out) {
    return g_st.ready ? g_store.run_read(card_no, off, out) : 0;
}
bool run_seen(std::uint16_t card_no, RunSeen& out) { return g_st.ready && g_store.run_seen(card_no, out); }
bool spec_families(std::uint16_t card_no, std::uint16_t& families) {
    if (!g_st.ready) return false;
    K2_CARD_LEASE(K2_P("card.sfam"), false);
    families = g_store.spec_families(card_no);
    return true;
}
bool card_of(const Identity& id, std::uint16_t& card_no) {
    if (!g_st.ready) return false;
    K2_CARD_LEASE(K2_P("card.of"), false);
    card_no = g_store.card_of(id);
    return true;
}
bool last_run(std::uint16_t& card_no) {
    K2_CARD_LEASE(K2_P("card.lrun"), false);
    card_no = g_store.last_run();
    return true;
}
Err bump_run(std::uint16_t card_no, RunSeen& out) {
    if (!g_st.ready || !g_quiet) return written(Err::Flash);
    K2_CARD_WRITE(K2_P("card.seen"), Err::Busy);
    const Context cx = context();
    const Err e = g_store.bump_run(card_no, std::uint16_t(cx.boots), cx.uptime_s, out);
    K2LOG("[CARD] spec run no=%u seen=%u -> %d\n", unsigned(card_no), unsigned(out.times), int(e));
    return written(e, events::kCards | events::kPdSpec);
}
std::size_t spec_blob(std::uint16_t card_no, std::span<std::uint8_t> buf) {
    K2_CARD_LEASE(K2_P("card.sspec"), 0);
    return g_store.spec_blob(card_no, buf).size();
}
Err rename(std::uint16_t card_no, std::string_view name) {
    if (!g_st.ready || !g_quiet) return written(Err::Flash);
    K2_CARD_WRITE(K2_P("card.rename"), written(Err::Flash));
    return written(g_store.rename(card_no, name));
}
Err remove(std::uint16_t card_no) {
    if (!g_st.ready || !g_quiet) return written(Err::Flash);
    K2_CARD_WRITE(K2_P("card.remove"), written(Err::Flash));
    return written(g_store.remove(card_no));
}
Err set_id(std::uint16_t card_no, std::uint16_t vid, std::uint16_t pid) {
    if (!g_st.ready || !g_quiet) return written(Err::Flash);
    K2_CARD_WRITE(K2_P("card.set_id"), written(Err::Flash));
    return written(g_store.set_id(card_no, vid, pid));
}
Err merge_into(std::uint16_t src, std::uint16_t dst) {
    if (!g_st.ready || !g_quiet) return written(Err::Busy);
    K2_CARD_WRITE(K2_P("card.merge"), written(Err::Busy));
    const Err e = g_store.merge_into(src, dst);
    K2LOG("[CARD] merge %u into %u -> %d\n", unsigned(src), unsigned(dst), int(e));
    return written(e);
}
Info info() {
    Info i;
    K2_CARD_LEASE(K2_P("card.info"), i);
    i.cards = std::uint16_t(g_store.count());
    i.staged = g_store.staged();
    i.blocks = std::uint16_t(g_store.db().blocks());
    return i;
}
Context context() {
    Context c;
    c.fw = fw_hash(kGitHash);
    c.boots = session::boots();
    c.uptime_s = systick::millis() / 1000;
    return c;
}

}  // namespace k2::report_card::hw
