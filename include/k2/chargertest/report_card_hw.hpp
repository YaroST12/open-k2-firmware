// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Report card store bound to the real volume (src/chargertest/report_card_hw.cpp): the packed store in /rc
// (k2/chargertest/report_card_store.hpp). Every call runs from the main loop (never from an ISR) and leases the scratch arena
// for the store's work area. Saves are refused until open() (the boot moved the cards of an older ring layout over).
#pragma once
#include "k2/chargertest/card_lock.hpp"
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

#include "k2/chargertest/report_card.hpp"
#include "k2/chargertest/report_card_store.hpp"
#include "k2/chargertest/report_card_deep.hpp"
#include "k2/chargertest/report_card_steps.hpp"
#include "k2/core/packstore.hpp"
#include "k2/core/scratch.hpp"

namespace k2::report_card::hw {

std::size_t list(std::span<Card> out);          // newest first
std::size_t numbers(std::span<std::uint16_t> out);   // card numbers, newest first
std::size_t all_numbers(std::span<std::uint16_t> out);   // every entry: the groups' other lists too (Store::all_numbers)
std::size_t numbers_with_lists(std::span<std::uint16_t> out, std::uint64_t& multi);   // Store::numbers_with_lists: the Library's rows
bool list_of(std::uint16_t card_no, std::uint32_t& sid, ListTag& t);   // Store::list_of
std::size_t group(std::uint16_t card_no, std::span<std::uint16_t> out);   // Store::group
bool last_list(std::uint32_t sid, std::uint8_t cls, ListTag& t);   // Store::last_list: the START warning compares against it
std::uint16_t entry_for(const Identity& id);                       // Store::entry_for: lead card_no matching id, or 0
// Loads card_no's ListTag (unclamping legacy v1 via Card if needed) into pd::SourceCaps (PD PDOs only) and rated pdp_w.
bool load_caps(std::uint16_t card_no, pd::SourceCaps& out, std::uint16_t& pdp_w);
std::uint32_t generation();                      // bumped by every successful write
bool find(std::uint32_t fp, Card& c);
bool get(std::uint16_t card_no, Card& c);
Err put(Card& c);                                // see Store::put
// A finished run's card: staged into its run file (Store::stage), merged into the database by poll() once the link is
// quiet. prev/had: the card it replaces; blk: a Deep run's block. Busy: the scratch arena is held, the caller retries.
Err put(Card& c, Card& prev, bool& had, std::span<const std::uint8_t> blk = {}, std::span<const ct::Step> steps_list = {},
        std::span<const std::uint8_t> prov = {}, std::uint8_t dropped = 0, const ct::DeepChecks* deep = nullptr);
// The charger-test provenance record of a card (Store::prov_of); false when it has none or the arena is held.
bool prov_of(std::uint16_t card_no, std::span<std::uint8_t, kSideProv> out, bool spec = false);   // spec: the PD Spec section's
// The charger-test identity record of a card (Store::ident_of); false when it has none or the arena is held.
bool ident_of(std::uint16_t card_no, std::span<std::uint8_t, kSideIdent> out);
// Where ext() puts the Deep block in the scratch arena: past the store's work area (its read lands there) and past a share's
// steps blob (encoded at the arena start after the read), so a share stages both under one lease.
inline constexpr std::size_t kExtOff = kWork > steps::kMaxBlob ? kWork : steps::kMaxBlob;
static_assert(kExtOff + deep::kMaxBlob <= scratch::kSize, "a card's Deep block and a share's steps blob fit the scratch arena");
// The Deep block stored with a card, copied into the scratch arena at kExtOff: valid only under the caller's lease, which it
// needs (without one: a [CARD] line and empty). Empty when none.
std::span<const std::uint8_t> ext(std::uint16_t card_no);
// The encoded per-step blob copied into `buf` (>= kMaxStepsStore bytes), empty when none.
std::span<const std::uint8_t> steps_blob(std::uint16_t card_no, std::span<std::uint8_t> buf);
// Decodes the per-step record of `card_no` into `out`; returns step count (0 when none).
std::size_t steps(std::uint16_t card_no, std::span<ct::Step> out, ct::DeepChecks* deep = nullptr);   // deep: the blob's Deep checks
// Copies one chunk of `card_no`'s steps blob into `out`.
Err steps_chunk(std::uint16_t card_no, std::uint8_t chunk, std::size_t chunk_sz, std::span<std::uint8_t> out, std::size_t& n_out);
Err deep_chunk(std::uint16_t card_no, std::uint8_t chunk, std::size_t chunk_sz, std::span<std::uint8_t> out, std::size_t& n_out);
// The PD Spec tool's section (Store::put_spec): written into the database at once (the tool has ended its run), refused while a
// charger test or tool owns the link (poll's `may_write`; Flash) and while the scratch arena is held (Busy: retry).
Err put_spec(Card& seed, std::span<const std::uint8_t> blob);
Err put_spec_fill(Card& seed, SpecFill fill, void* ctx);   // the same, the section written by `fill` into the store's staging buffer
// The same save in steps, at most one flash write a call (Store::spec_card / spec_section / trim_step), under put_spec's rules.
// trim_step: Ok = one cap written (or under way), NotFound = none owed. Inside a Scope each write goes over several calls, one flash
// step a call (Store::stepped): Again until it is done, the same call (same inputs) made again the next pass.
Err spec_card(Card& seed, bool& wrote);
Err spec_section(std::uint16_t card_no, SpecFill fill, void* ctx);
Err trim_step(std::uint16_t keep);
bool has_spec(std::uint16_t card_no);
bool each_row(RowVisit v, void* ctx);   // Store::each_row; false when the scratch arena is held (nothing visited)
// The card whose section was stored last (Store::last_spec; 0 = no card has one). False: the scratch arena is held, ask again later.
bool last_spec(std::uint16_t& card_no);
// The charger test's "Last result" card (Store::last_ct; 0 = none). False: the scratch arena is held, ask again later.
bool last_ct(const Identity& id, std::uint16_t& card_no);
bool writable();   // put_spec would be tried now: the volume is open, the link quiet (poll's `may_write`), the arena free (no log line, no write)
// The full PD Spec run of a card with a section (Store::put_run), under the same rules as put_spec (Flash: not now, retry; Busy: the arena).
// trim false: the run cap is left to trim_step.
Err put_run(std::uint16_t card_no, std::size_t total, fs::Fs::Fill fill, void* ctx, bool trim = true);
// The run file of `card_no` (Store::run_size / run_read; plain file reads, no arena): 0 when none or the volume is not open.
std::size_t run_size(std::uint16_t card_no);
std::size_t run_read(std::uint16_t card_no, std::size_t off, std::span<std::uint8_t> out);
// The family mask of the card's section (Store::spec_families). False: the arena is held, ask again later.
bool spec_families(std::uint16_t card_no, std::uint16_t& families);
// The card a save of `id` goes to (Store::card_of; card_no 0 = none). False: the arena is held or the volume is not open, ask again.
bool card_of(const Identity& id, std::uint16_t& card_no);
// The newest card with a run file (Store::last_run; 0 = none). False: the arena is held, ask again later.
bool last_run(std::uint16_t& card_no);
// The seen record of `card_no`'s run (Store::run_seen; a plain read, no arena): false when it keeps none or the volume is not open.
bool run_seen(std::uint16_t card_no, RunSeen& out);
// The run of `card_no` seen again (Store::bump_run, stamped with context()), under put_run's rules; `out` the new count.
Err bump_run(std::uint16_t card_no, RunSeen& out);
// The section of `card_no` copied into `buf` (>= kMaxSpecStore bytes): the bytes it holds, 0 when none.
std::size_t spec_blob(std::uint16_t card_no, std::span<std::uint8_t> buf);
Err rename(std::uint16_t card_no, std::string_view name);
Err remove(std::uint16_t card_no);
Err set_id(std::uint16_t card_no, std::uint16_t vid, std::uint16_t pid);   // Store::set_id
Err merge_into(std::uint16_t src, std::uint16_t dst);                      // Store::merge_into (Busy while a save is pending)
Context context();                               // firmware hash, boot counter and uptime for a new card
// Main loop: merges a staged card when `may_write` (no charger test, no PD Stress run, a quiet PD link) and the scratch
// arena is free. True when it wrote (one flash write a pass): the main loop keeps the other quiet-time writers for the next pass.
// `pass_taken`: an earlier writer of this pass touched the flash: no write now, `may_write` still gates the user's renames
// and deletes. (No caller passes it since the Black Box stopped writing flash.)
bool poll(bool may_write, bool pass_taken = false);
// Boot (k2::fs::open_stores): saves allowed from now on (`ready`), a leftover run file merged.
void open(bool ready);
bool ready();
bool full();   // the staged card waits: its merge was refused for room
// The memory readout: cards and the volume blocks their files take, a staged card waiting.
struct Info {
    std::uint16_t cards = 0, blocks = 0;
    bool staged = false;
};
Info info();
// The writer lock of the stepped writes (k2/chargertest/card_lock.hpp). A write that takes several calls (the PD Spec save's, the
// charger test's merge) is its owner's until done: every other write answers as for a held arena (Busy, Flash) meanwhile; reads go
// on (they see the committed files). An owner that makes no call for kStaleMs loses it: the next other write drops it (abandon: the
// files stay as they were, the owner's next call starts it again).
using report_card::Owner;
class Scope {   // the calls of `o` until the scope ends: stepped writes, past o's own lock
public:
    explicit Scope(Owner o);
    ~Scope();
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
};
bool busy();                          // a stepped write is under way
void abandon(Owner o = Owner::None);  // drops o's write under way (None: anyone's), the files as they were; logged
// The store itself, for the remote scrub/check ops (under the caller's lease) and the ring move at boot.
Store& store();
std::span<std::uint8_t> work();

}  // namespace k2::report_card::hw
