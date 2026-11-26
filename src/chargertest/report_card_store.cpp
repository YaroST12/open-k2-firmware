// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/chargertest/report_card_store.hpp"

namespace k2::report_card {

namespace {
Err err_of(packstore::Err e) {
    return e == packstore::Err::Ok ? Err::Ok : e == packstore::Err::NotFound ? Err::NotFound
           : e == packstore::Err::Full || e == packstore::Err::Floor ? Err::Full : Err::Flash;
}
// The card of a record (stamp, framed card): its payload starts after the stamp and the 4 byte record header.
std::span<const std::uint8_t> payload(std::span<const std::uint8_t> rec) { return rec.subspan(8, kPayload); }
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

Err Store::put(Card& c) {
    Card prev;
    bool had = false;
    return put(c, prev, had);
}

Err Store::put(Card& c, Card& prev, bool& had, std::span<const std::uint8_t> blk) {
    const std::size_t n = prepare(c, prev, had, blk);
    return n == 0 ? Err::Invalid : commit(c.card_no, n);
}

Err Store::stage(Card& c, Card& prev, bool& had, std::span<const std::uint8_t> blk) {
    // One run file: a card still staged from an earlier run (no quiet link since) goes into the database first.
    if (staged())
        if (const Err e = merge(); e != Err::Ok) return e;
    const std::size_t n = prepare(c, prev, had, blk);
    if (n == 0) return Err::Invalid;
    const auto rec = rec_buf().first(n);
    const fs::Err e = fs_.write_file(kRunPath, rec);
    if (e != fs::Err::Ok) return e == fs::Err::NoSpace ? Err::Full : Err::Flash;
    index(rec, true, c.card_no);
    return Err::Ok;
}

bool Store::staged() const {
    ensure();
    for (unsigned i = 0; i < n_; ++i)
        if (idx_[i].staged) return true;
    return false;
}

Err Store::merge() {
    ensure();
    int s = -1;
    for (unsigned i = 0; i < n_; ++i)
        if (idx_[i].staged) s = int(i);
    if (s < 0) {
        fs_.remove(kRunPath);   // a run file that does not read as a card
        return Err::Ok;
    }
    const std::size_t n = raw(idx_[unsigned(s)]);
    if (n == 0) return Err::Flash;
    if (const Err e = commit(idx_[unsigned(s)].card_no, n); e != Err::Ok) return e;
    const fs::Err r = fs_.remove(kRunPath);
    return r == fs::Err::Ok || r == fs::Err::NotFound ? Err::Ok : Err::Flash;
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

Err Store::rename(std::uint16_t card_no, std::string_view name) {
    if (!valid_name(name)) return Err::Invalid;
    ensure();
    const int i = by_no(card_no);
    Card c;
    if (i < 0 || !load(idx_[unsigned(i)], c)) return Err::NotFound;
    set_name(c, name);
    c.name_auto = false;
    const Ent e = idx_[unsigned(i)];
    const std::size_t n = raw(e);   // the stamp and the block stay
    if (n == 0) return Err::Flash;
    encode_card(rec_buf().subspan(4), c);
    if (!e.staged) return commit(card_no, n);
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
    const Ent e = idx_[unsigned(i)];
    const std::size_t n = raw(e);   // the stamp and the block stay, as for a rename
    if (n == 0) return Err::Flash;
    encode_card(rec_buf().subspan(4), c);
    if (!e.staged) return commit(card_no, n);
    if (fs_.write_file(kRunPath, rec_buf().first(n)) != fs::Err::Ok) return Err::Flash;
    return Err::Ok;
}

Err Store::remove(std::uint16_t card_no) {
    ensure();
    const int i = by_no(card_no);
    if (i < 0) return Err::NotFound;
    if (idx_[unsigned(i)].staged && fs_.remove(kRunPath) != fs::Err::Ok) return Err::Flash;
    const packstore::Err e = db_.remove(card_no, pack_work());   // a staged re-test: its older record too
    if (e != packstore::Err::Ok && e != packstore::Err::NotFound) return err_of(e);
    idx_[unsigned(i)] = idx_[--n_];
    return Err::Ok;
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

int Store::by_no(std::uint16_t no) const {
    for (unsigned i = 0; i < n_; ++i)
        if (idx_[i].card_no == no) return int(i);
    return -1;
}

unsigned Store::lowest(bool deep_only) const {
    unsigned lo = n_;
    for (unsigned i = 0; i < n_; ++i) {
        if (idx_[i].staged || (deep_only && !idx_[i].deep)) continue;
        if (lo == n_ || idx_[i].stamp < idx_[lo].stamp) lo = i;
    }
    return lo;
}

Store::Order Store::order() const {
    Order o;
    for (unsigned i = 0; i < n_; ++i) {
        unsigned j = o.n++;
        for (; j > 0 && idx_[o.at[j - 1]].stamp < idx_[i].stamp; --j) o.at[j] = o.at[j - 1];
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
    const Ent e{c.id.fp, detail::get32(rec.data()), key, deep, staged};
    if (const int i = by_fp(e.fp); i >= 0) idx_[unsigned(i)] = e;
    else if (const int j = by_no(key); j >= 0) idx_[unsigned(j)] = e;   // a number holds one card
    else if (n_ < idx_.size()) idx_[n_++] = e;
    else if (const unsigned lo = lowest(false); lo < n_ && e.stamp > idx_[lo].stamp) idx_[lo] = e;
    return true;
}

void Store::ensure() const {
    if (valid_) return;
    n_ = 0;
    db_.each(pack_work(), [this](std::uint16_t key, std::span<const std::uint8_t> rec) {
        index(rec, false, key);
        return true;
    });
    std::size_t n = 0;
    if (fs_.read_file(kRunPath, rec_buf(), n) == fs::Err::Ok && n >= kRecBytes)
        index(rec_buf().first(n), true, detail::get16(rec_buf().data() + 16));   // the card's number: payload byte 8
    valid_ = true;
}

[[gnu::noinline]] std::size_t Store::prepare(Card& c, Card& prev, bool& had, std::span<const std::uint8_t> blk) {
    had = false;
    if (c.id.fp == 0) return 0;
    ensure();
    const int i = by_fp(c.id.fp);
    if (i >= 0) had = load(idx_[unsigned(i)], prev);   // rec_buf() holds the stored record now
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
            c.runs = prev.runs == 0xFFFF ? prev.runs : std::uint16_t(prev.runs + 1);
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
    return n;
}

Err Store::commit(std::uint16_t key, std::size_t n) {
    const auto rec = rec_buf().first(n);
    if (const packstore::Err e = db_.put(key, rec, pack_work()); e != packstore::Err::Ok) return err_of(e);
    index(rec, false, key);
    // The cap: the card with the lowest stamp goes (a cut before this leaves 65, which the next save trims).
    while (n_ > kMaxCards) {
        const unsigned lo = lowest(false);
        if (lo >= n_) break;
        if (const packstore::Err e = db_.remove(idx_[lo].card_no, pack_work()); e != packstore::Err::Ok && e != packstore::Err::NotFound) break;
        idx_[lo] = idx_[--n_];
    }
    // Only the kMaxDeep newest Deep cards keep their block.
    for (;;) {
        unsigned deep = 0;
        for (unsigned k = 0; k < n_; ++k) deep += idx_[k].deep && !idx_[k].staged;
        if (deep <= kMaxDeep) break;
        const unsigned lo = lowest(true);
        if (lo >= n_ || raw(idx_[lo]) == 0) break;
        if (db_.put(idx_[lo].card_no, rec_buf().first(kRecBytes), pack_work()) != packstore::Err::Ok) break;
        idx_[lo].deep = false;
    }
    return Err::Ok;
}

}  // namespace k2::report_card
