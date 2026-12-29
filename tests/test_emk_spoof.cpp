// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Pure frame logic of k2::emk_spoof: request matching and the SOP' identity reply.
#include "k2/pd/emk_spoof.hpp"
#include "k2/pd/emk_full.hpp"
#include "k2/pd/xiaomi_auth.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/drivers/usb.hpp"
#include "test_util.h"
#include <algorithm>
#include <vector>

using namespace k2;
static fusb302::SopPrimeHook hook3 = nullptr;   // the armed hook, as fusb302 calls it: (sop, header, payload)
// A SOP' frame, which is what every test below delivers; SOP'' goes through hook3 directly.
static void hook(uint16_t header, std::span<const uint8_t> payload) { hook3(1, header, payload); }
static bool inline_mode = false, send_ok = true;
static std::vector<std::vector<uint8_t>> sent;
namespace k2::fusb302 {
bool inline_mode() { return ::inline_mode; }
void set_sop_prime_hook(SopPrimeHook h) { hook3 = h; }
bool send_sop_prime_frame(std::span<const uint8_t> frame) {
    sent.emplace_back(frame.begin(), frame.end()); return send_ok;
}
}
namespace k2::usb {
void log(std::string_view) {}
void log_fmt(const char*, ...) {}
}

static emrec::Record sample(std::uint8_t rev) {
    const std::uint32_t v[5] = {0xFF00A041, 0x1C00203C, 0x00000123, 0x00010000, 0x00082052};
    return emrec::make(v, rev);
}

static void test_match() {
    const std::uint8_t di[4] = {0x01, 0xA0, 0x00, 0xFF};      // 0xFF00A001: REQ, cmd 1
    CHECK_EQ(emk_spoof::is_discover_identity_req(0x108F, di), 1);
    const std::uint8_t ack[4] = {0x41, 0xA0, 0x00, 0xFF};     // ACK, not a request
    CHECK_EQ(emk_spoof::is_discover_identity_req(0x108F, ack), 0);
    const std::uint8_t modes[4] = {0x02, 0xA0, 0x00, 0xFF};   // Discover SVIDs
    CHECK_EQ(emk_spoof::is_discover_identity_req(0x108F, modes), 0);
    const std::uint8_t unstr[4] = {0x01, 0x20, 0x00, 0xFF};   // unstructured
    CHECK_EQ(emk_spoof::is_discover_identity_req(0x108F, unstr), 0);
    CHECK_EQ(emk_spoof::is_discover_identity_req(0x108E, di), 0);   // not a VDM
    CHECK_EQ(emk_spoof::is_discover_identity_req(0x008F, di), 0);   // no data objects
    CHECK_EQ(emk_spoof::is_discover_identity_req(0x908F, di), 0);   // extended
    CHECK_EQ(emk_spoof::is_discover_identity_req(0x108F, {di, 3}), 0);
}

static void test_reply() {
    const emrec::Record r = sample(2);
    CHECK_EQ(emk_spoof::reply_header(r, 0), 0x518F);
    CHECK_EQ(emk_spoof::reply_header(r, 5), 0x5B8F);
    CHECK_EQ(emk_spoof::reply_header(sample(1), 0), 0x514F);       // PD 2.0 record
    const auto f = emk_spoof::build_reply(r, 3);
    CHECK_EQ(f.size(), 30);
    CHECK_EQ(f[0], 0x12); CHECK_EQ(f[3], 0x1B);
    CHECK_EQ(f[4], 0x96);                                          // PACKSYM | 22
    CHECK_EQ(f[5], 0x8F); CHECK_EQ(f[6], 0x57);                    // 0x578F: id 3
    CHECK_EQ(f[7], 0x41); CHECK_EQ(f[10], 0xFF);                   // VDM header 0xFF00A041
    CHECK_EQ(f[11], 0x3C);                                         // ID header low byte
    CHECK_EQ(f[26], 0x00); CHECK_EQ(f[27], 0xFF); CHECK_EQ(f[28], 0x14); CHECK_EQ(f[29], 0xFE);
}
static void test_explicit_activation_and_identity() {
    CHECK_EQ(emk_spoof::active(), false); CHECK_EQ(hook3 == nullptr, true);
    CHECK_EQ(emk_spoof::generation(), 0);
    const auto a = sample(2), b = sample(1);
    CHECK_EQ(emk_spoof::matches(a), false);
    auto invalid = a; invalid[0] ^= 1;
    CHECK_EQ(emk_spoof::arm(invalid), emk_spoof::Err::Invalid);
    CHECK_EQ(hook3 == nullptr, true); CHECK_EQ(emk_spoof::generation(), 0);
    inline_mode = true;
    CHECK_EQ(emk_spoof::arm(a), emk_spoof::Err::Inline);
    CHECK_EQ(emk_spoof::active(), false); CHECK_EQ(emk_spoof::generation(), 0);
    inline_mode = false;
    CHECK_EQ(emk_spoof::arm(a), emk_spoof::Err::Ok);
    CHECK_EQ(emk_spoof::matches(a), true); CHECK_EQ(emk_spoof::matches(b), false);
    CHECK_EQ(emk_spoof::generation(), 1); CHECK_EQ(sent.size(), 0);
    CHECK_EQ(hook3 != nullptr, true);
    const uint8_t di[4] = {0x01, 0xA0, 0, 0xFF}, ack[4] = {0x41, 0xA0, 0, 0xFF};
    hook(0x108F, {ack, 4}); CHECK_EQ(emk_spoof::requests(), 0);
    inline_mode = true; hook(0x108F, {di, 4});
    CHECK_EQ(emk_spoof::requests(), 0); CHECK_EQ(emk_spoof::active(), true);
    inline_mode = false; hook(0x108F, {di, 4});
    CHECK_EQ(sent.size(), 1); CHECK_EQ(emk_spoof::requests(), 1); CHECK_EQ(emk_spoof::replies(), 1);
    CHECK_EQ(sent[0][5], 0x8F); CHECK_EQ(sent[0][6], 0x51);
    send_ok = false; hook(0x108F, {di, 4});
    CHECK_EQ(emk_spoof::requests(), 2); CHECK_EQ(emk_spoof::replies(), 1);
    send_ok = true; hook(0x108F, {di, 4});
    CHECK_EQ(sent.back()[6], 0x53); // failed TX does not consume the next MessageID
    CHECK_EQ(emk_spoof::arm(invalid), emk_spoof::Err::Invalid);
    CHECK_EQ(emk_spoof::matches(a), true); CHECK_EQ(emk_spoof::generation(), 1);
    CHECK_EQ(emk_spoof::arm(b), emk_spoof::Err::Ok);
    CHECK_EQ(emk_spoof::matches(a), false); CHECK_EQ(emk_spoof::matches(b), true);
    CHECK_EQ(emk_spoof::generation(), 2); CHECK_EQ(emk_spoof::requests(), 0); CHECK_EQ(emk_spoof::replies(), 0);
    inline_mode = true; emk_spoof::disarm();
    CHECK_EQ(emk_spoof::active(), false); CHECK_EQ(emk_spoof::matches(b), false);
    CHECK_EQ(emk_spoof::generation(), 3); CHECK_EQ(hook3 == nullptr, true);
    emk_spoof::disarm(); CHECK_EQ(emk_spoof::generation(), 3);
    inline_mode = false;
}

static void test_soft_reset() {
    const emrec::Record r = sample(2);
    CHECK_EQ(emk_spoof::is_soft_reset(0x010D), true);               // control, type 13, no data objects
    CHECK_EQ(emk_spoof::is_soft_reset(0x110D), false);              // has a data object
    CHECK_EQ(emk_spoof::is_soft_reset(0x010E), false);              // Data_Reset, not Soft_Reset
    CHECK_EQ(emk_spoof::is_soft_reset(0x800D), false);              // extended
    CHECK_EQ(emk_spoof::is_soft_reset(0x010C), false);
    const auto a = emk_spoof::build_accept(r, 5);
    CHECK_EQ(a.size(), 10);
    CHECK_EQ(a[0], 0x12); CHECK_EQ(a[3], 0x1B);
    CHECK_EQ(a[4], 0x82);                                           // PACKSYM | 2
    CHECK_EQ(a[5], 0x83); CHECK_EQ(a[6], 0x0B);                     // 0x0B83: Accept, rev 2, cable plug, id 5
    CHECK_EQ(a[7], 0xFF); CHECK_EQ(a[8], 0x14); CHECK_EQ(a[9], 0xFE);

    sent.clear();
    inline_mode = false; send_ok = true;
    CHECK_EQ(emk_spoof::arm(r), emk_spoof::Err::Ok);
    const uint8_t di[4] = {0x01, 0xA0, 0, 0xFF};
    hook(0x108F, {di, 4});                                          // one reply: the id counter is now 1
    hook(0x010D, {});                                               // Soft_Reset
    CHECK_EQ(sent.size(), 2);
    CHECK_EQ(sent[1].size(), 10); CHECK_EQ(sent[1][5], 0x83); CHECK_EQ(sent[1][6], 0x01);   // Accept, id 0
    CHECK_EQ(emk_spoof::requests(), 1);                             // a Soft_Reset is no identity request
    hook(0x108F, {di, 4});
    CHECK_EQ(sent.back()[6], 0x53);                                 // the next reply continues at id 1
    emk_spoof::disarm();
}

// Every built-in answers a Discover Identity request with exactly its captured words: the VDM header as read from the
// cable (ACK, SVDM v2.0, SOP' cable-plug bit set in the PD header, PD 3.x), then the four identity VDOs byte-exact.
static void test_builtin_replies_carry_the_captured_words() {
    static const std::uint32_t kWords[12][5] = {
        {},                                              // id 0, the generic cable, is not a capture
        {0xFF00A041u, 0x18002B01u, 0x00000910u, 0x40516910u, 0x000A2640u},
        {0xFF00A041u, 0x18602717u, 0x00000000u, 0x00000000u, 0x00082040u},   // id 2 Xiaomi 6A: the Xiaomi-VID 0x2717 cable
        {0xFF00A041u, 0x180022D9u, 0x00000000u, 0x61160000u, 0x80082A40u},   // id 3 is retired: it answers as id 4
        {0xFF00A041u, 0x180022D9u, 0x00000000u, 0x61160000u, 0x80082A40u},
        {}, {}, {},                                      // ids 5, 6 and 7 are removed
        {0xFF00A041u, 0x180017EFu, 0x00000000u, 0xA4AA0000u, 0x00084040u},   // id 8, Lenovo 135W slim-tip cable
        {0xFF00A841u, 0x186017EFu, 0x000036E5u, 0xA4AA0000u, 0x000AEE40u},   // id 9, Lenovo 140W EPR
        {0xFF00A841u, 0x180017EFu, 0x00000000u, 0xA7210000u, 0x000A4640u},   // id 10, Lenovo 150W 3-port
        {0xFF00A041u, 0x180017EFu, 0x00001518u, 0xA5740000u, 0x000A4640u},   // id 11, Lenovo 170W
    };
    inline_mode = false; send_ok = true;
    const uint8_t di[4] = {0x01, 0xA0, 0x00, 0xFF};
    for (unsigned id : {1u, 2u, 3u, 4u, 8u, 9u, 10u, 11u}) {
        sent.clear();
        CHECK_EQ(emk_spoof::arm(emrec::builtin_cable(id)), emk_spoof::Err::Ok);
        hook(0x108F, {di, 4});
        CHECK_EQ(sent.size(), 1);
        if (sent.size() != 1) { emk_spoof::disarm(); continue; }
        const auto& f = sent[0];
        CHECK_EQ(f.size(), emk_spoof::kFrameSize);
        CHECK_EQ(f[4], 0x96);                                       // PACKSYM | 22: header + 5 objects
        CHECK_EQ(f[5], 0x8F); CHECK_EQ(f[6], 0x51);                 // SOP' VDM, 5 objects, PD 3.x, cable plug, id 0
        for (unsigned w = 0; w < 5; ++w) {
            const std::uint32_t got = f[7 + 4 * w] | (f[8 + 4 * w] << 8) | (f[9 + 4 * w] << 16) | (std::uint32_t(f[10 + 4 * w]) << 24);
            CHECK_EQ(got, kWords[id][w]);
        }
        CHECK_EQ(f[27], 0xFF); CHECK_EQ(f[28], 0x14); CHECK_EQ(f[29], 0xFE);
        emk_spoof::disarm();
    }
}

static emk_quirk::Quirks oppo_row_quirks(std::uint8_t flags = 0) {
    emk_quirk::Quirks q;
    const std::uint32_t vdo[1] = {0xAAAA0001u};
    emk_quirk::add_row(q, emk_quirk::svdm_row(0x22D9, 31, emk_quirk::Kind::Ack, vdo));
    q.flags = flags;
    return q;
}

// The hook answers a quirk row, keeps its MessageID counter in step with the replies it really sent, and
// logs what nothing answered.
static void test_hook_rows_counter_and_unmatched_log() {
    inline_mode = false; send_ok = true;
    sent.clear();
    const std::uint8_t oppo[4] = {0x1F, 0xA0, 0xD9, 0x22};            // 0x22D9A01F, id 1 in the PD header
    const std::uint8_t di[4] = {0x01, 0xA0, 0x00, 0xFF};
    const std::uint8_t other[4] = {0x1E, 0xA0, 0xD9, 0x22};           // OPPO command 30: no row
    CHECK_EQ(emk_spoof::arm(sample(2), oppo_row_quirks()), emk_spoof::Err::Ok);
    CHECK_EQ(emk_spoof::unmatched(), 0); CHECK_EQ(emk_spoof::seen().size(), 0);

    hook(0x128F, {oppo, 4});                                           // row, cable id 0
    CHECK_EQ(sent.size(), 1); CHECK_EQ(emk_spoof::replies(), 1);
    CHECK_EQ(sent[0][5], 0x8F); CHECK_EQ(sent[0][6], 0x21);            // 0x218F: two objects, id 0
    CHECK_EQ(sent[0][7], 0x5F); CHECK_EQ(sent[0][10], 0x22);           // 0x22D9A05F
    CHECK_EQ(sent[0][11], 0x01); CHECK_EQ(sent[0][12], 0x00); CHECK_EQ(sent[0][13], 0xAA);
    CHECK_EQ(emk_spoof::requests(), 0);                                // not a Discover Identity
    send_ok = false; hook(0x128F, {oppo, 4});                          // TX failure: counter stays
    send_ok = true; hook(0x108F, {di, 4});
    CHECK_EQ(sent.back()[6], 0x53);                                    // identity reply continues at id 1
    CHECK_EQ(emk_spoof::requests(), 1);
    CHECK_EQ(emk_spoof::unmatched(), 0);                               // answered ones are not "unmatched"
    hook(0x0001, {});                                                  // a GoodCRC is no request
    CHECK_EQ(emk_spoof::unmatched(), 0);

    const std::size_t before = sent.size();
    hook(0x128F, {other, 4});                                          // nobody answers: logged, silent
    CHECK_EQ(sent.size(), before); CHECK_EQ(emk_spoof::unmatched(), 1);
    CHECK_EQ(emk_spoof::seen().size(), 1);
    emk_quirk::Seen s;
    CHECK_EQ(emk_spoof::seen().get(0, s), true);
    CHECK_EQ(s.sop, emk_quirk::kSopP); CHECK_EQ(s.header, 0x128F); CHECK_EQ(s.n, 1); CHECK_EQ(s.w[0], 0x22D9A01Eu);
    emk_spoof::disarm();
    emk_spoof::arm(sample(2));                                         // re-arm: counters and the log start over
    CHECK_EQ(emk_spoof::unmatched(), 0); CHECK_EQ(emk_spoof::seen().size(), 0);
    emk_spoof::disarm();
}

static void test_hook_policy_and_msg_id_echo() {
    inline_mode = false; send_ok = true;
    sent.clear();
    const std::uint8_t oppo[4] = {0x1F, 0xA0, 0xD9, 0x22};
    // MessageID echo: the reply carries the request's id (1) and the cable's counter is not used
    CHECK_EQ(emk_spoof::arm(sample(2), oppo_row_quirks(emk_quirk::kQMsgIdEcho)), emk_spoof::Err::Ok);
    hook(0x128F, {oppo, 4});
    CHECK_EQ(sent.size(), 1); CHECK_EQ(sent[0][6], 0x23);              // id 1
    hook(0x128F, {oppo, 4});
    CHECK_EQ(sent.size(), 2); CHECK_EQ(sent[1][6], 0x23);
    emk_spoof::disarm();
    // unmatched policy NAK
    emk_quirk::Quirks q;
    q.unmatched = emk_quirk::Unmatched::Nak;
    const std::uint8_t other[4] = {0x1E, 0xA0, 0xD9, 0x22};
    sent.clear();
    CHECK_EQ(emk_spoof::arm(sample(2), q), emk_spoof::Err::Ok);
    hook(0x128F, {other, 4});
    CHECK_EQ(sent.size(), 1); CHECK_EQ(sent[0][7], 0x9E);              // NAK of 0x22D9A01E
    CHECK_EQ(emk_spoof::unmatched(), 1);                               // still logged: a row did not answer it
    emk_spoof::disarm();
    // a damaged table is refused
    emk_quirk::Quirks bad;
    bad.flags = 0x80;
    CHECK_EQ(emk_spoof::arm(sample(2), bad), emk_spoof::Err::Invalid);
    CHECK_EQ(emk_spoof::active(), false);
}

// A SOP'' frame must never get the cable plug's reply: the chip listens on SOP'' for the cable-sniff measurement only.
static void test_sop_pp_is_ignored() {
    inline_mode = false; send_ok = true;
    sent.clear();
    const std::uint8_t di[4] = {0x01, 0xA0, 0x00, 0xFF};
    CHECK_EQ(emk_spoof::arm(sample(2), emk_quirk::Quirks{}), emk_spoof::Err::Ok);
    const std::uint32_t req0 = emk_spoof::requests();
    hook3(2, 0x108F, {di, 4});                                         // Discover Identity on SOP''
    hook3(2, 0x010D, {});                                              // Soft_Reset on SOP''
    CHECK_EQ(sent.size(), 0); CHECK_EQ(emk_spoof::requests(), req0);
    CHECK_EQ(emk_spoof::replies(), 0); CHECK_EQ(emk_spoof::unmatched(), 0);
    hook3(1, 0x108F, {di, 4});                                         // the same frame on SOP' is still answered
    CHECK_EQ(sent.size(), 1); CHECK_EQ(emk_spoof::requests(), req0 + 1);
    emk_spoof::disarm();
}

// The run-scoped arm (the interrogation's spoof): it works while the link is inline, the generic arm still refuses there, and
// both disarm the same way.
static void test_run_scoped_arm() {
    sent.clear();
    send_ok = true;
    inline_mode = true;
    const std::uint8_t di[4] = {0x01, 0xA0, 0x00, 0xFF};
    const emrec::Record a = sample(2);
    auto invalid = a; invalid[0] ^= 1;
    CHECK_EQ(emk_spoof::usable(a, emk_quirk::Quirks{}), true);
    CHECK_EQ(emk_spoof::usable(invalid, emk_quirk::Quirks{}), false);
    emk_quirk::Quirks bad;
    bad.flags = 0x80;
    CHECK_EQ(emk_spoof::usable(a, bad), false);
    CHECK_EQ(emk_spoof::arm_run(invalid, emk_quirk::Quirks{}), emk_spoof::Err::Invalid);
    CHECK_EQ(emk_spoof::active(), false);
    CHECK_EQ(emk_spoof::arm(a), emk_spoof::Err::Inline);                 // the generic arm keeps refusing inline
    CHECK_EQ(emk_spoof::arm_run(a, emk_quirk::Quirks{}), emk_spoof::Err::Ok);
    CHECK_EQ(emk_spoof::active(), true);
    CHECK_EQ(hook3 != nullptr, true);
    hook(0x108F, {di, 4});                                               // inline, and still answered: the run owns the window
    CHECK_EQ(sent.size(), 1); CHECK_EQ(emk_spoof::replies(), 1); CHECK_EQ(emk_spoof::requests(), 1);
    emk_spoof::disarm();
    CHECK_EQ(emk_spoof::active(), false); CHECK_EQ(hook3 == nullptr, true);
    CHECK_EQ(emk_spoof::arm(a), emk_spoof::Err::Inline);                 // a finished run leaves no inline permission behind
    CHECK_EQ(emk_spoof::arm_run(a, emk_quirk::Quirks{}), emk_spoof::Err::Ok);
    emk_spoof::disarm();
    inline_mode = false;
    CHECK_EQ(emk_spoof::arm(a), emk_spoof::Err::Ok);
    inline_mode = true;
    hook(0x108F, {di, 4});                                               // a generic arm is not run-scoped: inline stays silent
    CHECK_EQ(sent.size(), 1);
    emk_spoof::disarm();
    inline_mode = false;
}

// The Xiaomi cable-side auth: an SOP' unstructured 0x27170104 + 4 challenge words is answered with a reply header and 4 words
// (a HMAC-SHA256 half of the challenge, or the seed), only while the built-in Xiaomi 6A identity is armed; the lab override
// (set_mi_auth, remote 0x5C) picks the shape. Any other identity leaves the challenge unmatched.
static void test_mi_cable_auth_reply() {
    inline_mode = false; send_ok = true;
    sent.clear();
    CHECK_EQ(emk_spoof::arm(sample(2)), emk_spoof::Err::Ok);
    const std::uint32_t w[5] = {0x27170104u, 0x49DF0F81u, 0x6AC236B8u, 0xEE5DA50Bu, 0x2585882Cu};
    std::uint8_t ch[20];
    for (unsigned i = 0; i < 5; i++)
        for (int b = 0; b < 4; b++) ch[4 * i + b] = std::uint8_t(w[i] >> (8 * b));
    auto fw = [](const std::vector<std::uint8_t>& f, unsigned i) {
        return std::uint32_t(f[7 + 4 * i]) | (std::uint32_t(f[8 + 4 * i]) << 8) |
               (std::uint32_t(f[9 + 4 * i]) << 16) | (std::uint32_t(f[10 + 4 * i]) << 24);
    };
    const std::size_t before = sent.size();
    emk_spoof::MiAuthCfg c; c.on = true; c.key = 7; c.trailing = 0; c.half = 0;
    emk_spoof::set_mi_auth(c);
    CHECK_EQ(emk_spoof::mi_auth().on, true); CHECK_EQ(emk_spoof::mi_auth().key, 7);
    hook(0x528F, {ch, 20});                                   // another identity never answers, even with the lab override on
    CHECK_EQ(sent.size(), before); CHECK_EQ(emk_spoof::unmatched(), 1);
    emk_spoof::disarm();
    CHECK_EQ(emk_spoof::arm(emrec::builtin_cable(emrec::kXiaomi6aId)), emk_spoof::Err::Ok);   // the shapes below: Xiaomi 6A armed
    hook(0x528F, {ch, 20});
    CHECK_EQ(sent.size(), before + 1); CHECK_EQ(emk_spoof::replies(), 1); CHECK_EQ(emk_spoof::unmatched(), 0);   // arm() reset the counters
    CHECK_EQ(sent.back()[4], 0x80 | 22);                      // PACKSYM | 22 bytes
    CHECK_EQ(fw(sent.back(), 0), 0x27170105u);                 // VDM header: SVID kept, cmd 5
    std::uint8_t digest[32];
    pd::mi::auth_digest(7, w + 1, 0, digest);
    for (unsigned i = 0; i < 4; i++) CHECK_EQ(fw(sent.back(), 1 + i), pd::mi::digest_word(digest, i));
    c.half = 1; c.trailing = 0xA819; emk_spoof::set_mi_auth(c);
    hook(0x528F, {ch, 20});
    pd::mi::auth_digest(7, w + 1, 0xA819, digest);
    CHECK_EQ(fw(sent.back(), 0), 0x27170105u);
    for (unsigned i = 0; i < 4; i++) CHECK_EQ(fw(sent.back(), 1 + i), pd::mi::digest_word(digest + 16, i));
    c.half = 0; c.trailing = 0; c.reply = 1; emk_spoof::set_mi_auth(c);   // mirrored reply cmd: 0x27170204
    hook(0x528F, {ch, 20});
    CHECK_EQ(fw(sent.back(), 0), 0x27170204u);
    pd::mi::auth_digest(7, w + 1, 0, digest);
    for (unsigned i = 0; i < 4; i++) CHECK_EQ(fw(sent.back(), 1 + i), pd::mi::digest_word(digest, i));
    c.reply = 0; c.payload = 1; emk_spoof::set_mi_auth(c);               // payload 1: answer with the raw seed[key]
    hook(0x528F, {ch, 20});
    CHECK_EQ(fw(sent.back(), 0), 0x27170105u);
    for (unsigned i = 0; i < 4; i++) CHECK_EQ(fw(sent.back(), 1 + i), pd::mi::kSessionSeed[7][i]);
    // Only the exact header 0x27170104 is the cable-auth challenge: other commands, the structured bit and the answer
    // header itself are never intercepted (no 0x27170105 digest frame goes out for them).
    c.payload = 0; emk_spoof::set_mi_auth(c);
    for (std::uint32_t bad : {0x27170204u, 0x27170124u, 0x27170105u}) {
        std::uint8_t b[20];
        std::copy(ch, ch + 20, b);
        for (int i = 0; i < 4; i++) b[i] = std::uint8_t(bad >> (8 * i));
        const std::size_t nb = sent.size();
        hook(0x528F, {b, 20});
        if (sent.size() > nb) CHECK_COND(fw(sent.back(), 0) != 0x27170105u);
    }
    {
        const std::size_t nb = sent.size();
        hook(0x528F, {ch, 20});                                // the exact header still answers
        CHECK_EQ(sent.size(), nb + 1); CHECK_EQ(fw(sent.back(), 0), 0x27170105u);
    }
    const std::uint8_t other[4] = {0x05, 0x01, 0xB0, 0x2B};    // SVID 0x2BB0, cmd 5: not intercepted
    const std::size_t n2 = sent.size();
    hook(0x128F, {other, 4});
    CHECK_EQ(sent.size(), n2);                                 // unmatched policy may answer; never the Mi auth path
    emk_spoof::disarm();
    emk_spoof::set_mi_auth(emk_spoof::kMiAuthDefault);
}

// Any identity that carries the Xiaomi VID (0x2717) answers the challenge - the built-in 6A and a saved clone of it with other VDOs
// (cert stat, product, cable VDO) alike - and a non-Xiaomi VID (OnePlus, the sample) never does.
static void test_mi_cable_auth_follows_the_vid() {
    inline_mode = false; send_ok = true;
    emk_spoof::set_mi_auth(emk_spoof::kMiAuthDefault);
    const std::uint32_t w[5] = {0x27170104u, 0x11223344u, 0x55667788u, 0x99AABBCCu, 0xDDEEFF00u};
    std::uint8_t ch[20];
    for (unsigned i = 0; i < 5; i++)
        for (int b = 0; b < 4; b++) ch[4 * i + b] = std::uint8_t(w[i] >> (8 * b));
    const std::uint32_t clone[5] = {0xFF00A041, 0x1C002717, 0x00000123, 0x00010000, 0x00082052};   // Xiaomi VID, not the built-in
    const emrec::Record rec_clone = emrec::make(clone, 2);
    CHECK_COND(!(rec_clone == emrec::builtin_cable(emrec::kXiaomi6aId)));
    CHECK_EQ(emrec::vendor_id(rec_clone), 0x2717);
    CHECK_EQ(emrec::vendor_id(emrec::builtin_cable(emrec::kXiaomi6aId)), 0x2717);
    CHECK_COND(emrec::vendor_id(emrec::builtin_cable(emrec::kOnePlusId)) != 0x2717);
    sent.clear();
    CHECK_EQ(emk_spoof::arm(rec_clone), emk_spoof::Err::Ok);
    hook(0x528F, {ch, 20});
    CHECK_EQ(sent.size(), 1); CHECK_EQ(emk_spoof::replies(), 1); CHECK_EQ(emk_spoof::mi_answered(), 1);
    emk_spoof::disarm();
    {   // the outcome counts challenges only: a Discover Identity answer is a reply, not an auth
        const std::uint8_t di[4] = {0x01, 0xA0, 0x00, 0xFF};
        CHECK_EQ(emk_spoof::arm(emrec::builtin_cable(emrec::kXiaomi6aId)), emk_spoof::Err::Ok);
        hook(0x108F, {di, 4});
        CHECK_EQ(emk_spoof::replies(), 1); CHECK_EQ(emk_spoof::mi_answered(), 0);
        hook(0x528F, {ch, 20});
        CHECK_EQ(emk_spoof::replies(), 2); CHECK_EQ(emk_spoof::mi_answered(), 1);
        emk_spoof::disarm();
    }
    for (const emrec::Record& r : {emrec::builtin_cable(emrec::kOnePlusId), sample(2)}) {
        sent.clear();
        CHECK_EQ(emk_spoof::arm(r), emk_spoof::Err::Ok);
        hook(0x528F, {ch, 20});
        CHECK_EQ(emk_spoof::replies(), 0);
        for (const auto& f : sent) CHECK_COND(f.size() < 11 || (std::uint32_t(f[7]) | (std::uint32_t(f[8]) << 8) | (std::uint32_t(f[9]) << 16) | (std::uint32_t(f[10]) << 24)) >> 16 != 0x2717u);
        emk_spoof::disarm();
    }
}

// The OnePlus source's cable challenge (SOP' unstructured 0x22D9A11F + 4 words, repeated while unanswered) gets no reply (no key)
// and is no per-message "unmatched" log flood.
static void test_oppo_challenge_is_not_answered() {
    inline_mode = false; send_ok = true;
    const std::uint32_t w[5] = {0x22D9A11Fu, 0x01020304u, 0x05060708u, 0x090A0B0Cu, 0x0D0E0F10u};
    std::uint8_t ch[20];
    for (unsigned i = 0; i < 5; i++)
        for (int b = 0; b < 4; b++) ch[4 * i + b] = std::uint8_t(w[i] >> (8 * b));
    sent.clear();
    CHECK_EQ(emk_spoof::arm(emrec::builtin_cable(emrec::kOnePlusId)), emk_spoof::Err::Ok);
    hook(0x528F, {ch, 20});
    hook(0x528F, {ch, 20});
    CHECK_EQ(emk_spoof::replies(), 0u); CHECK_EQ(emk_spoof::unmatched(), 0u);   // known, not an unknown message
    for (const auto& f : sent) CHECK_COND(f.size() < 11);                       // nothing went out
    emk_spoof::disarm();
}

// Boot state: the cable-side answer is on with the default shape (key 7, trailing 0, digest half 0, mirrored reply, digest).
static void test_mi_auth_boot_default() {
    const emk_spoof::MiAuthCfg c = emk_spoof::mi_auth();
    CHECK_EQ(c.on, true); CHECK_EQ(c.key, 7); CHECK_EQ(c.trailing, 0u); CHECK_EQ(c.half, 0); CHECK_EQ(c.reply, 1); CHECK_EQ(c.payload, 0);
}

// Built-in id 2 (Xiaomi 6A) armed: the SOP' 0x27170104 challenge is answered with no remote call, mirrored 0x27170204 + the
// first digest half; ids 1 and 4 never answer it; a remote 'off' holds across disarm / re-arm until the next set; an override
// set changes the shape.
static void test_xiaomi_6a_answers_the_cable_challenge() {
    inline_mode = false; send_ok = true;
    emk_spoof::set_mi_auth(emk_spoof::kMiAuthDefault);
    const std::uint32_t w[5] = {0x27170104u, 0x11223344u, 0x55667788u, 0x99AABBCCu, 0xDDEEFF00u};
    std::uint8_t ch[20];
    for (unsigned i = 0; i < 5; i++)
        for (int b = 0; b < 4; b++) ch[4 * i + b] = std::uint8_t(w[i] >> (8 * b));
    auto fw = [](const std::vector<std::uint8_t>& f, unsigned i) {
        return std::uint32_t(f[7 + 4 * i]) | (std::uint32_t(f[8 + 4 * i]) << 8) |
               (std::uint32_t(f[9 + 4 * i]) << 16) | (std::uint32_t(f[10 + 4 * i]) << 24);
    };
    std::uint8_t digest[32];
    pd::mi::auth_digest(7, w + 1, 0, digest);
    sent.clear();
    CHECK_EQ(emk_spoof::arm(emrec::builtin_cable(2)), emk_spoof::Err::Ok);
    hook(0x528F, {ch, 20});
    CHECK_EQ(sent.size(), 1);
    if (sent.size() == 1) {
        CHECK_EQ(sent[0][4], 0x80 | 22);                        // PACKSYM | 22: header + 5 objects
        CHECK_EQ(fw(sent[0], 0), 0x27170204u);
        for (unsigned i = 0; i < 4; i++) CHECK_EQ(fw(sent[0], 1 + i), pd::mi::digest_word(digest, i));
    }
    CHECK_EQ(emk_spoof::replies(), 1);
    emk_spoof::disarm();
    for (unsigned id : {1u, 4u}) {                               // the other built-ins: unmatched, never the Mi answer
        sent.clear();
        CHECK_EQ(emk_spoof::arm(emrec::builtin_cable(id)), emk_spoof::Err::Ok);
        hook(0x528F, {ch, 20});
        for (const auto& f : sent) CHECK_COND(f.size() < 11 || (fw(f, 0) & 0xFFFF0000u) != 0x27170000u);
        CHECK_EQ(emk_spoof::replies(), 0);
        emk_spoof::disarm();
    }
    emk_spoof::MiAuthCfg off = emk_spoof::kMiAuthDefault; off.on = false;
    emk_spoof::set_mi_auth(off);                                 // remote 'off': silent, and it stays off across a re-arm
    for (int pass = 0; pass < 2; ++pass) {
        sent.clear();
        CHECK_EQ(emk_spoof::arm(emrec::builtin_cable(2)), emk_spoof::Err::Ok);
        hook(0x528F, {ch, 20});
        CHECK_EQ(sent.size(), 0); CHECK_EQ(emk_spoof::replies(), 0);
        emk_spoof::disarm();
    }
    emk_spoof::MiAuthCfg o = emk_spoof::kMiAuthDefault; o.reply = 0; o.half = 1; o.trailing = 0xA819;   // the next set: a new shape
    emk_spoof::set_mi_auth(o);
    sent.clear();
    CHECK_EQ(emk_spoof::arm(emrec::builtin_cable(2)), emk_spoof::Err::Ok);
    hook(0x528F, {ch, 20});
    CHECK_EQ(sent.size(), 1);
    pd::mi::auth_digest(7, w + 1, 0xA819, digest);
    if (sent.size() == 1) {
        CHECK_EQ(fw(sent[0], 0), 0x27170105u);
        for (unsigned i = 0; i < 4; i++) CHECK_EQ(fw(sent[0], 1 + i), pd::mi::digest_word(digest + 16, i));
    }
    emk_spoof::disarm();
    emk_spoof::set_mi_auth(emk_spoof::kMiAuthDefault);
}

// A clone saved after a full read answers Discover SVIDs and Discover Modes with the cable's words; a passive clone with no
// such rows stays silent to them as before; the SOP'' identity it also holds is not answered.
static void test_full_read_clone_answers_svids_and_modes() {
    auto fw = [](const std::vector<std::uint8_t>& f, unsigned i) {
        return std::uint32_t(f[7 + 4 * i]) | std::uint32_t(f[8 + 4 * i]) << 8 | std::uint32_t(f[9 + 4 * i]) << 16 |
               std::uint32_t(f[10 + 4 * i]) << 24;
    };
    inline_mode = false; send_ok = true;
    sent.clear();
    cable_full::Full full;
    full.valid = true;
    full.p1.svids_ack = true;
    full.p1.nsvid = 2;
    full.p1.svid = {0x8087, 0xFF01};
    full.p1.mode_ack = 3;
    full.p1.mode = {0x000B0001, 0x00000C0C};
    full.id2_ack = true;
    full.id2_n = 4;
    full.id2 = {0x1C002717, 0, 0x50000001, 0x000A2644};
    emk_quirk::Quirks q;
    CHECK_EQ(emk_full::to_quirks(full, q), 0u);
    const std::uint8_t svids[4] = {0x02, 0xA0, 0x00, 0xFF};           // 0xFF00A002
    const std::uint8_t tbt[4] = {0x03, 0xA0, 0x87, 0x80};             // 0x8087A003
    const std::uint8_t dp[4] = {0x03, 0xA0, 0x01, 0xFF};              // 0xFF01A003
    const std::uint8_t other[4] = {0x03, 0xA0, 0x17, 0x27};           // modes of an SVID the cable did not name
    const std::uint8_t di[4] = {0x01, 0xA0, 0x00, 0xFF};

    CHECK_EQ(emk_spoof::arm(sample(2), q), emk_spoof::Err::Ok);
    hook(0x128F, {svids, 4});
    CHECK_EQ(sent.size(), 1);
    CHECK_EQ(fw(sent[0], 0), 0xFF00A042u);                            // ACK, the request's version and SVID
    CHECK_EQ(fw(sent[0], 1), 0x8087FF01u);
    CHECK_EQ(fw(sent[0], 2), 0u);
    hook(0x128F, {tbt, 4});
    CHECK_EQ(fw(sent.back(), 0), 0x8087A043u); CHECK_EQ(fw(sent.back(), 1), 0x000B0001u);
    hook(0x128F, {dp, 4});
    CHECK_EQ(fw(sent.back(), 0), 0xFF01A043u); CHECK_EQ(fw(sent.back(), 1), 0x00000C0Cu);
    const std::size_t before = sent.size();
    hook(0x128F, {other, 4});
    CHECK_EQ(sent.size(), before);
    hook3(2, 0x128F, {di, 4});                                        // SOP'' identity: stored, not answered
    CHECK_EQ(sent.size(), before);
    hook(0x108F, {di, 4});                                            // SOP' Discover Identity is the record, not the SOP'' row
    CHECK_EQ(sent.size(), before + 1);
    CHECK_EQ(fw(sent.back(), 0), 0xFF00A041u);
    CHECK_EQ(fw(sent.back(), 1), 0x1C00203Cu);
    emk_spoof::disarm();

    sent.clear();
    CHECK_EQ(emk_spoof::arm(sample(2), emk_quirk::Quirks{}), emk_spoof::Err::Ok);
    hook(0x128F, {svids, 4});
    hook(0x128F, {tbt, 4});
    CHECK_EQ(sent.size(), 0);
    CHECK_EQ(emk_spoof::unmatched(), 2);
    emk_spoof::disarm();
}

int main() {
    test_mi_auth_boot_default();   // first: nothing has set the config yet
    test_match();
    test_reply();
    test_explicit_activation_and_identity();
    test_soft_reset();
    test_builtin_replies_carry_the_captured_words();
    test_hook_rows_counter_and_unmatched_log();   // the statics leak between cases: new ones go last
    test_hook_policy_and_msg_id_echo();
    test_full_read_clone_answers_svids_and_modes();
    test_sop_pp_is_ignored();
    test_run_scoped_arm();
    test_mi_cable_auth_reply();
    test_xiaomi_6a_answers_the_cable_challenge();
    test_mi_cable_auth_follows_the_vid();
    test_oppo_challenge_is_not_answered();
    return test_report("test_emk_spoof");
}
