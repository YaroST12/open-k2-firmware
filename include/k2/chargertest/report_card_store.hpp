// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Report card store: the newest card per charger, records of the packed store in /rc (k2/core/packstore.hpp) keyed by
// the card number. Pure logic over k2::fs::Fs, host-tested by tests/test_report_card_store.cpp on a RAM disk that can
// lose power at any program or erase.
//
// Record: stamp u32, then the card as k2/chargertest/report_card.hpp frames it (4 byte header, kPayload, CRC16): 260 bytes.
// A Deep card may carry its Deep block (the spec summary, the SVOOC ceiling and the per-range sweep graphs,
// k2/chargertest/report_card_deep.hpp) after the card: 260 + the block. The bytes are those of the report-card ring of older
// builds, so its records move over unchanged (adopt()). The stamp is a counter that grows with every save: newest card =
// highest stamp. A save, a re-test, a repeat replace the card's record with a new stamp; a rename keeps the stamp (the card
// keeps its place). kMaxCards = 64: saving a new charger when full removes the card with the lowest stamp after the save.
// Only the kMaxDeep newest Deep cards keep their block: a save that makes one more drops the oldest one's block (the card
// stays). A run whose results are identical to the stored card (same_results(), rule in report_card.hpp) is not stored as
// a second copy: the stored card gets its repeat count (times) and the time of the latest repeat, with a new stamp.
// A charger test's card is first staged (stage()): the store works out its number, name and run count and writes the
// record to its own file /rc.run (no database write while a run or a tool owns the link). merge() later moves it into the
// database (the database first, then the run file goes; a merge that runs twice writes the same bytes). The staged card
// reads like a stored one meanwhile; a boot merges a leftover run file.
// The PD Spec tool's result is its own section of the card: a record card_no | kSpecKeyBit (specsec::ToolResult on the wire,
// kMaxSpecStore bytes) beside the card, replaced by every tool run of that charger and independent of the charger test's saves.
// A tool run of a charger without a card makes one from the identity it brings (put_spec). Only the kMaxSpecCards newest cards
// keep it; a card's removal or eviction takes it along. Card numbers stay below kSpecKeyBit.
// The PD Spec run itself (the result blob the remote's PD_SPEC read serves, ~1-2.7 KB, over a packed record) is a plain file
// /rc/NNNN.psc beside the packed files (packstore lists only NN.pk), one per card that keeps a section, for the kMaxRuns newest:
// it goes with its card's section (a new section, eviction, removal) and a save beyond the cap drops the run of the card with the oldest
// save stamp (a card's charger-test or section save renews it). Every card with a section keeps its run (user 2026-12-19: the two
// tests write their parts alone; until then only a charger-test card did). A START of several runs (a list change, the unlock passes) puts
// each run on the card of its own list (Identity::own_list: sid, list, cable class; a new card when the charger has none for it), so every
// list's run survives; the charger keeps kMaxLists lists, the oldest of the others goes. A re-run with the same outcome is counted, not stored: /rc/NNNN.pss (RunSeen, inline,
// no data block) beside the run holds how often and when last; it goes with the run.
// The in-RAM index (fingerprint, stamp, number per card) is built on the first use and kept up to date by every write.
// One charger, several lists (k2/chargertest/list_tag.hpp): a charger whose identity is known (Identity::sid) keeps one card record per
// PDO list and cable class, up to kMaxLists, each with a sidecar record card_no | kSideKeyBit (the id, the list, the cable class). The
// entries of one sid are a group: numbers() and list() show the group once, by its representative (the list with the most power; the K2's
// Library uses numbers_with_lists(), a row for every entry), and
// order it by the group's newest save; get() and find() stay per entry; rename() takes the whole group, remove() one list (the charger goes with its last).
// The sidecar of a save is written later (flush_tag, from the idle poll): the index tags the entry at once. A card without a
// sidecar (older builds, a power cut between the card and its sidecar) is a group of one; the next run of its list adopts it.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include "k2/core/bss_zero.hpp"
#include <string_view>

#include "k2/chargertest/list_tag.hpp"
#include "k2/chargertest/report_card.hpp"
#include "k2/chargertest/report_card_deep.hpp"
#include "k2/chargertest/report_card_steps.hpp"
#include "k2/chargertest/spec_tool.hpp"
#include "k2/core/fs.hpp"
#include "k2/core/packstore.hpp"

namespace k2::report_card {

inline constexpr unsigned kMaxCards = 64;
inline constexpr std::size_t kRecBytes = 4 + kMaxRecord;                   // stamp + framed card: 260 (+ the Deep block when it has one)
inline constexpr std::size_t kMaxRec = kRecBytes + deep::kMaxBlob;
inline constexpr unsigned kMaxDeep = 12;                                    // cards that keep their Deep block (the newest)
inline constexpr unsigned kMaxStepCards = 16;                               // cards that keep their per-step record (the newest)
inline constexpr std::uint16_t kStepKeyBit = 0x8000u;                       // packstore key for a card's steps record: card_no | 0x8000
inline constexpr std::size_t kMaxStepsStore = steps::kMaxBlob < packstore::kMaxData ? steps::kMaxBlob : packstore::kMaxData;
inline constexpr std::uint16_t kSpecKeyBit = 0x4000u;                       // packstore key for a card's PD Spec section: card_no | 0x4000
inline constexpr unsigned kMaxSpecCards = 8;                                // cards that keep the PD Spec section (the newest)
static_assert(kSideProv == specsec::kToolProv, "one provenance record for both parts of a card");
inline constexpr std::size_t kMaxSpecStore = specsec::kToolRecBytes;   // the longest section: a version 7 record (a frozen version 6 is 688 B)
// Writes a section into `out` (kMaxSpecStore bytes, the store's staging buffer): its length, 0 = none.
using SpecFill = std::size_t (*)(void* ctx, std::span<std::uint8_t> out);
static_assert(kMaxSpecStore <= kMaxStepsStore, "the spec section is staged in the steps buffer");
inline constexpr unsigned kMaxRuns = 4;                                     // cards that keep their full PD Spec run file (the newest)
static_assert(kMaxRuns <= kMaxSpecCards, "a run goes with its section");
inline constexpr std::size_t kMaxRunBytes = 3072;                           // a run file's ceiling (pdspec's longest blob, checked where it is seen)
inline constexpr std::size_t kRunPathLen = 13;                              // "/rc/xxxx.psc" + NUL (and "/rc/xxxx.pss")

// How often a stored run's outcome was seen (1 = the run itself) and when last: the session boot counter and uptime (no clock).
struct RunSeen {
    std::uint16_t times = 1, boots = 0;
    std::uint32_t uptime_s = 0;
};
inline constexpr std::size_t kRunSeenBytes = 8;
inline constexpr const char* kDir = "/rc";                                  // k2-plain: fs path
inline constexpr const char* kRunPath = "/rc.run";                          // k2-plain: fs path
inline constexpr const char* kStepsRunPath = "/rc.stp";                     // k2-plain: fs path
// The work area a Store needs: the packed store's file buffer, then one record (or one steps record).
inline constexpr std::size_t kCardWork = packstore::kWork + kMaxRec;
inline constexpr std::size_t kWorkBuf = kMaxRec > kMaxStepsStore ? kMaxRec : kMaxStepsStore;
inline constexpr std::size_t kWork = packstore::kWork + kWorkBuf;
static_assert(kMaxRec <= packstore::kMaxData, "a card with its worst Deep block is one record");

enum class Err : std::uint8_t { Ok, Invalid, NotFound, Flash, Full, Busy, Again };   // Busy: the scratch arena is held, retry; Again: see stepped()

// each_row's visitor: one call per entry with its card (spec empty), one per PD Spec section (card null); card_no names the entry.
using RowVisit = void (*)(void* ctx, std::uint16_t card_no, const Card* card, std::span<const std::uint8_t> spec);

class Store {
public:
    // `work`: hands out kWork bytes the store may use during a call (the device: the scratch arena under the caller's lease).
    using Work = std::span<std::uint8_t> (*)();
    Store(fs::Fs& f, Work work) : fs_(f), work_(work), db_(f, kDir, "card", packstore::kJournalFloor) {}

    // Newest first. Returns the number of cards written to out (at most out.size()).
    std::size_t list(std::span<Card> out) const;
    // The card numbers, newest first (the order of list), without loading the cards.
    std::size_t numbers(std::span<std::uint16_t> out) const;
    bool find(std::uint32_t fp, Card& c) const;
    bool get(std::uint16_t card_no, Card& c) const;
    // Entries (cards of one list), not chargers: numbers() shows each group once (the remote's leads and Compat's picks).
    std::size_t count() const;
    // Every entry, newest first: the groups' other lists too (the shell, the card export).
    std::size_t all_numbers(std::span<std::uint16_t> out) const;
    // The Library's rows: numbers() order, each charger's lead followed by its other lists (newest first), so every entry has a row.
    // multi (kMaxCards bits, may be null): bit i set when row i belongs to a charger of several lists.
    std::size_t numbers_with_lists(std::span<std::uint16_t> out, std::uint64_t* multi = nullptr) const;
    // The list sidecar of entry `card_no`: false for a card without one.
    bool list_of(std::uint16_t card_no, std::uint32_t& sid, ListTag& t) const;
    // The entries of the group of `card_no` (itself included), newest first; 1 for a card without a sid.
    std::size_t group(std::uint16_t card_no, std::span<std::uint16_t> out) const;
    // The newest list of charger `sid` seen through the cable lane of `cls` (plain and 5 A are one, each OEM spoof its own): an OEM lane with no list falls back to the plain one; false when the group has none.
    bool last_list(std::uint32_t sid, std::uint8_t cls, ListTag& t) const;
    // The entry a run with this identity would join: the group's entry of the same list and cable class, else the card of the same
    // fingerprint. Its number, 0 when the run would make a new entry.
    std::uint16_t entry_for(const Identity& id) const;
    // Saves a finished run straight into the database: keeps the number, user name and run count of an earlier card of
    // the same charger (see inherit()). c comes back with card_no/runs/name filled in.
    Err put(Card& c);
    // The same save with the caller's buffer for the card it replaces: prev holds the stored card of the same charger when
    // `had` comes back true. `blk`: the run's Deep block (report_card::deep::build), empty for a run without one.
    // `steps_list`: the run's step list, encoded and stored under card_no | 0x8000 when non-empty and within kMaxStepsStore.
    // `prov`: the run's provenance record (provenance.hpp, kSideProv bytes), written with the sidecar (flush_tag); empty keeps the stored one.
    // kSideTail bytes: the provenance, then the charger's identity record (list_tag.hpp, a version 4 sidecar).
    Err put(Card& c, Card& prev, bool& had, std::span<const std::uint8_t> blk = {}, std::span<const ct::Step> steps_list = {},
            std::span<const std::uint8_t> prov = {}, std::uint8_t dropped = 0,
            const ct::DeepChecks* deep = nullptr);   // dropped: Evidence::plan_dropped, deep: Evidence::deep, into the steps blob
    // put() into the run file instead of the database (see the header); merge() moves it. A card still staged from an
    // earlier run is merged first.
    Err stage(Card& c, Card& prev, bool& had, std::span<const std::uint8_t> blk = {}, std::span<const ct::Step> steps_list = {},
              std::span<const std::uint8_t> prov = {}, std::uint8_t dropped = 0, const ct::DeepChecks* deep = nullptr);
    // The charger-test provenance record of `card_no` (its sidecar's, or the one waiting for flush_tag) into `out`; false when it has none.
    bool prov_of(std::uint16_t card_no, std::span<std::uint8_t, kSideProv> out) const;
    // The charger-test identity record of `card_no` (list_tag.hpp kSideIdent; a v4 sidecar's or the one waiting); false when it has none.
    bool ident_of(std::uint16_t card_no, std::span<std::uint8_t, kSideIdent> out) const;
    // The same of its PD Spec section (a version 4 section's); false for none or an older section.
    bool spec_prov(std::uint16_t card_no, std::span<std::uint8_t, kSideProv> out) const;
    bool staged() const;   // also true while a stepped merge is under way
    // The staged card into the database, then the run file goes. Ok when there was none.
    Err merge();
    // One flash write of merge(): the card, then its steps, then the run file's removal (each pass ~70-150 ms instead of one
    // pass of all three). Crash-safe like merge(): the run file goes last, so a cut restarts the merge from the card.
    Err merge_step();
    bool merging() const { return merge_no_ != 0; }
    // The Deep block stored with card `card_no` copied into `buf` (>= deep::kMaxBlob bytes): the bytes it holds, empty when
    // the card has none.
    std::span<const std::uint8_t> ext(std::uint16_t card_no, std::span<std::uint8_t> buf) const;
    // The encoded steps blob of `card_no` copied into `buf` (>= kMaxStepsStore bytes): empty when none.
    std::span<const std::uint8_t> steps_blob(std::uint16_t card_no, std::span<std::uint8_t> buf) const;
    // Decodes the steps of `card_no` into `out`; returns step count (0 when none).
    std::size_t steps(std::uint16_t card_no, std::span<ct::Step> out, ct::DeepChecks* deep = nullptr) const;
    // Copies `chunk` (of `chunk_sz` bytes) of `card_no`'s steps blob into `out`; sets `n_out` to copied bytes.
    Err steps_chunk(std::uint16_t card_no, std::uint8_t chunk, std::size_t chunk_sz, std::span<std::uint8_t> out, std::size_t& n_out) const;
    // The same over the card's Deep block (deep::build's bytes, length prefix included): NotFound when the card has none.
    Err deep_chunk(std::uint16_t card_no, std::uint8_t chunk, std::size_t chunk_sz, std::span<std::uint8_t> out, std::size_t& n_out) const;
    // The PD Spec section of the charger `seed.id.fp` names: `blob` (specsec::to_wire of a ToolResult) replaces the one stored with its
    // card (found by find_card(seed.id)). A charger without a card gets `seed` as a new card first (seed comes back with card_no / runs / name as put() fills them).
    Err put_spec(Card& seed, std::span<const std::uint8_t> blob);
    // The same with the section written by `fill` straight into the staging buffer (no copy in the caller's frame); Invalid when it
    // writes no valid section (the seed's card may have been made by then).
    Err put_spec(Card& seed, SpecFill fill, void* ctx);
    // put_spec in steps, at most one flash write a call (PdSpecSession: one write a main-loop pass). spec_card: the card the section
    // goes on, found (tagged in the index, no write) or made from `seed` (one write; the card cap it may owe is left to trim_step);
    // seed.card_no set. Busy: a staged tag was written first (its own write), call again.
    Err spec_card(Card& seed, bool& wrote);
    // The section of card `no` from `fill` (one write) and the card's older run file gone; the section cap is left to trim_step.
    Err spec_section(std::uint16_t no, SpecFill fill, void* ctx);
    // One write of the caps a stepped save owes (cards and Deep blocks, sections, run files; `keep`: the card just saved). False: none owed.
    bool trim_step(std::uint16_t keep);
    bool has_spec(std::uint16_t card_no) const;
    // Every entry's card and every PD Spec section in one pass over the database (a list page's rows: one read of each file, not
    // one get() per row). Order is file order; a card and its section come in either order.
    void each_row(RowVisit v, void* ctx) const;
    // The card whose PD Spec section was stored last (the section's sequence number; an older section without one ranks below every numbered
    // one, the newer card among those first): 0 when no card has a section.
    std::uint16_t last_spec() const;
    // The charger test's "Last result": the card of `id` (find_card) when it keeps per-step results, else the newest card (save stamp)
    // that keeps them; 0 when none does.
    std::uint16_t last_ct(const Identity& id) const;
    // The family mask of the card's section (specsec::wire_families); pdspec::kFamNew alone (no family) when it has none.
    std::uint16_t spec_families(std::uint16_t card_no) const;
    // The section of `card_no` copied into `buf` (>= kMaxSpecStore bytes): the bytes it holds, empty when none.
    std::span<const std::uint8_t> spec_blob(std::uint16_t card_no, std::span<std::uint8_t> buf) const;
    // The full PD Spec run of card `card_no` (which must keep a section: put_spec first): `total` bytes from `fill` (fs::Fs::write_chunks)
    // replace its run file; then only the kMaxRuns newest cards keep one. Invalid: no such card or section, total 0 or over kMaxRunBytes;
    // NotFound: the card has no charger test (Card::tested; only the section is kept);
    // Full: the write would leave less than the journal floor free (the card's older run goes too: the file is its section's run);
    // Flash: the write failed.
    // trim false: the run cap is left to trim_step (a stepped save).
    Err put_run(std::uint16_t card_no, std::size_t total, fs::Fs::Fill fill, void* ctx, bool trim = true);
    // The run file of `card_no`: its length (0 = none), and bytes [off, off + out.size()) of it (the count read, 0 past its end).
    // Plain file reads: no index, no work buffer.
    std::size_t run_size(std::uint16_t card_no) const;
    std::size_t run_read(std::uint16_t card_no, std::size_t off, std::span<std::uint8_t> out) const;
    // The card a PD Spec save of `id` goes to (spec_card's find_entry), 0 when none.
    std::uint16_t card_of(const Identity& id) const;
    // The newest card (save stamp) with a run file, 0 when none.
    std::uint16_t last_run() const;
    // The run of `card_no` was seen again: its count (saturating) and last time from `boots` / `uptime_s`, written; `out` the new
    // record. NotFound: the card keeps no run; Flash: the write failed.
    Err bump_run(std::uint16_t card_no, std::uint16_t boots, std::uint32_t uptime_s, RunSeen& out);
    // The seen record of a run (times 1 and no time when the run was never seen again); false when the card keeps no run.
    bool run_seen(std::uint16_t card_no, RunSeen& out) const;
    Err rename(std::uint16_t card_no, std::string_view name);
    // Fills the charger VID/PID of a card saved without one (backfill from logs); Invalid when the card already has one
    // or vid is 0 / 0xFFFF. An auto or empty name is redone from the new vid.
    Err set_id(std::uint16_t card_no, std::uint16_t vid, std::uint16_t pid);
    Err remove(std::uint16_t card_no);   // this entry (one list) only
    // Card `src` (with the other lists of its charger) joins the charger of card `dst`: one row, every list kept (no card data moves, only
    // the list sidecars take dst's stable id; dst without one gets src's, else a made-up one). The group's name: a user name, src's first.
    // dst's sidecar is written first, then src's: a cut between leaves two rows, never a loss; a merge made again finishes it.
    // Invalid: src == dst, or two of the lists are the same list through the same cable class (delete one); NotFound: no such card;
    // Full: more than kMaxLists lists; Busy: a charger-test save or its list tag is pending, or a stepped write runs.
    Err merge_into(std::uint16_t src, std::uint16_t dst);
    // A ring record of an older build (stamp, framed card, Deep block) as card `card_no`, skipped when the database holds
    // that number already (a move cut short). Records are packed into whole new files (one write per file, not per card);
    // adopt_end() writes the last one. Nothing else may run on the store between the first adopt() and adopt_end().
    Err adopt(std::uint16_t card_no, std::span<const std::uint8_t> rec);
    Err adopt_end();
    // Forget the index: the files changed underneath (the factory wipe, a migration).
    void invalidate() { valid_ = false; }
    // Boot, before any save: the packed store's settle() (a move cut short, .tmp leftovers).
    packstore::Scrub settle();
    packstore::Store& db() { return db_; }
    // Stepped mode (the PD Spec save, the charger test's merge): spec_card, spec_section, trim_step, put_run, flush_tag and merge_step
    // write their file over several calls (packstore stepped mode, fs::Fs::flight), one flash step each, and answer Again (trim_step:
    // true) until it is done; the caller makes the same call again each main-loop pass with the same inputs. The index changes only
    // when a write is done. busy(): a write is under way; nothing else may write the store meanwhile (the caller's lock). abandon()
    // drops it: the files stay as they were.
    void stepped(bool on) {
        stepped_ = on;
        db_.stepped(on);
    }
    bool busy() const { return db_.busy() || fs_.in_flight() || tag_side_done_; }
    void abandon();

private:
    // deep: the record carries a Deep block; steps: has a card_no | 0x8000 record; staged: the record is the run file's;
    // spec: has a card_no | 0x4000 record; worth: Card::worth() (a name or group results); sid, lh, w, cls: the sidecar (sid 0 = none)
    // merged: the sidecar's ListTag::merged (the entry keeps the group's sid whatever id its runs bring).
    // vid0: the card's VID when its PID is 0: ensure() derives the stable id from its sidecar's list (stable_id with a list).
    struct Ent {
        std::uint32_t fp, stamp; std::uint16_t card_no;
        bool deep : 1, steps : 1, staged : 1, spec : 1, worth : 1, tested : 1 = false, listed : 1 = false, merged : 1 = false;
        std::uint32_t sid = 0; std::uint16_t lh = 0, w = 0; std::uint8_t cls = 0; std::uint16_t vk = 0, vid0 = 0;
        // The sidecar's tag: the charger's id and what the index keeps of its list. True when it changed.
        bool tag_as(std::uint32_t id, const ListTag& t);
    };   // listed: the sidecar's EPR list was heard only (ListTag::listed); vk: vid_key of the card's own VID:PID (0 = none); 28 B as before
    static_assert(sizeof(Ent) <= 28, "the index stays 65 x 28 B");
    enum class Have : std::uint8_t { Card, Deep, Steps, Spec };   // what a cap counts: every card, or those with this record
    [[gnu::noinline]] static bool has(const Ent& e, Have what) { return !e.staged && (what == Have::Card || (what == Have::Deep ? e.deep : what == Have::Steps ? e.steps : e.spec)); }
    struct Order { std::array<std::uint8_t, kMaxCards + 1> at; unsigned n = 0; };

    fs::Fs& fs_;
    Work work_;
    // Member order is flash: the small state before the database and the index.
    // The firmware instance is a .bss singleton: zero-default fields elide redundant stores in _sub_I_65535_0.0.
    mutable bool valid_ K2_BSS_INIT(false);
    bool stepped_ K2_BSS_INIT(false);
    bool tag_pending_ K2_BSS_INIT(false);   // the staged tag's sidecar and group cap are not written yet (flush_tag)
    bool tag_side_done_ K2_BSS_INIT(false); // flush_tag: the sidecar is written, the group cap goes on (stepped mode)
    bool defer_caps_ K2_BSS_INIT(false);    // commit() leaves the card cap to trim_step (spec_card of a stepped save)
    bool prov_on_ K2_BSS_INIT(false);       // prov_ is the saved run's provenance, written with its sidecar (a charger with no stable id: its list untagged, sid 0)
    std::uint8_t prov_n_ K2_BSS_INIT(0);    // kSideProv, or kSideTail with the identity record behind it
    mutable std::uint8_t merge_ph_ K2_BSS_INIT(0);    // 1: the card caps, then the steps; 2: the steps cap, then the run file's removal
    mutable std::uint16_t merge_no_ K2_BSS_INIT(0);   // the card a stepped merge has committed (0: none); its steps and run file are next
    mutable std::uint16_t last_spec_no_ K2_BSS_INIT(0), last_spec_seq_ K2_BSS_INIT(0); // the newest section's card and its sequence number (ensure() finds them)
    std::uint16_t tag_no_ K2_BSS_INIT(0);
    mutable unsigned n_ K2_BSS_INIT(0);
    std::uint32_t tag_sid_ K2_BSS_INIT(0);
    std::size_t adopt_n_ K2_BSS_INIT(0);    // bytes of the file adopt() is packing in pack_work()
    // The list of the run being saved (prepare()/put_spec() take it from Identity::list), written as the entry's sidecar once its record is.
    K2_BSS_OBJ(ListTag, tag_);
    mutable packstore::Store db_;
#ifdef __arm__
    union { mutable std::array<Ent, kMaxCards + 1> idx_; };   // + 1: the staged card of a new charger before its merge
#else
    mutable std::array<Ent, kMaxCards + 1> idx_;              // + 1: the staged card of a new charger before its merge
#endif
    std::array<std::uint8_t, kSideTail> prov_ K2_BSS_ZERO;
    std::span<const std::uint8_t> prov_tail() const { return std::span<const std::uint8_t>(prov_).first(prov_n_); }

    std::span<std::uint8_t> pack_work() const { return work_().first(packstore::kWork); }
    std::span<std::uint8_t> rec_buf() const { return work_().subspan(packstore::kWork, kMaxRec); }
    std::span<std::uint8_t> steps_buf() const { return work_().subspan(packstore::kWork, kMaxStepsStore); }
    int by_fp(std::uint32_t fp) const;
    // The card of a charger: its fingerprint's, else the alternate's (the PDO0 DRD bit toggled); when both are cards the primary wins
    // unless it is an empty shell (no name, no results) and the alternate is not. -1 = none.
    int find_card(const Identity& id) const;
    int by_no(std::uint16_t no) const;
    // The entry of a run with this identity (see entry_for()); -1 = a new one. A charger known by its VID:PID (Identity::sid) is never
    // given another charger's card for a shared list. spec (a PD Spec save): any list of the charger joins its card, the charger test's first.
    int find_entry(const Identity& id, bool spec = false) const;
    // Entry e is of the charger the run names: its sidecar's stable id, else (a card with no sidecar) the VID:PID on the card (vk).
    bool of_charger(const Ent& e, std::uint32_t sid, std::uint16_t vk) const { return e.sid != 0 ? e.sid == sid : vk != 0 && e.vk == vk; }
    // Entry i leads its group (the most power, then the newest): numbers() shows it for the group.
    bool is_rep(unsigned i) const;
    int rep_of(std::uint32_t sid) const;
    std::uint32_t group_stamp(unsigned i) const;
    unsigned group_size(std::uint32_t sid) const;
    void set_tag(const Identity& id);
    // A run joining entry i that merge_into put in another charger's group: the run's tag takes the group's sid (the merge stays).
    void adopt_group(unsigned i);
    // The run's sidecar for card `no` (kept in tag_), the entry's index fields, then the group cap. Ok when there is no list to tag.
    Err apply_tag(std::uint16_t no);
public:
    // Writes the staged tag's sidecar record and trims the group to kMaxLists: one flash write, called from the idle poll (and first
    // thing by the writes that would replace the tag). Ok when nothing is staged.
    Err flush_tag();
    bool tag_pending() const { return tag_pending_; }
private:
    Err tag_cap();   // flush_tag's group cap (one drop a call in stepped mode)
private:
    // Entry i out of the database (card, steps, section, sidecar) and the index.
    Err drop_entry(unsigned i);
    // Entry i's sidecar rewritten with stable id `sid`, marked merged (its list, class and tail kept; a card without one gets an empty list).
    [[gnu::noinline]] Err set_sid(unsigned i, std::uint32_t sid);
    // The user-given name of card `no` into out (kNameMax + 1); false when its name is automatic or empty.
    [[gnu::noinline]] bool user_name(std::uint16_t no, char* out) const;
    [[gnu::noinline]] bool v1_side(unsigned i) const;   // entry i's sidecar is a legacy v1 list (3 A clamped)
    Err rename_one(std::uint16_t card_no, std::string_view name);
    Err rewrite(unsigned i, const Card& c);   // re-encode card idx_[i] in place: the stamp and the block stay
    // The entry with the lowest stamp among those that have `what` (n_ when none); card `keep` is never the one.
    unsigned lowest(Have what, std::uint16_t keep = 0) const;
    unsigned count(Have what) const;
    // One step of a record cap (steps, PD Spec sections): the oldest cards over `cap` lose the record, one database write a call.
    [[gnu::noinline]] bool record_cap_step(Have what, unsigned cap, std::uint16_t keep = 0);
    // Card `no`'s sidecar, read into steps_buf(); empty when it has none.
    [[gnu::noinline]] std::span<const std::uint8_t> side(std::uint16_t no) const;
    Err db_put(unsigned key, std::span<const std::uint8_t> rec);
    Order order() const;
    // Reads the record of e into rec_buf(); its length (0 when it does not read).
    std::size_t raw(const Ent& e) const;
    bool load(const Ent& e, Card& c) const;
    // One record (stamp, card, block) into the index; noinline: the decoded Card lives on this frame only.
    [[gnu::noinline]] bool index(std::span<const std::uint8_t> rec, bool staged, std::uint16_t key) const;
    void ensure() const;
    // Works out the save (number, runs, name, repeat) and builds its record in rec_buf(); returns its length (0: Invalid).
    [[gnu::noinline]] std::size_t prepare(Card& c, Card& prev, bool& had, std::span<const std::uint8_t> blk, std::span<const std::uint8_t> prov);
    // The record in rec_buf()[0, n) into the database, then the cap and the Deep-block cap.
    Err commit(std::uint16_t key, std::size_t n);
    Err put_rec(std::uint16_t key, std::size_t n);   // commit without the caps
    // One step of the card cap or the Deep-block cap (one database write); false: nothing over, or a write failed.
    bool cap_step();
    // Commits the steps blob in rec_buf()[0, n) under key | kStepKeyBit and enforces kMaxStepCards.
    Err commit_steps(std::uint16_t card_no, std::size_t n);
    Err put_steps(std::uint16_t card_no, std::size_t n);   // commit_steps without the cap
    bool steps_cap_step();   // one step of the kMaxStepCards cap, as cap_step()
    // Commits the section in steps_buf()[0, n) under card_no | kSpecKeyBit and enforces kMaxSpecCards.
    Err commit_spec(std::uint16_t card_no, std::size_t n);
    bool spec_cap_step(std::uint16_t keep);   // one removal of the kMaxSpecCards cap (the section and its run); false when none owed
    Err spec_card(Card& seed, bool& wrote, bool defer);
    bool trim_runs_step(std::uint16_t keep) const;   // one run file (or an orphan's) over the kMaxRuns cap gone; false when none
    Err drop_run(std::uint16_t card_no) const;   // its run file and seen record gone (Ok when it had none)
    // Run files beyond kMaxRuns (the lowest card stamps first, `keep` never) and those of no card or no section, removed.
    void trim_runs(std::uint16_t keep) const;
};

}  // namespace k2::report_card
