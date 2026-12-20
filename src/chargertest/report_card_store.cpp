// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/chargertest/report_card_store.hpp"

#include "k2/core/log.hpp"

namespace k2::report_card {

namespace {
Err err_of(packstore::Err e) {
    return e == packstore::Err::Ok ? Err::Ok : e == packstore::Err::NotFound ? Err::NotFound : e == packstore::Err::Again ? Err::Again
           : e == packstore::Err::Full || e == packstore::Err::Floor ? Err::Full : Err::Flash;
}
// The card of a record (stamp, framed card): its payload starts after the stamp and the 4 byte record header.
std::span<const std::uint8_t> payload(std::span<const std::uint8_t> rec) { return rec.subspan(8, kPayload); }
// "/rc/xxxx.psc" (the run; seen: "/rc/xxxx.pss", its seen record): the card number as four lower-case hex digits.
std::array<char, kRunPathLen> run_path(std::uint16_t no, bool seen = false) {
    constexpr char kHex[] = "0123456789abcdef";   // k2-plain: digits
    std::array<char, kRunPathLen> p{'/', 'r', 'c', '/', 0, 0, 0, 0, '.', 'p', 's', seen ? 's' : 'c', 0};
    for (std::size_t i = 0; i < 4; ++i) p[4 + i] = kHex[(no >> (12 - 4 * i)) & 0xF];
    return p;
}
// "xxxx.psc" / "xxxx.pss" (seen) -> card number; false for any other name.
bool run_name(const char* s, std::uint16_t& no, bool& seen) {
    unsigned v = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        const char c = s[i];
        const unsigned d = c >= '0' && c <= '9' ? unsigned(c - '0') : c >= 'a' && c <= 'f' ? unsigned(c - 'a' + 10) : 16u;
        if (d > 15) return false;
        v = v << 4 | d;
    }
    seen = std::memcmp(s + 4, ".pss", 5) == 0;
    if (!seen && std::memcmp(s + 4, ".psc", 5) != 0) return false;
    no = std::uint16_t(v);
    return true;
}
}  // namespace

std::size_t Store::list(std::span<Card> out) const {
    ensure();
    const Order o = order();
    std::size_t n = 0;
    for (unsigned i = 0; i < o.n && n < out.size(); ++i)
        if (load(idx_[o.at[i]], out[n])) ++n;
    return n;
}

std::size_t Store::numbers(std::span<std::uint16_t> out) const {
    ensure();
    const Order o = order();
    std::size_t n = 0;
    for (unsigned i = 0; i < o.n && n < out.size(); ++i) out[n++] = idx_[o.at[i]].card_no;
    return n;
}

std::size_t Store::numbers_with_lists(std::span<std::uint16_t> out, std::uint64_t* multi) const {
    ensure();
    static_assert(kMaxCards <= 64, "one bit per row");
    const Order o = order();
    std::size_t n = 0;
    if (multi) *multi = 0;
    for (unsigned i = 0; i < o.n && n < out.size(); ++i) {
        const Ent& lead = idx_[o.at[i]];
        const std::size_t first = n;
        out[n++] = lead.card_no;
        if (lead.sid != 0) {
            for (unsigned k = 0; k < n_ && n < out.size(); ++k) {
                if (k == o.at[i] || idx_[k].sid != lead.sid) continue;
                std::size_t j = n++;   // newest first behind the lead
                for (; j > first + 1 && idx_[by_no(out[j - 1])].stamp < idx_[k].stamp; --j) out[j] = out[j - 1];
                out[j] = idx_[k].card_no;
            }
        }
        if (multi && n - first > 1)
            for (std::size_t r = first; r < n; ++r) *multi |= std::uint64_t(1) << r;
    }
    return n;
}

bool Store::find(std::uint32_t fp, Card& c) const {
    ensure();
    const int i = by_fp(fp);
    return i >= 0 && load(idx_[unsigned(i)], c);
}

bool Store::get(std::uint16_t card_no, Card& c) const {
    ensure();
    const int i = by_no(card_no);
    return i >= 0 && load(idx_[unsigned(i)], c);
}

std::size_t Store::count() const {
    ensure();
    return n_;
}

std::size_t Store::all_numbers(std::span<std::uint16_t> out) const {
    ensure();
    std::array<std::uint8_t, kMaxCards + 1> at;
    unsigned m = 0;
    for (unsigned i = 0; i < n_; ++i) {
        unsigned j = m++;
        for (; j > 0 && idx_[at[j - 1]].stamp < idx_[i].stamp; --j) at[j] = at[j - 1];
        at[j] = std::uint8_t(i);
    }
    std::size_t n = 0;
    for (unsigned k = 0; k < m && n < out.size(); ++k) out[n++] = idx_[at[k]].card_no;
    return n;
}

bool Store::list_of(std::uint16_t card_no, std::uint32_t& sid, ListTag& t) const {
    ensure();
    const int i = by_no(card_no);
    if (i < 0 || idx_[unsigned(i)].staged) return false;
    if (tag_pending_ && tag_no_ == card_no && tag_.n != 0 && (tag_sid_ != 0 || idx_[unsigned(i)].sid == 0)) { sid = tag_sid_; t = tag_; return true; }   // staged, not written yet
    std::size_t n = 0;
    std::uint32_t fp = 0;
    // sid 0: the list of a charger with no stable id (untagged); a provenance-only sidecar holds none
    if (!(db_.get(std::uint16_t(card_no | kSideKeyBit), steps_buf(), n, pack_work()) == packstore::Err::Ok &&
          side_decode(steps_buf().first(n), fp, sid, t) && fp == idx_[unsigned(i)].fp && t.n != 0))
        return false;
    if (sid == 0) sid = idx_[unsigned(i)].sid;   // a PID 0 charger's id, made from the list by ensure()
    return true;
}

bool Store::prov_of(std::uint16_t card_no, std::span<std::uint8_t, kSideProv> out) const {
    ensure();
    const int i = by_no(card_no);
    if (i < 0) return false;
    if (prov_on_ && tag_no_ == card_no) { std::copy_n(prov_.begin(), kSideProv, out.begin()); return true; }   // not written yet
    if (idx_[unsigned(i)].staged) return false;
    std::size_t n = 0;
    if (db_.get(std::uint16_t(card_no | kSideKeyBit), steps_buf(), n, pack_work()) != packstore::Err::Ok) return false;
    const auto p = side_prov(steps_buf().first(n), idx_[unsigned(i)].fp);
    if (p.empty()) return false;
    std::copy(p.begin(), p.end(), out.begin());
    return true;
}

bool Store::ident_of(std::uint16_t card_no, std::span<std::uint8_t, kSideIdent> out) const {
    ensure();
    const int i = by_no(card_no);
    if (i < 0) return false;
    if (prov_on_ && tag_no_ == card_no && prov_n_ == kSideTail) { std::copy_n(prov_.begin() + kSideProv, kSideIdent, out.begin()); return true; }
    if (idx_[unsigned(i)].staged) return false;
    std::size_t n = 0;
    if (db_.get(std::uint16_t(card_no | kSideKeyBit), steps_buf(), n, pack_work()) != packstore::Err::Ok) return false;
    const auto p = side_ident(steps_buf().first(n), idx_[unsigned(i)].fp);
    if (p.empty()) return false;
    std::copy(p.begin(), p.end(), out.begin());
    return true;
}

bool Store::spec_prov(std::uint16_t card_no, std::span<std::uint8_t, kSideProv> out) const {
    const auto b = spec_blob(card_no, steps_buf());
    const auto p = specsec::wire_prov(b.data(), b.size());
    if (p.size() != out.size()) return false;
    std::copy(p.begin(), p.end(), out.begin());
    return true;
}

std::size_t Store::group(std::uint16_t card_no, std::span<std::uint16_t> out) const {
    ensure();
    const int i = by_no(card_no);
    if (i < 0 || out.empty()) return 0;
    const std::uint32_t sid = idx_[unsigned(i)].sid;
    if (sid == 0) { out[0] = card_no; return 1; }
    std::size_t n = 0;
    for (unsigned k = 0; k < n_ && n < out.size(); ++k) {
        if (idx_[k].sid != sid) continue;
        std::size_t j = n++;
        for (; j > 0 && idx_[by_no(out[j - 1])].stamp < idx_[k].stamp; --j) out[j] = out[j - 1];
        out[j] = idx_[k].card_no;
    }
    return n;
}

// The plain and the 5 A cable offer one clamped list (an e-marked cable only lifts currents above the 3 A clamp): one lane. An OEM spoof
// (Xiaomi, OnePlus) can add PDOs of its own, so each stays its own lane.
static std::uint8_t lane(std::uint8_t cls) { return cls == kClsFiveA ? kClsPlain : cls; }

bool Store::last_list(std::uint32_t sid, std::uint8_t cls, ListTag& t) const {
    ensure();
    if (sid == 0) return false;
    // An OEM lane the charger has no list in yet compares against its plain one (currents clamped at 3 A on both sides).
    for (std::uint8_t want : {lane(cls), kClsPlain}) {
        int best = -1;
        for (unsigned i = 0; i < n_; ++i)
            if (idx_[i].sid == sid && lane(idx_[i].cls) == want && !idx_[i].staged && (best < 0 || idx_[i].stamp > idx_[unsigned(best)].stamp)) best = int(i);
        if (best >= 0) { std::uint32_t got = 0; return list_of(idx_[unsigned(best)].card_no, got, t); }
        if (want == kClsPlain) break;
    }
    return false;
}

std::uint16_t Store::entry_for(const Identity& id) const {
    ensure();
    const int i = find_entry(id);
    return i < 0 ? std::uint16_t(0) : idx_[unsigned(i)].card_no;
}

Err Store::put(Card& c) {
    Card prev;
    bool had = false;
    return put(c, prev, had);
}

Err Store::put(Card& c, Card& prev, bool& had, std::span<const std::uint8_t> blk, std::span<const ct::Step> steps_list,
               std::span<const std::uint8_t> prov, std::uint8_t dropped, const ct::DeepChecks* deep) {
    const std::size_t n = prepare(c, prev, had, blk, prov);
    if (n == 0) return Err::Invalid;
    const bool keep_old_steps = had && same_results(prev, c);
    if (const Err e = commit(c.card_no, n); e != Err::Ok) return e;
    apply_tag(c.card_no);
    if (!steps_list.empty()) {
        const std::size_t sn = steps::encode(steps_list, steps_buf(), dropped, deep);
        if (sn != 0) return commit_steps(c.card_no, sn);
    }
    if (!keep_old_steps) {
        const int j = by_no(c.card_no);
        if (j >= 0 && idx_[unsigned(j)].steps) {
            db_.remove(std::uint16_t(c.card_no | kStepKeyBit), pack_work());
            idx_[unsigned(j)].steps = false;
        }
    }
    return Err::Ok;
}

Err Store::stage(Card& c, Card& prev, bool& had, std::span<const std::uint8_t> blk, std::span<const ct::Step> steps_list,
                 std::span<const std::uint8_t> prov, std::uint8_t dropped, const ct::DeepChecks* deep) {
    // One run file: a card still staged from an earlier run (no quiet link since) goes into the database first.
    if (staged())
        if (const Err e = merge(); e != Err::Ok) return e;
    const std::size_t n = prepare(c, prev, had, blk, prov);
    if (n == 0) return Err::Invalid;
    const bool keep_old_steps = had && same_results(prev, c);
    const auto rec = rec_buf().first(n);
    const fs::Err e = fs_.write_file(kRunPath, rec);
    if (e != fs::Err::Ok) return e == fs::Err::NoSpace ? Err::Full : Err::Flash;
    index(rec, true, c.card_no);
    bool has_steps = false;
    if (!steps_list.empty()) {
        const std::size_t sn = steps::encode(steps_list, steps_buf(), dropped, deep);
        if (sn != 0 && fs_.write_file(kStepsRunPath, steps_buf().first(sn)) == fs::Err::Ok) has_steps = true;
    }
    if (!has_steps) {
        fs_.remove(kStepsRunPath);
        if (keep_old_steps) {
            std::size_t dummy = 0;
            has_steps = db_.get(std::uint16_t(c.card_no | kStepKeyBit), steps_buf(), dummy, pack_work()) == packstore::Err::Ok;
        }
    }
    if (const int j = by_no(c.card_no); j >= 0) idx_[unsigned(j)].steps = has_steps;
    return Err::Ok;
}

bool Store::staged() const {
    ensure();
    if (merge_no_ != 0) return true;
    for (unsigned i = 0; i < n_; ++i)
        if (idx_[i].staged) return true;
    return false;
}

Err Store::merge() {
    for (;;)
        if (const Err e = merge_step(); e != Err::Ok || merge_no_ == 0) return e;
}

Err Store::merge_step() {
    ensure();
    if (merge_no_ == 0) {
        int s = -1;
        for (unsigned i = 0; i < n_; ++i)
            if (idx_[i].staged) s = int(i);
        if (s < 0) {
            fs_.remove(kRunPath);   // a run file that does not read as a card
            fs_.remove(kStepsRunPath);
            return Err::Ok;
        }
        const std::uint16_t cno = idx_[unsigned(s)].card_no;
        const std::size_t n = raw(idx_[unsigned(s)]);
        if (n == 0) return Err::Flash;
        if (const Err e = put_rec(cno, n); e != Err::Ok) return e;   // Again: the same call next pass
        apply_tag(cno);
        merge_no_ = cno;
        merge_ph_ = 1;
        return Err::Ok;
    }
    const std::uint16_t cno = merge_no_;
    if (merge_ph_ == 1) {
        if (cap_step()) return Err::Ok;   // the card caps first, one write a pass; the new card has the top stamp and stays
        const int i = by_no(cno);   // gone (a delete in between): its steps stay out
        std::size_t sn = 0;
        if (i >= 0 && fs_.read_file(kStepsRunPath, steps_buf(), sn) == fs::Err::Ok && sn <= kMaxStepsStore
            && steps::blob_valid(steps_buf().first(sn))) {
            if (const Err e = put_steps(cno, sn); e != Err::Ok) return e;
        } else if (i < 0 || !idx_[unsigned(i)].steps) {
            if (db_.remove(std::uint16_t(cno | kStepKeyBit), pack_work()) == packstore::Err::Again) return Err::Again;
        }
        merge_ph_ = 2;
        return Err::Ok;
    }
    if (steps_cap_step()) return Err::Ok;
    fs_.remove(kStepsRunPath);
    const fs::Err r = fs_.remove(kRunPath);
    if (r != fs::Err::Ok && r != fs::Err::NotFound) return Err::Flash;
    merge_no_ = 0;
    merge_ph_ = 0;
    return Err::Ok;
}

std::span<const std::uint8_t> Store::ext(std::uint16_t card_no, std::span<std::uint8_t> buf) const {
    ensure();
    const int i = by_no(card_no);
    if (i < 0 || !idx_[unsigned(i)].deep) return {};
    const std::size_t n = raw(idx_[unsigned(i)]);
    if (n <= kRecBytes || n - kRecBytes > buf.size()) return {};
    std::memcpy(buf.data(), rec_buf().data() + kRecBytes, n - kRecBytes);
    return buf.first(n - kRecBytes);
}

std::span<const std::uint8_t> Store::steps_blob(std::uint16_t card_no, std::span<std::uint8_t> buf) const {
    ensure();
    const int i = by_no(card_no);
    if (i < 0 || !idx_[unsigned(i)].steps) return {};
    std::size_t n = 0;
    if ((idx_[unsigned(i)].staged || card_no == merge_no_) && fs_.read_file(kStepsRunPath, buf, n) == fs::Err::Ok
        && steps::blob_valid(buf.first(n)))
        return buf.first(n);
    if (db_.get(std::uint16_t(card_no | kStepKeyBit), buf, n, pack_work()) == packstore::Err::Ok && steps::blob_valid(buf.first(n)))
        return buf.first(n);
    return {};
}

std::size_t Store::steps(std::uint16_t card_no, std::span<ct::Step> out, ct::DeepChecks* deep) const {
    const auto b = steps_blob(card_no, steps_buf());
    if (deep) *deep = {};
    return b.empty() ? 0 : steps::decode(b, out, nullptr, deep);
}

namespace {
// Chunk `chunk` (chunk_sz bytes each) of blob b into out: the remote's chunked reads of a card's steps and Deep block.
Err chunk_of(std::span<const std::uint8_t> b, std::uint8_t chunk, std::size_t chunk_sz, std::span<std::uint8_t> out, std::size_t& n_out) {
    const std::size_t at = std::size_t(chunk) * chunk_sz;
    if (at >= b.size()) return Err::Invalid;
    n_out = std::min(chunk_sz, std::min(out.size(), b.size() - at));
    std::memcpy(out.data(), b.data() + at, n_out);
    return Err::Ok;
}
}  // namespace

Err Store::steps_chunk(std::uint16_t card_no, std::uint8_t chunk, std::size_t chunk_sz, std::span<std::uint8_t> out, std::size_t& n_out) const {
    n_out = 0;
    const auto b = steps_blob(card_no, steps_buf());
    if (b.empty()) return Err::NotFound;
    return chunk_of(b, chunk, chunk_sz, out, n_out);
}

Err Store::deep_chunk(std::uint16_t card_no, std::uint8_t chunk, std::size_t chunk_sz, std::span<std::uint8_t> out, std::size_t& n_out) const {
    n_out = 0;
    ensure();
    const int i = by_no(card_no);
    if (i < 0 || !idx_[unsigned(i)].deep) return Err::NotFound;
    const std::size_t n = raw(idx_[unsigned(i)]);
    if (n <= kRecBytes) return Err::NotFound;
    return chunk_of(rec_buf().subspan(kRecBytes, n - kRecBytes), chunk, chunk_sz, out, n_out);
}

Err Store::rename(std::uint16_t card_no, std::string_view name) {
    if (!valid_name(name)) return Err::Invalid;
    flush_tag();
    ensure();
    const int i = by_no(card_no);
    if (i < 0) return Err::NotFound;
    std::array<std::uint16_t, kMaxLists + 1> g;
    const std::size_t gn = group(card_no, g);   // the lists of one charger are one card: they share its name
    Err r = Err::Ok;
    for (std::size_t k = 0; k < gn && r == Err::Ok; ++k) r = rename_one(g[k], name);
    return r;
}

Err Store::rename_one(std::uint16_t card_no, std::string_view name) {
    const int i = by_no(card_no);
    Card c;
    if (i < 0 || !load(idx_[unsigned(i)], c)) return Err::NotFound;
    if (!c.name_auto && std::string_view(c.name) == name) return Err::Ok;   // already so: no write
    set_name(c, name);
    c.name_auto = false;
    return rewrite(unsigned(i), c);
}

Err Store::rewrite(unsigned i, const Card& c) {
    const Ent e = idx_[i];
    const std::size_t n = raw(e);   // the stamp and the block stay
    if (n == 0) return Err::Flash;
    encode_card(rec_buf().subspan(4), c);
    if (!e.staged) return commit(e.card_no, n);
    if (fs_.write_file(kRunPath, rec_buf().first(n)) != fs::Err::Ok) return Err::Flash;
    return Err::Ok;
}

Err Store::set_id(std::uint16_t card_no, std::uint16_t vid, std::uint16_t pid) {
    if (vid == 0 || vid == 0xFFFF) return Err::Invalid;
    ensure();
    const int i = by_no(card_no);
    Card c;
    if (i < 0 || !load(idx_[unsigned(i)], c)) return Err::NotFound;
    if (c.id.vid != 0 || c.id.pid != 0) return Err::Invalid;
    c.id.vid = vid; c.id.pid = pid;
    if (c.name_auto || c.name[0] == 0) set_auto_name(c, {});   // as the save would have named it; a user name stays
    return rewrite(unsigned(i), c);
}

Err Store::remove(std::uint16_t card_no) {
    flush_tag();
    ensure();
    const int i = by_no(card_no);
    if (i < 0) return Err::NotFound;
    return drop_entry(unsigned(i));   // this list only; the charger goes with its last list
}

Err Store::drop_entry(unsigned i) {
    const Ent e = idx_[i];
    if (e.staged) {
        fs_.remove(kStepsRunPath);
        const fs::Err r = fs_.remove(kRunPath);   // stepped: a call made again finds it gone
        if (r != fs::Err::Ok && !(stepped_ && r == fs::Err::NotFound)) return Err::Flash;
    }
    const packstore::Err r = db_.remove(e.card_no, pack_work());   // a staged re-test: its older record too
    if (r != packstore::Err::Ok && r != packstore::Err::NotFound) return err_of(r);
    const packstore::Err es = db_.remove(std::uint16_t(e.card_no | kStepKeyBit), pack_work());
    if (es != packstore::Err::Ok && es != packstore::Err::NotFound) return err_of(es);
    const packstore::Err ep = db_.remove(std::uint16_t(e.card_no | kSpecKeyBit), pack_work());
    if (ep != packstore::Err::Ok && ep != packstore::Err::NotFound) return err_of(ep);
    if (const Err er = drop_run(e.card_no); er != Err::Ok) return er;
    // every card may own a sidecar (an untagged one: its list or provenance, sid 0)
    if (const packstore::Err ec = db_.remove(std::uint16_t(e.card_no | kSideKeyBit), pack_work()); ec != packstore::Err::Ok && ec != packstore::Err::NotFound)
        return err_of(ec);
    if (e.card_no == tag_no_) tag_pending_ = prov_on_ = false;
    idx_[i] = idx_[--n_];
    if (e.card_no == last_spec_no_) valid_ = false;   // the next newest section is found again
    return Err::Ok;
}

Err Store::put_spec(Card& seed, std::span<const std::uint8_t> blob) {
    if (seed.id.fp == 0 || blob.size() > kMaxSpecStore || !specsec::wire_valid(blob.data(), blob.size())) return Err::Invalid;
    return put_spec(seed, [](void* ctx, std::span<std::uint8_t> out) {
        const auto& b = *static_cast<const std::span<const std::uint8_t>*>(ctx);
        std::memcpy(out.data(), b.data(), b.size());
        return b.size();
    }, &blob);
}

Err Store::put_spec(Card& seed, SpecFill fill, void* ctx) {
    if (seed.id.fp == 0) return Err::Invalid;
    flush_tag();
    bool wrote = false;
    if (const Err e = spec_card(seed, wrote, false); e != Err::Ok) return e;
    if (const Err e = spec_section(seed.card_no, fill, ctx); e != Err::Ok) return e;
    while (spec_cap_step(seed.card_no)) {}
    return Err::Ok;
}

Err Store::spec_card(Card& seed, bool& wrote) { return spec_card(seed, wrote, true); }

Err Store::spec_card(Card& seed, bool& wrote, bool defer) {
    wrote = false;
    if (seed.id.fp == 0) return Err::Invalid;
    if (tag_pending_) {   // the last save's tag first: its own write (set_tag below would replace it)
        const Err t = flush_tag();
        wrote = true;
        return t == Err::Again ? Err::Again : Err::Busy;
    }
    prov_on_ = false;   // the section carries its own; the card's sidecar keeps the charger test's
    ensure();
    int i = find_entry(seed.id, true);
    std::uint16_t no;
    if (i < 0) {
        defer_caps_ = defer;   // a stepped save leaves the card cap to trim_step: one write this call
        const Err e = put(seed);
        defer_caps_ = false;
        wrote = true;
        if (e != Err::Ok) return e;   // Again: the same call next pass (nothing indexed yet)
        i = by_fp(seed.id.fp);
        if (i < 0) return Err::Flash;
        no = idx_[unsigned(i)].card_no;
    } else {
        no = idx_[unsigned(i)].card_no;
        set_tag(seed.id);
        adopt_group(unsigned(i));
        if (tag_sid_ == 0) tag_ = {};   // an untagged card keeps the charger test's list (its cable class)
        if (const Ent& e = idx_[unsigned(i)]; tag_sid_ != 0 && e.sid != 0 && e.tested && (e.lh != list_hash(tag_) || e.cls != tag_.cls)) {
            // Another list on a charger test's card (its 6 PDOs, PD Spec's cable-gated 7): the card keeps the test's list and class, so its
            // next run finds it; the section carries its own. A card of PD Spec runs only takes the newest list (the START warning's).
            K2LOG("[CARD] spec joins card %u of the charger: its list kept\n", unsigned(no));
            tag_sid_ = 0; tag_ = {};
        }
        tag_no_ = no;
        apply_tag(no);   // an older card of the charger is tagged by this run
    }
    if (no >= kSpecKeyBit) return Err::Invalid;
    seed.card_no = no;
    return Err::Ok;
}

Err Store::spec_section(std::uint16_t no, SpecFill fill, void* ctx) {
    ensure();
    if (no == 0 || no >= kSpecKeyBit || by_no(no) < 0) return Err::Invalid;
    const std::size_t n = fill(ctx, steps_buf().first(kMaxSpecStore));
    if (n == 0 || n > kMaxSpecStore || !specsec::wire_valid(steps_buf().data(), n)) return Err::Invalid;
    const bool numbered = specsec::wire_version(steps_buf().data(), n) >= 3;
    std::uint16_t seq = std::uint16_t(last_spec_seq_ + 1);
    if (seq == 0) seq = 1;   // 0 = an older section without a number
    if (numbered) specsec::put_seq(steps_buf().data(), n, seq);
    const Err e = commit_spec(no, n);
    if (e == Err::Again) return e;
    if (e == Err::Ok) {
        drop_run(no);   // the older run is not this section's: put_run brings the new one
        if (numbered) { last_spec_no_ = no; last_spec_seq_ = seq; }
        else valid_ = false;   // an older form carries no number: the next read finds the newest again
    }
    return e;
}

std::uint16_t Store::last_ct(const Identity& id) const {
    ensure();
    if (const int k = id.fp ? find_card(id) : -1; k >= 0 && idx_[unsigned(k)].steps) return idx_[unsigned(k)].card_no;
    int best = -1;
    for (unsigned i = 0; i < n_; ++i)
        if (idx_[i].steps && (best < 0 || idx_[i].stamp > idx_[unsigned(best)].stamp)) best = int(i);
    return best < 0 ? 0 : idx_[unsigned(best)].card_no;
}

std::uint16_t Store::last_spec() const {
    ensure();
    return last_spec_no_;
}

bool Store::has_spec(std::uint16_t card_no) const {
    ensure();
    const int i = by_no(card_no);
    return i >= 0 && idx_[unsigned(i)].spec;
}

void Store::each_row(RowVisit v, void* ctx) const {
    ensure();
    Card c;
    db_.each(pack_work(), [&](std::uint16_t key, std::span<const std::uint8_t> rec) {
        if ((key & kSideKeyBit) == kSideKeyBit || (key & kStepKeyBit)) return true;   // both bits: before the single-bit tests
        if (key & kSpecKeyBit) {
            const auto no = std::uint16_t(key & ~kSpecKeyBit);
            const int i = by_no(no);
            if (i >= 0 && idx_[unsigned(i)].spec && specsec::wire_valid(rec.data(), rec.size())) v(ctx, no, nullptr, rec);
            return true;
        }
        const int i = by_no(key);
        if (i < 0 || idx_[unsigned(i)].staged || rec.size() < kRecBytes || !decode_card(payload(rec), c) || c.id.fp != idx_[unsigned(i)].fp)
            return true;
        migrate_to_current(c);
        c.card_no = key;
        v(ctx, key, &c, {});
        return true;
    });
    for (unsigned i = 0; i < n_; ++i)   // the staged card lives in the run file
        if (idx_[i].staged && load(idx_[i], c)) v(ctx, idx_[i].card_no, &c, {});
}

std::span<const std::uint8_t> Store::spec_blob(std::uint16_t card_no, std::span<std::uint8_t> buf) const {
    ensure();
    const int i = by_no(card_no);
    if (i < 0 || !idx_[unsigned(i)].spec) return {};
    std::size_t n = 0;
    if (db_.get(std::uint16_t(card_no | kSpecKeyBit), buf, n, pack_work()) == packstore::Err::Ok && specsec::wire_valid(buf.data(), n))
        return buf.first(n);
    return {};
}

packstore::Scrub Store::settle() {
    valid_ = false;
    return db_.settle(pack_work());
}

Err Store::adopt(std::uint16_t card_no, std::span<const std::uint8_t> rec) {
    if (rec.size() < kRecBytes || rec.size() > kMaxRec) return Err::Invalid;
    if (adopt_n_ == 0) ensure();   // the index says which numbers a move cut short already wrote
    if (by_no(card_no) >= 0) return Err::Ok;
    if (adopt_n_ + packstore::kOverhead + rec.size() > packstore::kFileMax)
        if (const Err e = adopt_end(); e != Err::Ok) return e;
    adopt_n_ += packstore::frame(pack_work().subspan(adopt_n_), card_no, 0, packstore::kNoSrc, rec);
    return Err::Ok;
}

Err Store::adopt_end() {
    const std::size_t n = adopt_n_;
    adopt_n_ = 0;
    valid_ = false;
    return n == 0 ? Err::Ok : err_of(db_.add_file(pack_work().first(n)));
}

int Store::by_fp(std::uint32_t fp) const {
    for (unsigned i = 0; i < n_; ++i)
        if (idx_[i].fp == fp) return int(i);
    return -1;
}

int Store::find_card(const Identity& id) const {
    const int i = by_fp(id.fp);
    const int j = id.fp_alt != 0 && id.fp_alt != id.fp ? by_fp(id.fp_alt) : -1;   // the same charger listed with another DRD flag
    if (i >= 0 && j >= 0 && !idx_[unsigned(i)].worth && idx_[unsigned(j)].worth) return j;
    return i >= 0 ? i : j;
}

namespace {
// The run's VID:PID key for a card with no sidecar: only for an id stable_id made from the VID:PID alone (a chip maker's VID needs the
// XID, which no card stores). 16 bits of the stable id: it sits in Ent's padding.
std::uint16_t vid_key(std::uint32_t sid) { return sid == 0 ? std::uint16_t(0) : std::uint16_t(std::uint16_t(sid ^ (sid >> 16)) | 1u); }
std::uint16_t run_key(const Identity& id) {
    return id.sid != 0 && id.sid == stable_id(id.vid, id.pid, 0, false) ? vid_key(id.sid) : std::uint16_t(0);
}
}  // namespace

int Store::find_entry(const Identity& id, bool spec) const {
    // A list merge_into put in another charger's group: the run's id stands for that group (both tools, every lookup below).
    std::uint32_t sid = id.sid;
    if (const int m = sid != 0 ? find_card(id) : -1; m >= 0 && idx_[unsigned(m)].merged && idx_[unsigned(m)].sid != 0) sid = idx_[unsigned(m)].sid;
    const bool tagged = sid != 0 && id.list != nullptr;
    const std::uint16_t lh = tagged ? list_hash(*id.list) : 0;
    const std::uint16_t vk = run_key(id);
    if (tagged && (!spec || id.own_list)) {
        for (unsigned i = 0; i < n_; ++i)
            if (idx_[i].sid == sid && idx_[i].lh == lh && idx_[i].cls == id.list->cls) return int(i);
    }
    if (tagged && !spec && !id.own_list) {   // own_list: a PD Spec run's seed card (spec_card -> put) is its list's own entry, never the lead
        // A protocol scan of a charger that only PD Spec has saved (no entry tested) joins the charger's lead card whatever list PD Spec
        // saw; the card takes the scan's list (user 2026-12-19: one card per charger, the mirror of PD Spec joining the tested card).
        int lead = -1;
        for (unsigned k = 0; k < n_; ++k) {
            const Ent& e = idx_[k];
            if (!of_charger(e, sid, vk)) continue;
            if (e.tested) { lead = -1; break; }
            if (lead < 0 || (is_rep(k) && !is_rep(unsigned(lead))) || (is_rep(k) == is_rep(unsigned(lead)) && e.stamp > idx_[unsigned(lead)].stamp)) lead = int(k);
        }
        if (lead >= 0) return lead;
    }
    int i = find_card(id);
    if (i >= 0 && sid != 0) {   // the same list from another charger is not its card (the default lists are shared: 5/9/15/20 V)
        const Ent& e = idx_[unsigned(i)];
        if (e.sid != 0 ? e.sid != sid && !e.merged : vk != 0 && e.vk != 0 && e.vk != vk) i = -1;   // merged: its fingerprint names it
    }
    if (spec && sid != 0 && !id.own_list) {
        // PD Spec joins the charger's card whatever list it saw (a cable-gated list, EPR on or off): the run file needs a charger test,
        // so a tested entry first, then the run's own list, then its cable class, then the newest.
        int best = -1;
        unsigned best_r = 0;
        for (unsigned k = 0; k < n_; ++k) {
            const Ent& e = idx_[k];
            if (!of_charger(e, sid, vk)) continue;
            const unsigned r = (e.tested ? 8u : 0u) | (tagged && e.lh == lh && e.cls == id.list->cls ? 4u : 0u) | (tagged && e.cls == id.list->cls ? 2u : 0u);
            if (best < 0 || r > best_r || (r == best_r && e.stamp > idx_[unsigned(best)].stamp)) { best = int(k); best_r = r; }
        }
        if (best >= 0) return best;
        return i;   // no card of the charger: an untagged card of the list (no id on it) is adopted, as before
    }
    // The card of the same raw list behind another cable class is another entry; an older card (no sidecar) is adopted whatever the cable.
    if (i >= 0 && tagged && idx_[unsigned(i)].sid != 0 && idx_[unsigned(i)].cls != id.list->cls) return -1;
    return i;
}

int Store::rep_of(std::uint32_t sid) const {
    int r = -1;
    for (unsigned i = 0; i < n_; ++i) {
        if (idx_[i].sid != sid) continue;
        if (r < 0) { r = int(i); continue; }
        const Ent &a = idx_[i], &b = idx_[unsigned(r)];
        const auto rank = [](std::uint8_t c) { return c == kClsFiveA ? 0 : c == kClsPlain ? 1 : 2; };   // at equal power the judged state leads: 5 A / EPR, then plain, then an OEM spoof
        if (a.w != b.w ? a.w > b.w : rank(a.cls) != rank(b.cls) ? rank(a.cls) < rank(b.cls) : a.stamp != b.stamp ? a.stamp > b.stamp : a.card_no < b.card_no) r = int(i);
    }
    return r;
}

bool Store::is_rep(unsigned i) const { return idx_[i].sid == 0 || rep_of(idx_[i].sid) == int(i); }

std::uint32_t Store::group_stamp(unsigned i) const {
    std::uint32_t s = idx_[i].stamp;
    if (idx_[i].sid != 0)
        for (unsigned k = 0; k < n_; ++k)
            if (idx_[k].sid == idx_[i].sid && idx_[k].stamp > s) s = idx_[k].stamp;
    return s;
}

unsigned Store::group_size(std::uint32_t sid) const {
    unsigned n = 0;
    for (unsigned i = 0; i < n_; ++i) n += sid != 0 && idx_[i].sid == sid;
    return n;
}

void Store::adopt_group(unsigned i) {
    if (tag_sid_ != 0 && idx_[i].merged && idx_[i].sid != 0 && idx_[i].sid != tag_sid_) { tag_sid_ = idx_[i].sid; tag_.merged = true; }
}

void Store::set_tag(const Identity& id) {
    tag_sid_ = 0; tag_no_ = 0; tag_ = {};
    if (id.list != nullptr) { tag_sid_ = id.sid; tag_ = *id.list; }   // no stable id: the list is kept untagged (sid 0)
}

// The run's tag is staged, not written: the entry is tagged in the index now (the next START's comparison and the lists see it at once),
// the sidecar record and the group cap follow in flush_tag() from the idle poll. The card file is the only write of the save; a power
// cut before the flush leaves a card without its tag, an untagged lead the next run of its list adopts.
Err Store::apply_tag(std::uint16_t no) {
    if (tag_no_ != no || (tag_sid_ == 0 && !prov_on_ && tag_.n == 0)) return Err::Ok;
    const int i = by_no(no);
    if (i < 0) return Err::Ok;
    if (prov_on_ || tag_sid_ == 0) tag_pending_ = true;   // a re-run of the same list still writes its provenance
    if (tag_sid_ == 0) return Err::Ok;
    Ent& e = idx_[unsigned(i)];
    const std::uint16_t lh = list_hash(tag_);
    if (!(e.sid == tag_sid_ && e.lh == lh && e.cls == tag_.cls && e.w == tag_.w && e.listed == tag_.listed && e.merged == tag_.merged)) {   // listed: entered replaces it
        e.sid = tag_sid_; e.lh = lh; e.w = tag_.w; e.cls = tag_.cls; e.listed = tag_.listed; e.merged = tag_.merged;
        tag_pending_ = true;
    } else if (group_size(tag_sid_) > kMaxLists) {
        tag_pending_ = true;   // an earlier cut left the cap undone
    }
    return Err::Ok;
}

Err Store::flush_tag() {
    if (!tag_pending_) return Err::Ok;
    if (tag_side_done_) return tag_cap();   // stepped: the sidecar is in, the group cap goes on
    // Stepped mode makes this call again until the sidecar is written: the pending flags hold until then.
    const bool with = prov_on_;
    const auto done = [this] { tag_pending_ = false; prov_on_ = false; };
    ensure();
    const int i = by_no(tag_no_);
    if (i < 0 || (tag_sid_ == 0 && !with && tag_.n == 0)) { done(); return Err::Ok; }
    Ent& e = idx_[unsigned(i)];
    const std::uint16_t no = tag_no_;
    // Built in the steps buffer (the packstore's work area is separate), so the save path's stack holds no sidecar.
    const auto b = steps_buf();
    std::size_t on = 0;
    const bool old = db_.get(std::uint16_t(no | kSideKeyBit), b, on, pack_work()) == packstore::Err::Ok;
    std::size_t n = 0;
    if (tag_sid_ == 0 && (tag_.n == 0 || e.sid != 0)) {   // no list (or no id) this run on a tagged card: a stored list keeps its place and takes the provenance; none: the provenance alone
        static constexpr ListTag kNoList{};
        const int r = old ? side_with_prov(b, on, e.fp, prov_tail()) : 0;
        if (r < 0) {   // a legacy v1 list of this card: left as it is (a v1 sidecar carries no tail)
            K2LOG("[CARD] card %u: legacy v1 list, provenance and identity not stored\n", unsigned(no));
            done();
            return Err::Ok;
        }
        n = r > 0 ? std::size_t(r) : side_encode(e.fp, 0, kNoList, b, prov_tail());
    } else {
        std::array<std::uint8_t, kSideTail> keep{};
        std::span<const std::uint8_t> pv;
        if (with) pv = prov_tail();
        else if (const auto sp = old ? side_tail(b.first(on), e.fp) : std::span<const std::uint8_t>{}; !sp.empty()) {   // the stored run's stays
            std::copy(sp.begin(), sp.end(), keep.begin());
            pv = std::span<const std::uint8_t>(keep).first(sp.size());
        }
        // A run that never entered EPR (or a PD Spec save) of the list this card holds whole keeps the stored EPR words; a list heard
        // only (listed) never replaces entered ones.
        if (ListTag st; old && (tag_.n <= kSprSlots || tag_.listed)) {
            std::uint32_t sfp = 0, ssid = 0;
            if (side_decode(b.first(on), sfp, ssid, st) && sfp == e.fp && keep_epr(tag_, st) && !db_.busy())   // busy: a call made again
                K2LOG("[CARD] card %u: EPR list kept from the last run (%u PDOs)\n", unsigned(no), unsigned(tag_.n));
        }
        n = side_encode(e.fp, tag_sid_, tag_, b, pv);
    }
    if (const packstore::Err pe = db_.put(std::uint16_t(no | kSideKeyBit), b.first(n), pack_work()); pe != packstore::Err::Ok) {
        if (pe == packstore::Err::Again) return Err::Again;
        if (tag_sid_ != 0) e.sid = 0;   // not on flash: the entry stays an untagged card
        done();
        return err_of(pe);
    }
    prov_on_ = false;
    if (tag_sid_ == 0) { done(); return Err::Ok; }
    e.sid = tag_sid_; e.lh = list_hash(tag_); e.w = tag_.w; e.cls = tag_.cls; e.listed = tag_.listed; e.merged = tag_.merged;   // tag_ may be the kept stored list
    tag_side_done_ = true;
    return tag_cap();
}

// At most kMaxLists lists: the oldest of the others goes, never the lead and never the one just saved.
Err Store::tag_cap() {
    while (group_size(tag_sid_) > kMaxLists) {
        const int lead = rep_of(tag_sid_);
        int lo = -1;
        for (unsigned k = 0; k < n_; ++k)
            if (idx_[k].sid == tag_sid_ && int(k) != lead && idx_[k].card_no != tag_no_ && !idx_[k].staged && (lo < 0 || idx_[k].stamp < idx_[unsigned(lo)].stamp)) lo = int(k);
        if (lo < 0) break;
        const Err d = drop_entry(unsigned(lo));
        if (d == Err::Again) return d;
        if (d != Err::Ok) break;
    }
    tag_side_done_ = false;
    tag_pending_ = false;
    return Err::Ok;
}

void Store::abandon() {
    db_.abandon();
    fs_.flight_abort();
    // The sidecar written (with its provenance) stays: the tag is done but for its group cap, which the next tag's cap takes up.
    // Pending again it would be written once more without the provenance (prov_on_ is spent).
    if (tag_side_done_) tag_pending_ = false;
    tag_side_done_ = false;
}

int Store::by_no(std::uint16_t no) const {
    for (unsigned i = 0; i < n_; ++i)
        if (idx_[i].card_no == no) return int(i);
    return -1;
}

unsigned Store::lowest(bool deep_only, bool steps_only, bool spec_only, std::uint16_t keep) const {
    unsigned lo = n_;
    for (unsigned i = 0; i < n_; ++i) {
        if (idx_[i].staged || (deep_only && !idx_[i].deep) || (steps_only && !idx_[i].steps) || (spec_only && !idx_[i].spec) || (keep != 0 && idx_[i].card_no == keep)) continue;
        if (lo == n_ || idx_[i].stamp < idx_[lo].stamp) lo = i;
    }
    return lo;
}

// One row per charger: the group's lead, in the order of the group's newest save.
Store::Order Store::order() const {
    Order o;
    for (unsigned i = 0; i < n_; ++i) {
        if (!is_rep(i)) continue;
        const std::uint32_t gs = group_stamp(i);
        unsigned j = o.n++;
        for (; j > 0 && group_stamp(o.at[j - 1]) < gs; --j) o.at[j] = o.at[j - 1];
        o.at[j] = std::uint8_t(i);
    }
    return o;
}

std::size_t Store::raw(const Ent& e) const {
    std::size_t n = 0;
    const bool ok = e.staged ? fs_.read_file(kRunPath, rec_buf(), n) == fs::Err::Ok
                             : db_.get(e.card_no, rec_buf(), n, pack_work()) == packstore::Err::Ok;
    return ok && n >= kRecBytes ? n : 0;
}

bool Store::load(const Ent& e, Card& c) const {
    const std::size_t n = raw(e);
    if (n == 0 || !decode_card(payload(rec_buf()), c) || c.id.fp != e.fp) return false;
    migrate_to_current(c);
    c.card_no = e.card_no;
    return true;
}

[[gnu::noinline]] bool Store::index(std::span<const std::uint8_t> rec, bool staged, std::uint16_t key) const {
    Card c;
    if (rec.size() < kRecBytes || !decode_card(payload(rec), c) || c.id.fp == 0) return false;
    const bool deep = rec.size() > kRecBytes && deep::blob_valid(rec.subspan(kRecBytes));
    Ent e{c.id.fp, detail::get32(rec.data()), key, deep, false, staged, false, c.worth()};
    e.tested = c.tested();
    e.vk = vid_key(stable_id(c.id.vid, c.id.pid, 0, false));
    if (c.id.pid == 0 && c.id.vid != 0 && c.id.vid != 0xFFFF) e.vid0 = c.id.vid;
    auto keep = [this](unsigned at, const Ent& old) {
        idx_[at].steps = old.steps; idx_[at].spec = old.spec;
        if (old.fp == idx_[at].fp) { idx_[at].sid = old.sid; idx_[at].lh = old.lh; idx_[at].w = old.w; idx_[at].cls = old.cls; idx_[at].listed = old.listed; idx_[at].merged = old.merged; }   // the sidecar names the card's fingerprint
    };
    if (const int i = by_fp(e.fp); i >= 0) {
        const Ent old = idx_[unsigned(i)];
        idx_[unsigned(i)] = e;
        keep(unsigned(i), old);
    } else if (const int j = by_no(key); j >= 0) {
        const Ent old = idx_[unsigned(j)];
        idx_[unsigned(j)] = e;   // a number holds one card
        keep(unsigned(j), old);
    } else if (n_ < idx_.size()) {
        idx_[n_++] = e;
    } else if (const unsigned lo = lowest(false); lo < n_ && e.stamp > idx_[lo].stamp) {
        idx_[lo] = e;
    }
    return true;
}

void Store::ensure() const {
    if (valid_) return;
    n_ = 0;
    merge_no_ = 0;   // a run file still there indexes as staged again: its merge starts over from the card
    merge_ph_ = 0;
    std::array<std::uint16_t, kMaxCards + 1> step_nos{}, spec_nos{}, spec_seqs{};
    unsigned n_steps = 0, n_specs = 0;
    bool any_side = false;
    last_spec_no_ = last_spec_seq_ = 0;
    db_.each(pack_work(), [this, &step_nos, &n_steps, &spec_nos, &spec_seqs, &n_specs, &any_side](std::uint16_t key, std::span<const std::uint8_t> rec) {
        if ((key & kSideKeyBit) == kSideKeyBit) { any_side = true; return true; }   // both bits: before the steps test
        if (key & kStepKeyBit) {
            if (n_steps < step_nos.size() && steps::blob_valid(rec)) step_nos[n_steps++] = std::uint16_t(key & ~kStepKeyBit);
            return true;
        }
        if (key & kSpecKeyBit) {
            if (n_specs < spec_nos.size() && specsec::wire_valid(rec.data(), rec.size())) {
                spec_seqs[n_specs] = specsec::get_seq(rec.data(), rec.size());
                spec_nos[n_specs++] = std::uint16_t(key & ~kSpecKeyBit);
            }
            return true;
        }
        index(rec, false, key);
        return true;
    });
    if (any_side)   // the sidecars: a second pass, so no list is kept per card on this frame
        db_.each(pack_work(), [this](std::uint16_t key, std::span<const std::uint8_t> rec) {
            if ((key & kSideKeyBit) != kSideKeyBit) return true;
            const int i = by_no(std::uint16_t(key & ~kSideKeyBit));
            ListTag t;
            std::uint32_t fp = 0, sid = 0;
            if (i >= 0 && side_decode(rec, fp, sid, t) && fp == idx_[unsigned(i)].fp && sid == 0 && idx_[unsigned(i)].vid0 != 0)
                sid = stable_id(idx_[unsigned(i)].vid0, 0, 0, false, &t);   // a PID 0 charger saved before its list named it: no write
            if (i >= 0 && fp == idx_[unsigned(i)].fp && sid != 0) {   // sid 0: a provenance-only sidecar
                Ent& e = idx_[unsigned(i)];
                e.sid = sid; e.lh = list_hash(t); e.w = t.w; e.cls = t.cls; e.listed = t.listed; e.merged = t.merged;
            }
            return true;
        });
    for (unsigned k = 0; k < n_steps; ++k)
        if (const int i = by_no(step_nos[k]); i >= 0) idx_[unsigned(i)].steps = true;
    int last = -1;
    for (unsigned k = 0; k < n_specs; ++k) {
        const int i = by_no(spec_nos[k]);
        if (i < 0) continue;
        idx_[unsigned(i)].spec = true;
        // The newest section: the later sequence number (wrapping), the later card among sections without one.
        const int d = last < 0 ? 1 : int(std::int16_t(std::uint16_t(spec_seqs[k] - last_spec_seq_)));
        if (d > 0 || (d == 0 && idx_[unsigned(i)].stamp > idx_[unsigned(last)].stamp)) { last = i; last_spec_seq_ = spec_seqs[k]; }
    }
    if (last >= 0) last_spec_no_ = idx_[unsigned(last)].card_no;
    std::size_t n = 0;
    if (fs_.read_file(kRunPath, rec_buf(), n) == fs::Err::Ok && n >= kRecBytes) {
        const std::uint16_t sno = detail::get16(rec_buf().data() + 16);
        if (index(rec_buf().first(n), true, sno)) {
            std::size_t sn = 0;
            if (fs_.read_file(kStepsRunPath, steps_buf(), sn) == fs::Err::Ok && steps::blob_valid(steps_buf().first(sn)))
                if (const int i = by_no(sno); i >= 0) idx_[unsigned(i)].steps = true;
        }
    }
    valid_ = true;
}

[[gnu::noinline]] std::size_t Store::prepare(Card& c, Card& prev, bool& had, std::span<const std::uint8_t> blk, std::span<const std::uint8_t> prov) {
    had = false;
    if (c.id.fp == 0) return 0;
    flush_tag();   // the last run's tag first: tag_ is about to name this run
    ensure();
    const int i = find_entry(c.id);
    set_tag(c.id);
    prov_on_ = prov.size() == kSideProv || prov.size() == kSideTail;
    prov_n_ = prov_on_ ? std::uint8_t(prov.size()) : 0;
    if (prov_on_) std::copy(prov.begin(), prov.end(), prov_.begin());
    if (i >= 0) {
        if (const Ent& e = idx_[unsigned(i)]; !e.tested && tag_sid_ != 0 && (e.lh != list_hash(tag_) || e.cls != tag_.cls))
            K2LOG("[CARD] scan joins card %u of the charger: its list replaces PD Spec's\n", unsigned(e.card_no));
        adopt_group(unsigned(i));
        c.id.fp = idx_[unsigned(i)].fp;   // joined by the alternate: the card keeps the fingerprint it was stored under
        had = load(idx_[unsigned(i)], prev);   // rec_buf() holds the stored record now
    } else if (tag_sid_ != 0) {
        // Another list (or cable class) of a known charger: a new entry. A fingerprint it shares with a sibling is salted;
        // the name and the identity come from the group's lead, but its results are no repeat base (had stays false).
        for (std::uint32_t salt = 1; by_fp(c.id.fp) >= 0; ++salt) c.id.fp = (c.id.fp ^ (0x9E3779B1u * (salt + tag_.cls))) | 1u;
        if (const int r = rep_of(tag_sid_); r >= 0 && load(idx_[unsigned(r)], prev)) inherit(c, prev);
    }
    c.times = 1; c.last_boots = 0; c.last_uptime_s = 0;
    std::uint32_t top_stamp = 0;
    std::uint16_t top_no = 0;
    for (unsigned k = 0; k < n_; ++k) {
        if (idx_[k].stamp > top_stamp) top_stamp = idx_[k].stamp;
        if (idx_[k].card_no > top_no) top_no = idx_[k].card_no;
    }
    const auto rb = rec_buf();
    std::size_t n = kRecBytes;
    const bool with = !blk.empty() && deep::blob_valid(blk);
    if (had) {
        const std::size_t on = raw(idx_[unsigned(i)]);
        const std::span<const std::uint8_t> old = on > kRecBytes ? rb.subspan(kRecBytes, on - kRecBytes) : std::span<const std::uint8_t>{};
        // A repeat also needs the same Xiaomi section (the chain outcome and each mode's verdict live in the block, not the card rows).
        if (same_results(prev, c) && deep::read_mi(old) == deep::read_mi(blk)) {
            fold_repeat(prev, c);
            if (!with) n = on;   // the stored block rides along (already in place behind the card)
        } else {
            c.card_no = prev.card_no;
            // A card only PD Spec saved (no charger-test results) counts no charger-test run: this one is run 1.
            c.runs = !prev.tested() ? std::uint16_t(1) : prev.runs == 0xFFFF ? prev.runs : std::uint16_t(prev.runs + 1);
            inherit(c, prev);
        }
    } else {
        c.card_no = std::uint16_t(top_no + 1) ? std::uint16_t(top_no + 1) : std::uint16_t(1);
        c.runs = 1;
    }
    if (with) {
        std::memcpy(rb.data() + kRecBytes, blk.data(), blk.size());
        n = kRecBytes + blk.size();
    }
    detail::put32(rb.data(), top_stamp + 1);
    encode_card(rb.subspan(4), c);
    tag_no_ = c.card_no;
    return n;
}

Err Store::put_rec(std::uint16_t key, std::size_t n) {
    const auto rec = rec_buf().first(n);
    if (const packstore::Err e = db_.put(key, rec, pack_work()); e != packstore::Err::Ok) return err_of(e);
    index(rec, false, key);
    return Err::Ok;
}

Err Store::commit(std::uint16_t key, std::size_t n) {
    if (const Err e = put_rec(key, n); e != Err::Ok) return e;
    if (!defer_caps_) while (cap_step()) {}
    return Err::Ok;
}

bool Store::trim_step(std::uint16_t keep) {
    ensure();
    return cap_step() || spec_cap_step(keep) || trim_runs_step(keep);
}

bool Store::cap_step() {
    // The cap: the card with the lowest stamp goes (a cut before this leaves 65, which the next save trims). Its other records go
    // first, one a call, the card last: a cut in between leaves the card without them, never them without a card.
    if (n_ > kMaxCards) {
        const unsigned lo = lowest(false);
        if (lo >= n_) return false;
        const std::uint16_t no = idx_[lo].card_no;
        for (const std::uint16_t bit : {kStepKeyBit, kSpecKeyBit, kSideKeyBit}) {
            const packstore::Err e = db_.remove(std::uint16_t(no | bit), pack_work());
            if (e == packstore::Err::NotFound) continue;
            if (e == packstore::Err::Again) return true;   // under way: the same step next call
            if (e != packstore::Err::Ok) return false;
            if (bit == kStepKeyBit) idx_[lo].steps = false;
            if (bit == kSpecKeyBit) { idx_[lo].spec = false; if (no == last_spec_no_) valid_ = false; }
            return true;
        }
        const Err d = drop_entry(lo);
        return d == Err::Ok || d == Err::Again;
    }
    // Only the kMaxDeep newest Deep cards keep their block.
    unsigned deep = 0;
    for (unsigned k = 0; k < n_; ++k) deep += idx_[k].deep && !idx_[k].staged;
    if (deep <= kMaxDeep) return false;
    const unsigned lo = lowest(true);
    if (lo >= n_ || raw(idx_[lo]) == 0) return false;
    const packstore::Err e = db_.put(idx_[lo].card_no, rec_buf().first(kRecBytes), pack_work());
    if (e == packstore::Err::Again) return true;
    if (e != packstore::Err::Ok) return false;
    idx_[lo].deep = false;
    return true;
}

Err Store::commit_spec(std::uint16_t card_no, std::size_t n) {
    const auto srec = steps_buf().first(n);
    if (const packstore::Err e = db_.put(std::uint16_t(card_no | kSpecKeyBit), srec, pack_work()); e != packstore::Err::Ok) return err_of(e);
    if (const int i = by_no(card_no); i >= 0) idx_[unsigned(i)].spec = true;
    return Err::Ok;
}

bool Store::spec_cap_step(std::uint16_t keep) {
    // Only the kMaxSpecCards newest cards keep the PD Spec section.
    for (;;) {
        unsigned sc = 0;
        for (unsigned k = 0; k < n_; ++k) sc += idx_[k].spec && !idx_[k].staged;
        if (sc <= kMaxSpecCards) return false;
        const unsigned lo = lowest(false, false, true, keep);   // the section just stored stays, whatever its card's stamp
        if (lo >= n_) return false;
        const packstore::Err e = db_.remove(std::uint16_t(idx_[lo].card_no | kSpecKeyBit), pack_work());
        if (e == packstore::Err::Again) return true;
        if (e != packstore::Err::Ok && e != packstore::Err::NotFound) return false;
        idx_[lo].spec = false;
        drop_run(idx_[lo].card_no);   // the run goes with its section (same call: a cut never leaves a run without its section)
        if (e == packstore::Err::Ok) return true;   // one write a call; a record already gone costs none: on to the next
    }
}

Err Store::drop_run(std::uint16_t card_no) const {
    for (const bool seen : {true, false}) {   // the seen record first: a run never stands with another run's count
        const auto p = run_path(card_no, seen);
        if (fs_.exists(p.data()) && fs_.remove(p.data()) != fs::Err::Ok) return Err::Flash;
    }
    return Err::Ok;
}

void Store::trim_runs(std::uint16_t keep) const {
    while (trim_runs_step(keep)) {}
}

bool Store::trim_runs_step(std::uint16_t keep) const {
    {
        unsigned count = 0;
        int lo = -1;           // the index entry of the oldest run kept by a card
        std::uint16_t gone = 0;   // a run of no card / no section: removed first
        bool orphan = false;
        fs_.list(kDir, [&](const fs::Info& i) {
            std::uint16_t no = 0;
            bool seen = false;
            if (i.dir || !run_name(i.name, no, seen)) return true;
            const int k = by_no(no);
            if (k < 0 || !idx_[unsigned(k)].spec || (seen && run_size(no) == 0)) { gone = no; orphan = true; return true; }
            if (seen) return true;
            ++count;
            if (no != keep && (lo < 0 || idx_[unsigned(k)].stamp < idx_[unsigned(lo)].stamp)) lo = k;
            return true;
        });
        if (orphan) return drop_run(gone) == Err::Ok;
        return count > kMaxRuns && lo >= 0 && drop_run(idx_[unsigned(lo)].card_no) == Err::Ok;
    }
}

Err Store::put_run(std::uint16_t card_no, std::size_t total, fs::Fs::Fill fill, void* ctx, bool trim) {
    if (total == 0 || total > kMaxRunBytes) return Err::Invalid;
    ensure();
    const int i = by_no(card_no);
    if (i < 0 || !idx_[unsigned(i)].spec) return Err::Invalid;
    // the new file is whole before the old one goes: its blocks on top of the journal floor
    // A refused run takes the card's older one along: the file is always the run of the card's section.
    // (stepped: checked when the file starts; its own blocks count after that)
    if (!(stepped_ && fs_.in_flight()) && !fs_.keeps_floor(packstore::kJournalFloor + std::uint32_t((total + fs::kBlockSize - 1) / fs::kBlockSize) - 1)) {
        drop_run(card_no);
        return Err::Full;
    }
    const auto p = run_path(card_no);
    const fs::Err e = stepped_ ? fs_.flight(p.data(), total, fill, ctx) : fs_.write_chunks(p.data(), total, fill, ctx);
    if (e == fs::Err::Again) return Err::Again;
    if (e == fs::Err::NoSpace) { drop_run(card_no); return Err::Full; }
    if (e != fs::Err::Ok) return Err::Flash;
    const auto ps = run_path(card_no, true);   // a new outcome starts its count again
    if (fs_.exists(ps.data())) fs_.remove(ps.data());
    if (trim) trim_runs(card_no);
    return Err::Ok;
}

std::size_t Store::run_size(std::uint16_t card_no) const {
    const auto p = run_path(card_no);
    std::size_t n = 0;
    return fs_.size_of(p.data(), n) == fs::Err::Ok && n <= kMaxRunBytes ? n : 0;
}

std::uint16_t Store::card_of(const Identity& id) const {
    ensure();
    const int i = find_entry(id, true);
    return i < 0 ? 0 : idx_[unsigned(i)].card_no;
}

std::uint16_t Store::last_run() const {
    ensure();
    int best = -1;
    fs_.list(kDir, [&](const fs::Info& f) {
        std::uint16_t no = 0;
        bool seen = false;
        if (f.dir || !run_name(f.name, no, seen) || seen) return true;
        const int k = by_no(no);
        if (k >= 0 && idx_[unsigned(k)].spec && (best < 0 || idx_[unsigned(k)].stamp > idx_[unsigned(best)].stamp)) best = k;
        return true;
    });
    return best < 0 ? 0 : idx_[unsigned(best)].card_no;
}

bool Store::run_seen(std::uint16_t card_no, RunSeen& out) const {
    out = {};
    if (run_size(card_no) == 0) return false;
    const auto p = run_path(card_no, true);
    std::array<std::uint8_t, kRunSeenBytes> b{};
    std::size_t n = 0;
    if (fs_.read_file(p.data(), b, n) == fs::Err::Ok && n == b.size()) {
        out.times = std::uint16_t(b[0] | b[1] << 8);
        out.boots = std::uint16_t(b[2] | b[3] << 8);
        out.uptime_s = detail::get32(&b[4]);
    }
    return true;
}

Err Store::bump_run(std::uint16_t card_no, std::uint16_t boots, std::uint32_t uptime_s, RunSeen& out) {
    if (!run_seen(card_no, out)) return Err::NotFound;
    if (out.times < 0xFFFF) ++out.times;
    out.boots = boots;
    out.uptime_s = uptime_s;
    const std::array<std::uint8_t, kRunSeenBytes> b{std::uint8_t(out.times), std::uint8_t(out.times >> 8), std::uint8_t(boots), std::uint8_t(boots >> 8),
                                                    std::uint8_t(uptime_s), std::uint8_t(uptime_s >> 8), std::uint8_t(uptime_s >> 16), std::uint8_t(uptime_s >> 24)};
    static_assert(kRunSeenBytes <= fs::kInlineMax, "the seen record lives in the directory, no data block");
    const auto p = run_path(card_no, true);
    return fs_.write_file(p.data(), b) == fs::Err::Ok ? Err::Ok : Err::Flash;
}

std::size_t Store::run_read(std::uint16_t card_no, std::size_t off, std::span<std::uint8_t> out) const {
    const std::size_t size = run_size(card_no);
    if (off >= size) return 0;
    if (out.size() > size - off) out = out.first(size - off);
    const auto p = run_path(card_no);
    std::size_t n = 0;
    return fs_.read_at(p.data(), std::uint32_t(off), out, n) == fs::Err::Ok ? n : 0;
}

Err Store::put_steps(std::uint16_t card_no, std::size_t n) {
    const auto srec = steps_buf().first(n);
    if (const packstore::Err e = db_.put(std::uint16_t(card_no | kStepKeyBit), srec, pack_work()); e != packstore::Err::Ok) return err_of(e);
    if (const int i = by_no(card_no); i >= 0) idx_[unsigned(i)].steps = true;
    return Err::Ok;
}

Err Store::commit_steps(std::uint16_t card_no, std::size_t n) {
    if (const Err e = put_steps(card_no, n); e != Err::Ok) return e;
    while (steps_cap_step()) {}
    return Err::Ok;
}

bool Store::steps_cap_step() {
    // Only the kMaxStepCards newest cards keep their per-step record.
    for (;;) {
        unsigned sc = 0;
        for (unsigned k = 0; k < n_; ++k) sc += idx_[k].steps && !idx_[k].staged;
        if (sc <= kMaxStepCards) return false;
        const unsigned lo = lowest(false, true);
        if (lo >= n_) return false;
        const packstore::Err e = db_.remove(std::uint16_t(idx_[lo].card_no | kStepKeyBit), pack_work());
        if (e == packstore::Err::Again) return true;
        if (e != packstore::Err::Ok && e != packstore::Err::NotFound) return false;
        idx_[lo].steps = false;
        if (e == packstore::Err::Ok) return true;   // one write a call; a record already gone costs no write: on to the next
    }
}

Err Store::set_sid(unsigned i, std::uint32_t sid) {
    Ent& e = idx_[i];
    const auto b = steps_buf();
    std::size_t n = 0;
    ListTag t;
    std::array<std::uint8_t, kSideTail> tail{};
    std::size_t tn = 0;
    if (db_.get(std::uint16_t(e.card_no | kSideKeyBit), b, n, pack_work()) == packstore::Err::Ok) {
        std::uint32_t fp = 0, old = 0;
        if (!side_decode(b.first(n), fp, old, t) || fp != e.fp) t = {};   // another card's leftover: replaced
        else if (t.clamped) return Err::Invalid;   // a legacy v1 list (3 A clamped) cannot be written again as it was
        else if (const auto sp = side_tail(b.first(n), e.fp); !sp.empty()) { tn = sp.size(); std::copy(sp.begin(), sp.end(), tail.begin()); }
    }
    t.merged = true;
    const std::size_t m = side_encode(e.fp, sid, t, b, std::span<const std::uint8_t>(tail).first(tn));
    if (m == 0) return Err::Invalid;
    if (const packstore::Err pe = db_.put(std::uint16_t(e.card_no | kSideKeyBit), b.first(m), pack_work()); pe != packstore::Err::Ok) return err_of(pe);
    e.sid = sid; e.lh = list_hash(t); e.w = t.w; e.cls = t.cls; e.listed = t.listed; e.merged = true;
    return Err::Ok;
}

bool Store::v1_side(unsigned i) const {
    std::size_t n = 0;
    ListTag t;
    std::uint32_t fp = 0, sid = 0;
    return db_.get(std::uint16_t(idx_[i].card_no | kSideKeyBit), steps_buf(), n, pack_work()) == packstore::Err::Ok &&
           side_decode(steps_buf().first(n), fp, sid, t) && fp == idx_[i].fp && t.clamped;
}

bool Store::user_name(std::uint16_t no, char* out) const {
    Card c;
    const int i = by_no(no);
    if (i < 0 || !load(idx_[unsigned(i)], c) || c.name_auto || c.name[0] == 0) return false;
    std::memcpy(out, c.name, kNameMax + 1);
    return true;
}

Err Store::merge_into(std::uint16_t src, std::uint16_t dst) {
    ensure();
    if (staged() || tag_pending_ || busy()) return Err::Busy;
    if (src == dst) return Err::Invalid;
    const int si = by_no(src), di = by_no(dst);
    if (si < 0 || di < 0) return Err::NotFound;
    const std::uint32_t ss = idx_[unsigned(si)].sid, ds = idx_[unsigned(di)].sid;
    std::uint32_t g = ds != 0 ? ds : ss;
    if (g == 0) {   // neither charger has an id: one made from dst's fingerprint (never 0)
        g = (idx_[unsigned(di)].fp * 16777619u) ^ 0x4D455247u;
        if (g == 0) g = 1;
    }
    // The lists of the merged charger: dst's group and src's group.
    const auto in = [&](const Ent& e) {
        return e.card_no == src || e.card_no == dst || (ss != 0 && e.sid == ss) || (ds != 0 && e.sid == ds) || e.sid == g;
    };
    unsigned n = 0;
    for (unsigned k = 0; k < n_; ++k) {
        if (!in(idx_[k])) continue;
        ++n;
        for (unsigned j = k + 1; j < n_; ++j)   // two entries of one key: a re-run of the same list would find either
            if (in(idx_[j]) && idx_[k].sid != 0 && idx_[j].sid != 0 && idx_[k].w != 0 && idx_[j].w != 0 && idx_[k].lh == idx_[j].lh && idx_[k].cls == idx_[j].cls) {
                K2LOG("[CARD] merge %u into %u refused: cards %u and %u are the same list and cable\n", unsigned(src), unsigned(dst),
                      unsigned(idx_[k].card_no), unsigned(idx_[j].card_no));
                return Err::Invalid;
            }
    }
    if (n > kMaxLists) {
        K2LOG("[CARD] merge %u into %u refused: %u lists, a charger keeps %u\n", unsigned(src), unsigned(dst), n, kMaxLists);
        return Err::Full;
    }
    for (unsigned k = 0; k < n_; ++k)   // a legacy v1 list cannot be written again: refused before the first write
        if (in(idx_[k]) && idx_[k].sid != g && v1_side(k)) {
            K2LOG("[CARD] merge %u into %u refused: card %u holds a v1 list\n", unsigned(src), unsigned(dst), unsigned(idx_[k].card_no));
            return Err::Invalid;
        }
    // dst first: a cut after it leaves src a row of its own, as before the merge.
    if (idx_[unsigned(di)].sid != g)
        if (const Err e = set_sid(unsigned(di), g); e != Err::Ok) return e;
    for (unsigned k = 0; k < n_; ++k)
        if (in(idx_[k]) && idx_[k].sid != g)
            if (const Err e = set_sid(k, g); e != Err::Ok) return e;
    std::array<char, kNameMax + 1> name{};
    if (!user_name(src, name.data()) && !user_name(dst, name.data())) return Err::Ok;
    return rename(dst, std::string_view(name.data()));   // the whole group: a list that already reads so is written again (a few hundred bytes)
}

}  // namespace k2::report_card
