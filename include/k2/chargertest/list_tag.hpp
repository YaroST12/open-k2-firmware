// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// A charger's PDO list as the report cards compare it, and the stable id that ties its lists to one card. Pure logic, host-tested
// by tests/test_list_tag.cpp.
//
// One charger lists different PDOs with the port it shares power with and the cable it sees (a 65 W list, then 45 W with a second
// device on the other port; 20 V 3 A, then 3.25 A behind a 5 A cable). The card store keeps one result per list (Store, a group of
// entries sharing the stable id `sid`); this header says what "the same list" means and what to show when two differ.
//   - normalise(): the volatile flags of a fixed PDO are masked and the currents clamped at 3 A, so a cable alone never makes a
//     new list (the cable class is a separate key). EPR AVS stays as listed.
//   - stable_id(): VID/PID (an unlisted-chip VID needs the PID and the XID too), never the PDP: that follows the list. PID 0 and no XID:
//     the VID and the normalised SPR list.
//   - the sidecar: a card's list, the id and the cable class in one small record (key card_no | kSideKeyBit, a CRC from the packstore).
//     Its tail after the list: v3 the run's provenance (kSideProv), v4 that and the charger's Discover Identity record (kSideIdent).
//     v5: the v4 layout; a run that entered EPR keeps the whole EPR_Source_Capabilities (1-7 SPR, empty slots included, 8-11 EPR).
//     Header byte 3 bit 0 (0 before): the EPR list was heard in SPR mode only (EPR_Get_Source_Cap, "listed only"); 0 = entered.
//     Bit 1: the entry was merged into its charger's group by hand (ListTag::merged; older builds ignore it).
//   - the list key (same_list, list_hash, diff_lists, make_warn) is the SPR part alone (1-7, trailing empty slots out): an EPR run of a
//     charger is the same list as its SPR-only runs and its live Source_Caps.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "k2/chargertest/report_card.hpp"
#include "k2/pd/pd.hpp"
#include "k2/pd/pd_probe.hpp"

namespace k2::report_card {

inline constexpr std::uint16_t kSideKeyBit = 0xC000u;   // packstore key of a card's list sidecar: card_no | 0xC000 (both flag bits, so test it before kStepKeyBit)
inline constexpr unsigned kMaxLists = 3;                // lists (entries) one charger keeps
inline constexpr unsigned kClampMa = 3000;              // currents above this are cable, not charger
inline constexpr std::size_t kSideHead = 14;
inline constexpr std::size_t kSideMax = kSideHead + 4 * pd::kMaxPdos;
inline constexpr std::size_t kSideProv = 30;            // version 3: the run's provenance record behind the list (provenance::kBytes)
inline constexpr std::size_t kSideMaxV3 = kSideMax + kSideProv;
// Version 4 adds the charger's identity record after the provenance:
//   0 u8 version (1)   1 u8 outcome (pd::IdOut)   2 u8 VDOs kept (0..6, only for Ack)   3 u8 0   4 u32 x 6 the ACK's VDOs, little endian
// (ID header, Cert Stat, Product VDO, product-type VDOs).
inline constexpr std::size_t kSideIdent = 4 + 4 * pd::kIdVdos;
inline constexpr std::size_t kSideTail = kSideProv + kSideIdent;   // a v4 sidecar's tail: provenance, then identity
inline constexpr std::size_t kSideMaxV4 = kSideMax + kSideTail;
inline constexpr std::uint8_t kIdentVersion = 1;
inline constexpr unsigned kSprSlots = 7;                // EPR_Source_Capabilities positions 1-7 are the SPR part

// Cable classes: what the run could draw through. 0 none or 3 A, 1 5 A or EPR, 2 the Xiaomi 6 A spoof, 3 the OnePlus spoof,
// 4 the Lenovo slim-tip identity.
inline constexpr std::uint8_t kClsPlain = 0, kClsFiveA = 1, kClsXiaomi = 2, kClsOnePlus = 3, kClsLenovo = 4;

struct ListTag {
    std::uint8_t n = 0;
    std::uint8_t cls = 0;                       // cable class (not part of same_list(), part of the entry key)
    std::uint16_t w = 0;                        // the list's largest power in watts, currents unclamped
    std::array<std::uint32_t, pd::kMaxPdos> pdo{};   // raw PDO words (v2); normalised on the fly by same_list/list_hash/diff_lists/make_warn
    bool clamped = false;                       // true when decoded from a legacy v1 sidecar (3 A-clamped)
    bool listed = false;                        // n > 7 heard in SPR mode only, never entered (not part of same_list())
    bool merged = false;                        // the entry joined its charger by Store::merge_into: its sid is the group's, not its own (header byte 3 bit 1)
    bool same_list(const ListTag& o) const;
};

// The SPR part of a list: its first kSprSlots words less the trailing empty slots (the whole list when it is SPR only).
unsigned spr_count(const ListTag& t);

// A run that entered EPR (`caps` the live list), or heard the list in SPR mode (`listed`, `caps` the EPR_Get_Source_Cap answer).
// Kept: `list` (the run's start list) became the whole EPR list (w over all of it, cls kept, marked `listed`); Differs: a complete EPR
// list whose SPR part is not `list` (left as it was; the caller logs it); None: not a complete EPR list, or `list` is already whole
// (an entered list replaces a listed one, never the reverse).
enum class EprTake : std::uint8_t { None, Kept, Differs };
EprTake take_epr(ListTag& list, const pd::SourceCaps& caps, bool listed = false);
// A save of the list `stored` holds whole, without EPR words (a Light run, a PD Spec save) or only listed over a stored entered one:
// `now` takes the stored words (true).
bool keep_epr(ListTag& now, const ListTag& stored);

// Best-effort unclamp of a legacy v1 (3 A-clamped) ListTag using the saved Card's APDO ranges and fixed current/power.
// No-op when !t.clamped.
void unclamp_v1(ListTag& t, const Card& c);
// Decodes a ListTag's PDO words into a pd::SourceCaps (valid = false when t.n == 0).
void to_source_caps(const ListTag& t, pd::SourceCaps& out, std::uint8_t spec_rev = 2);

// A normalised PDO word (see the header).
std::uint32_t normalise(std::uint32_t raw);
// The list of the first `n` PDOs of `pdos` (`w` from their max_mw).
ListTag make_list(std::span<const pd::Pdo> pdos, unsigned n, std::uint8_t cls);
// 16 bit hash of the normalised words (the index key with the cable class).
std::uint16_t list_hash(const ListTag& t);
std::uint8_t cable_class(const Cable& c);
// The stable id of a charger from its identity: 0 = not known. `weak`: the VID is a chip or cable maker's (pd::vendor_find), shared by many products.
// PID 0 and no XID (a strong or a shared VID): the VID and the normalised SPR part of `list` (cable-independent: a 3 A and a 5 A run of
// one charger give one id; two models of one vendor split by their lists); no list: 0.
std::uint32_t stable_id(std::uint16_t vid, std::uint16_t pid, std::uint32_t xid, bool weak, const ListTag* list = nullptr);

// The sidecar names the fingerprint of its card: one left behind by a cut (its card removed, the number used again) never tags another card.
// `prov` (kSideProv bytes, else empty) makes a version 3 sidecar; side_decode hands it back in `prov` (empty for a v1 / v2 one). A sidecar with
// sid 0 carries the provenance alone (a charger with no stable id).
// `prov` of kSideTail bytes (provenance, then identity) makes a version 4 one.
std::size_t side_encode(std::uint32_t fp, std::uint32_t sid, const ListTag& t, std::span<std::uint8_t> out, std::span<const std::uint8_t> prov = {});
bool side_decode(std::span<const std::uint8_t> in, std::uint32_t& fp, std::uint32_t& sid, ListTag& t, std::span<const std::uint8_t>* prov = nullptr);
// The provenance of a version 3 sidecar of card `fp` (empty for an older one, another card's or a damaged one).
std::span<const std::uint8_t> side_prov(std::span<const std::uint8_t> in, std::uint32_t fp);
// The whole tail after the list (kSideProv for v3, kSideTail for v4; empty for v1 / v2, another card's or a damaged one).
std::span<const std::uint8_t> side_tail(std::span<const std::uint8_t> in, std::uint32_t fp);
// The identity record of a version 4 sidecar of card `fp` (kSideIdent bytes), else empty.
std::span<const std::uint8_t> side_ident(std::span<const std::uint8_t> in, std::uint32_t fp);
// The identity record (kSideIdent bytes): outcome, then the VDOs of an Ack (n at most pd::kIdVdos; ignored for another outcome).
void ident_encode(pd::IdOut out, std::span<const std::uint32_t> vdos, std::span<std::uint8_t, kSideIdent> rec);
// Card `fp`'s stored sidecar in buf[0, n) made version 3 with `prov` in place (version 4 when `prov` is a kSideTail tail), its list
// untouched: the new length; 0 = not this card's (or damaged); -1 = a legacy v1 list (3 A clamped, which a v3 cannot say), left alone.
// `buf` holds kSideMaxV4 bytes.
int side_with_prov(std::span<std::uint8_t> buf, std::size_t n, std::uint32_t fp, std::span<const std::uint8_t> prov);

// What changed between the last list and this one: the first changed position (-1 = none) and how many more.
struct ListDiff { int at = -1; unsigned more = 0; };
ListDiff diff_lists(const ListTag& last, const ListTag& now);
// One PDO as a short label: "20V 3A", "PPS 3.3-21V 3A", "AVS 15-20V 3A", "EPR 28V 140W"; the length (0 for an empty slot). `cap` >= 24.
std::size_t describe_pdo(std::uint32_t word, char* out, std::size_t cap);

// The START warning: what to say when the list now offered differs from the card's last one. Two lines of at most kWarnChars (the 208 px body at
// 8 px a character, less its margin); the page pins the fit with a static_assert on the worst case.
inline constexpr std::size_t kWarnChars = 25;
struct ListWarn {
    std::uint16_t last_w = 0, now_w = 0;     // the largest power of each list
    std::uint32_t last_pdo = 0, now_pdo = 0; // the changed PDO with the most power (normalised words; 0 = no PDO there)
    std::uint8_t more = 0;                   // the other changed PDOs
};
// The maximum power of a normalised PDO word in mW (currents as normalised, so within 3 A); 0 for a variable PDO.
std::uint32_t pdo_mw(std::uint32_t word);
// True when `now` is `last` plus programmable PDOs only: every word of last's SPR part is in now's, in order, and every extra one is an APDO
// (pattern extra-apdo-on-get-source-cap: the OnePlus 120W lists PPS 5-5.9V 3A more when asked on a held contract than at its attach).
// No firmware caller since the Then PD Spec chain left (2026-12-19): kept with its test for the pattern.
bool adds_apdos_only(const ListTag& last, const ListTag& now);
// False when the lists are the same list (nothing to warn about).
bool make_warn(const ListTag& last, const ListTag& now, ListWarn& w);
// "45W now, 65W last time" (power changed), else "List differs from last"; the length. `cap` >= kWarnChars + 1.
std::size_t warn_head(const ListWarn& w, char* out, std::size_t cap);
// "20V 3A -> 20V 2.25A", or the new PDO alone when the pair would not fit; " +N" for the changes after the first when it fits.
std::size_t warn_pair(const ListWarn& w, char* out, std::size_t cap);   // bytes; the arrow takes 3 bytes for one cell (kWarnBytes)
inline constexpr std::size_t kWarnBytes = kWarnChars + 2;

}  // namespace k2::report_card
