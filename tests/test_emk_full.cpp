// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// A full cable read kept as the answers of a saved clone (k2/pd/emk_full.hpp): the rows built from what the cable said, in order
// (SOP' SVIDs, its modes, SOP'' identity, SVIDs, modes), the cut to the eight a clone holds, the way back to the read, and the
// two block tests the library's duplicate rule uses.
#include <array>
#include <cstring>
#include <vector>

#include "k2/pd/emk_full.hpp"
#include "test_util.h"

using namespace k2;
using cable_full::Full;

namespace {

Full tbt_read() {   // passive TBT3 cable: two SVIDs, each with a mode
    Full f;
    f.valid = true;
    f.p1.svids_ack = true;
    f.p1.nsvid = 2;
    f.p1.svid = {0x8087, 0xFF01};
    f.p1.mode_ack = 3;
    f.p1.mode = {0x000B0001, 0x00000C0C};
    return f;
}

Full active_read() {   // active cable answering everything: 4 SVIDs each side, every mode, a SOP'' identity: 11 answers
    Full f;
    f.valid = true;
    for (cable_full::Plug* p : {&f.p1, &f.p2}) {
        p->svids_ack = true;
        p->nsvid = 4;
        p->svid = {0x8087, 0xFF01, 0x2717, 0x22D9};
        p->mode_ack = 0xF;
        p->mode = {1, 2, 3, 4};
    }
    f.id2_ack = true;
    f.id2_n = 4;
    f.id2 = {0x1C002717, 0, 0x50000001, 0x000A2644};
    return f;
}

std::vector<std::uint8_t> block(const Full& f, unsigned* dropped = nullptr) {
    std::array<std::uint8_t, emk_quirk::kMaxBlock> b{};
    const std::size_t n = emk_full::encode(f, b, dropped);
    return {b.begin(), b.begin() + n};
}

void test_nothing_answered_makes_no_block() {
    Full f;
    CHECK_EQ(block(f).size(), 0);
    f.valid = true;                      // a read ran: the passive cable NAKed Discover SVIDs
    CHECK_EQ(block(f).size(), 0);
    emk_quirk::Quirks q;
    CHECK_EQ(emk_full::to_quirks(f, q), 0u);
    CHECK_EQ(q.empty(), 1);
}

void test_svids_and_modes_rows() {
    emk_quirk::Quirks q;
    CHECK_EQ(emk_full::to_quirks(tbt_read(), q), 0u);
    CHECK_EQ(q.flags, 0);
    CHECK_EQ(int(q.unmatched), int(emk_quirk::Unmatched::Ignore));
    CHECK_EQ(q.count, 3);
    CHECK_EQ(q.rows[0].sop, emk_quirk::kSopP);
    CHECK_EQ(int(q.rows[0].kind), int(emk_quirk::Kind::Ack));
    CHECK_EQ(q.rows[0].hdr_val, 0xFF008002u);
    CHECK_EQ(q.rows[0].hdr_mask, emk_quirk::kSvdmMask);
    CHECK_EQ(q.rows[0].nrep, 2);                  // two SVIDs, then the zero word that ends the list
    CHECK_EQ(q.rows[0].rep[0], 0x8087FF01u);
    CHECK_EQ(q.rows[0].rep[1], 0u);
    CHECK_EQ(q.rows[1].hdr_val, 0x80878003u);
    CHECK_EQ(q.rows[1].nrep, 1);
    CHECK_EQ(q.rows[1].rep[0], 0x000B0001u);
    CHECK_EQ(q.rows[2].hdr_val, 0xFF018003u);
    CHECK_EQ(q.rows[2].rep[0], 0x00000C0Cu);
    // the block is the table's storage form
    std::array<std::uint8_t, emk_quirk::kMaxBlock> enc{};
    const std::size_t n = emk_quirk::encode(q, enc);
    const auto b = block(tbt_read());
    CHECK_EQ(b.size(), n);
    CHECK_EQ(std::memcmp(b.data(), enc.data(), n), 0);
}

void test_odd_counts_and_silent_modes() {
    Full f;
    f.valid = true;
    f.p1.svids_ack = true;
    f.p1.nsvid = 1;
    f.p1.svid = {0x8087};                         // mode_ack 0: Discover Modes was refused
    emk_quirk::Quirks q;
    emk_full::to_quirks(f, q);
    CHECK_EQ(q.count, 1);
    CHECK_EQ(q.rows[0].nrep, 1);
    CHECK_EQ(q.rows[0].rep[0], 0x80870000u);      // the zero half ends the list
    f.p1.nsvid = 0;                               // an ACK with no SVID is still an answer
    emk_full::to_quirks(f, q);
    CHECK_EQ(q.count, 1);
    CHECK_EQ(q.rows[0].nrep, 1);
    CHECK_EQ(q.rows[0].rep[0], 0u);
}

void test_more_than_eight_answers_keeps_the_first_eight() {
    unsigned dropped = 99;
    const auto b = block(active_read(), &dropped);
    CHECK_EQ(dropped, 3u);
    CHECK_EQ(b.size(), emk_quirk::block_size(emk_quirk::kMaxRows));
    emk_quirk::Quirks q;
    CHECK_EQ(emk_quirk::decode(b, q), 1);
    // SOP': SVIDs, four modes; SOP'': identity, SVIDs, one mode
    const std::uint32_t want[8] = {0xFF008002, 0x80878003, 0xFF018003, 0x27178003, 0x22D98003,
                                   0xFF008001, 0xFF008002, 0x80878003};
    const std::uint8_t sop[8] = {1, 1, 1, 1, 1, 2, 2, 2};
    for (unsigned i = 0; i < 8; i++) {
        CHECK_EQ(q.rows[i].hdr_val, want[i]);
        CHECK_EQ(q.rows[i].sop, sop[i]);
    }
    CHECK_EQ(q.rows[5].nrep, 4);
    CHECK_EQ(q.rows[5].rep[3], 0x000A2644u);
    emk_quirk::Quirks q2;
    CHECK_EQ(emk_full::to_quirks(active_read(), q2), 3u);
    CHECK_EQ(q2 == q, 1);
    block(tbt_read(), &dropped);
    CHECK_EQ(dropped, 0u);
}

void test_a_small_buffer_writes_nothing() {
    std::array<std::uint8_t, 100> b;
    b.fill(0x5A);
    CHECK_EQ(emk_full::encode(tbt_read(), b), 0);
    CHECK_EQ(b[0], 0x5A);
}

void test_the_rows_give_the_read_back() {
    emk_quirk::Quirks q;
    emk_full::to_quirks(tbt_read(), q);
    const Full r = emk_full::from_quirks(q);
    CHECK_EQ(r.valid, 1);
    CHECK_EQ(r.p1.svids_ack, 1);
    CHECK_EQ(r.p1.nsvid, 2);
    CHECK_EQ(r.p1.svid[1], 0xFF01);
    CHECK_EQ(r.p1.mode_ack, 3);
    CHECK_EQ(r.p1.mode[0], 0x000B0001u);
    CHECK_EQ(r.id2_ack, 0);
    CHECK_EQ(r.p2.svids_ack, 0);
    Full a = active_read();
    emk_full::to_quirks(a, q);
    const Full ar = emk_full::from_quirks(q);
    CHECK_EQ(ar.id2_ack, 1);
    CHECK_EQ(ar.id2_n, 4);
    CHECK_EQ(ar.id2[0], 0x1C002717u);
    CHECK_EQ(ar.p2.nsvid, 4);
    CHECK_EQ(ar.p2.mode_ack, 1);                  // the other three modes were past the eighth answer
    // a table without discovery answers is no read; NAK rows and vendor rows say nothing
    emk_quirk::Quirks other;
    emk_quirk::add_row(other, emk_quirk::svdm_row(0xFF00, 2, emk_quirk::Kind::Nak));
    emk_quirk::add_row(other, emk_quirk::svdm_row(0x22D9, 31, emk_quirk::Kind::Ack));
    CHECK_EQ(emk_full::from_quirks(other).valid, 0);
}

void test_block_tests() {
    const auto none = std::vector<std::uint8_t>{};
    const auto tbt = block(tbt_read());
    Full part = tbt_read();
    part.p1.mode_ack = 1;                         // the DP modes did not answer that time
    const auto less = block(part);
    CHECK_EQ(emk_full::discovery_only(none), 1);
    CHECK_EQ(emk_full::discovery_only(tbt), 1);
    CHECK_EQ(emk_full::discovery_only(block(active_read())), 1);
    CHECK_EQ(emk_full::covers(tbt, none), 1);
    CHECK_EQ(emk_full::covers(tbt, less), 1);
    CHECK_EQ(emk_full::covers(less, tbt), 0);
    CHECK_EQ(emk_full::covers(none, tbt), 0);
    Full other = tbt_read();
    other.p1.mode[1] = 0x00000C45;                // another DisplayPort word: neither holds the other
    CHECK_EQ(emk_full::covers(block(other), tbt), 0);
    CHECK_EQ(emk_full::covers(tbt, block(other)), 0);
    auto with = [](const emk_quirk::Quirks& q) {
        std::array<std::uint8_t, emk_quirk::kMaxBlock> b{};
        const std::size_t n = emk_quirk::encode(q, b);
        return std::vector<std::uint8_t>(b.begin(), b.begin() + n);
    };
    emk_quirk::Quirks q;
    emk_full::to_quirks(tbt_read(), q);
    q.unmatched = emk_quirk::Unmatched::Nak;      // a learned clone's own behaviour
    CHECK_EQ(emk_full::discovery_only(with(q)), 0);
    q.unmatched = emk_quirk::Unmatched::Ignore;
    q.flags = emk_quirk::kQMsgIdEcho;
    CHECK_EQ(emk_full::discovery_only(with(q)), 0);
    q.flags = 0;
    emk_quirk::add_row(q, emk_quirk::svdm_row(0x22D9, 31, emk_quirk::Kind::Ack));
    CHECK_EQ(emk_full::discovery_only(with(q)), 0);
    q.rows[q.count - 1] = emk_quirk::svdm_row(0xFF00, 2, emk_quirk::Kind::Nak);
    CHECK_EQ(emk_full::discovery_only(with(q)), 0);
}

}  // namespace

int main() {
    test_nothing_answered_makes_no_block();
    test_svids_and_modes_rows();
    test_odd_counts_and_silent_modes();
    test_more_than_eight_answers_keeps_the_first_eight();
    test_a_small_buffer_writes_nothing();
    test_the_rows_give_the_read_back();
    test_block_tests();
    return test_report("test_emk_full");
}
