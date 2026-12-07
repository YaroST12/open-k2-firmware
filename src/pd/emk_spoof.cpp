// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/core/log.hpp"
#include "k2/pd/emk_spoof.hpp"
#include "k2/pd/xiaomi_auth.hpp"

#include "k2/drivers/fusb302.hpp"
#include "k2/drivers/usb.hpp"
#include "k2/core/strpack.hpp"

namespace k2::emk_spoof {
namespace {
// The module state in one object (one literal-pool base per function); zero-initialised and constinit, so it stays in .bss.
struct ModuleState {
    bool active = false;
    bool run_scoped = false;   // armed by the interrogation: it answers inline too (inside the driver's window)
    std::uint8_t msg_id = 0;
    std::uint16_t oppo_auth = 0;   // OnePlus cable challenges seen (never reset by arm(), see oppo_auth_reset)
    std::uint32_t replies = 0;
    std::uint32_t mi_answered = 0;   // cable-auth challenges answered (a subset of replies)
    std::uint32_t requests = 0;
    std::uint32_t frames = 0;     // every SOP' message seen since arm() (the survey's quiet window)
    std::uint32_t unmatched = 0;
    std::uint32_t generation = 0;
    emrec::Record rec{};
    emk_quirk::Quirks quirks{};
    emk_quirk::SeenLog seen{};
};
constinit ModuleState g_st;
MiAuthCfg g_mi_auth = kMiAuthDefault;   // a remote set replaces it until the next set or a reboot; arm() never touches it

std::uint32_t word(std::span<const std::uint8_t> p, unsigned i) {
    if (p.size() < 4 * (i + 1)) return 0;
    return p[4 * i] | (p[4 * i + 1] << 8) | (p[4 * i + 2] << 16) | (std::uint32_t(p[4 * i + 3]) << 24);
}

// True for an SOP' VDM whose header is exactly 0x27170104 (SVID 0x2717, unstructured, command 0x0104) carrying 4
// challenge words (the cable-auth request some Xiaomi-family sources send to a Xiaomi-VID cable after Discover Identity).
bool is_mi_cable_challenge(std::uint16_t header, std::span<const std::uint8_t> payload) {
    if ((header & 0x8000) != 0) return false;                       // extended
    if ((header & 0x1F) != kMsgVendorDefined || ((header >> 12) & 7) < 5 || payload.size() < 20) return false;
    return word(payload, 0) == 0x27170104u;
}

// True for an SOP' VDM whose first word is 0x22D9A11F (the OnePlus source's cable challenge) carrying 4 more words.
bool is_oppo_cable_challenge(std::uint16_t header, std::span<const std::uint8_t> payload) {
    if ((header & 0x8000) != 0) return false;
    if ((header & 0x1F) != kMsgVendorDefined || ((header >> 12) & 7) < 5 || payload.size() < 20) return false;
    return word(payload, 0) == 0x22D9A11Fu;
}

// FIFO tokens of the 0x27170105 answer: sync, PACKSYM, cable header (5 objects), VDM header + 4 digest words.
Frame mi_auth_frame(std::uint32_t req_vdm, std::span<const std::uint8_t> challenge, std::uint8_t msg_id) {
    std::uint32_t ch[4];
    for (unsigned i = 0; i < 4; i++) ch[i] = word(challenge, 1 + i);
    std::uint8_t digest[32];
    pd::mi::auth_digest(g_mi_auth.key, ch, g_mi_auth.trailing, digest);
    const unsigned off = g_mi_auth.half ? 16 : 0;
    const std::uint32_t reply_vdm = g_mi_auth.reply ? (req_vdm + 0x100u) : ((req_vdm & 0xFFFFFF00u) | 0x05u);
    std::array<std::uint32_t, 5> w = {reply_vdm, 0, 0, 0, 0};
    if (g_mi_auth.payload == 1) {   // answer with the session seed instead of a digest (the sink-flow 0104 content)
        const unsigned ki = g_mi_auth.key < pd::mi::kKeyCount ? g_mi_auth.key : 0;
        for (unsigned i = 0; i < 4; i++) w[1 + i] = pd::mi::kSessionSeed[ki][i];
    } else {
        for (unsigned i = 0; i < 4; i++) w[1 + i] = pd::mi::digest_word(digest + off, i);
    }
    Frame f;
    std::size_t n = 0;
    for (std::uint8_t b : {0x12, 0x12, 0x1B, 0x1B}) f.t[n++] = b;
    f.t[n++] = static_cast<std::uint8_t>(0x80 | (2 + 4 * w.size()));
    const std::uint16_t h = static_cast<std::uint16_t>(kMsgVendorDefined | ((g_st.rec[0x14] & 3u) << 6) | (1u << 8) |
                                                       ((msg_id & 7u) << 9) | (5u << 12));
    f.t[n++] = static_cast<std::uint8_t>(h);
    f.t[n++] = static_cast<std::uint8_t>(h >> 8);
    for (std::uint32_t v : w)
        for (int i = 0; i < 4; i++) f.t[n++] = static_cast<std::uint8_t>(v >> (8 * i));
    f.t[n++] = 0xFF;   // JAM_CRC
    f.t[n++] = 0x14;   // EOP
    f.t[n++] = 0xFE;   // TXOFF
    f.n = static_cast<std::uint8_t>(n);
    return f;
}

// Called by fusb302 for every received SOP' / SOP'' message while armed. Only SOP' is answered: the SOP'' answer
// (quirk flag kQSopPP) is not wired, and a SOP'' request must never get the cable plug's reply.
void on_sop_prime(std::uint8_t sop, std::uint16_t header, std::span<const std::uint8_t> payload) {
    if (sop != 1 || !g_st.active || (fusb302::inline_mode() && !g_st.run_scoped)) return;
    g_st.frames++;
    if (is_soft_reset(header)) {   // the cable resets its MessageID counter and Accepts with id 0
        g_st.msg_id = 0;
        const bool ok = fusb302::send_sop_prime_frame(build_accept(g_st.rec, g_st.msg_id));
        K2LOG("[SPOOF] Soft_Reset on SOP': Accept %s\n", ok ? "sent" : K2_P("FAILED"));
        if (ok) g_st.msg_id = 1;
        return;
    }
    if (is_discover_identity_req(header, payload)) g_st.requests++;
    // Any identity with the Xiaomi VID (the built-in 6A or a saved clone of it) answers the cable-auth challenge (compared at
    // challenge time: g_st.rec is lent to learn while disarmed, so a flag set at arm() could go stale). Every other identity
    // leaves it to respond() / unmatched.
    if (g_mi_auth.on && sop == 1 && is_mi_cable_challenge(header, payload) && emrec::vendor_id(g_st.rec) == emrec::kXiaomiVid) {
        const std::uint32_t req_vdm = word(payload, 0);
        Frame f = mi_auth_frame(req_vdm, payload, g_st.msg_id);
        const bool ok = fusb302::send_sop_prime_frame(f.tokens());
        // The reply words are never logged: in payload mode 1 they are the session seed. The TX frame stays visible
        // in the PD trace (wire data).
        K2LOG("[EMK] Mi cable-auth req=%08X key=%u trail=%08X half=%u reply=%u payload=%u %s\n",
              static_cast<unsigned>(req_vdm), static_cast<unsigned>(g_mi_auth.key),
              static_cast<unsigned>(g_mi_auth.trailing), static_cast<unsigned>(g_mi_auth.half), static_cast<unsigned>(g_mi_auth.reply),
              static_cast<unsigned>(g_mi_auth.payload), ok ? "sent" : K2_P("FAILED"));
        if (!ok) return;
        g_st.msg_id = (g_st.msg_id + 1) & 7;
        g_st.replies++;
        g_st.mi_answered++;
        return;
    }
    // The OnePlus challenge repeats every ~20 ms while unanswered: counted, one log line, no reply, never "unmatched".
    if (is_oppo_cable_challenge(header, payload)) {
        if (g_st.oppo_auth < 0xFFFFu) g_st.oppo_auth = std::uint16_t(g_st.oppo_auth + 1);
        if (g_st.oppo_auth == 1) K2LOG("[EMK] oppo cable challenge seen, unanswered\n");
        return;
    }
    const Outcome o = respond(g_st.rec, g_st.quirks, emk_quirk::kSopP, header, payload, g_st.msg_id);
    if (o.unmatched) {   // what a source asks beyond what this cable knows: the raw words are the way to learn it
        g_st.unmatched++;
        g_st.seen.push(emk_quirk::kSopP, header, payload);
        K2LOG("[EMK] unmatched SOP' hdr=0x%04X w0=0x%08X w1=0x%08X w2=0x%08X\n", static_cast<unsigned>(header),
              static_cast<unsigned>(word(payload, 0)), static_cast<unsigned>(word(payload, 1)), static_cast<unsigned>(word(payload, 2)));
    }
    if (o.how == Match::None) return;
    const bool ok = fusb302::send_sop_prime_frame(o.frame.tokens());
    K2LOG("[EMK] SOP' %s reply (row %u) msg_id=%u %s\n", o.how == Match::Identity ? K2_P("identity") : o.how == Match::Row ? "row" : K2_P("policy"),
          static_cast<unsigned>(o.row), static_cast<unsigned>((o.frame.t[6] >> 1) & 7), ok ? "sent" : K2_P("FAILED"));
    if (!ok) return;
    if (o.counter) g_st.msg_id = (g_st.msg_id + 1) & 7;
    g_st.replies++;
}
}  // namespace

namespace {
Err arm_checked(const emrec::Record& rec, const emk_quirk::Quirks& quirks, bool run_scoped) {
    if (!usable(rec, quirks)) return Err::Invalid;
    if (fusb302::inline_mode() && !run_scoped) return Err::Inline;
    g_st.run_scoped = run_scoped;
    g_st.rec = rec;
    g_st.quirks = quirks;
    g_st.seen.clear();
    g_st.msg_id = 0;
    g_st.replies = 0;
    g_st.mi_answered = 0;
    g_st.requests = 0;
    g_st.frames = 0;
    g_st.unmatched = 0;
    g_st.active = true;
    ++g_st.generation;
    fusb302::set_sop_prime_hook(&on_sop_prime);
    // One line per arm: which vendor auth this identity carries (only Xiaomi has one; the OnePlus protocol is not known).
    K2LOG("[EMK] cable-auth vid=%04X: %s\n", static_cast<unsigned>(emrec::vendor_id(rec)),
          emrec::vendor_id(rec) == emrec::kXiaomiVid ? (g_mi_auth.on ? K2_P("armed") : K2_P("off by config")) : K2_P("none for this vendor"));
    K2LOG("[SPOOF] armed%s: Discover Identity from the saved record, %u extra response rows\n", run_scoped ? K2_P(" for the run") : "",
          static_cast<unsigned>(quirks.count));
    return Err::Ok;
}
}  // namespace

Err arm(const emrec::Record& rec, const emk_quirk::Quirks& quirks) { return arm_checked(rec, quirks, false); }
Err arm_run(const emrec::Record& rec, const emk_quirk::Quirks& quirks) { return arm_checked(rec, quirks, true); }

void disarm() {
    if (!g_st.active) return;
    g_st.active = false;
    g_st.run_scoped = false;
    ++g_st.generation;
    fusb302::set_sop_prime_hook(nullptr);
    if (emrec::vendor_id(g_st.rec) == emrec::kXiaomiVid)   // the outcome: 0 answered = the source never sent the challenge
        K2LOG("[EMK] cable-auth outcome: %u answered\n", static_cast<unsigned>(g_st.mi_answered));
    K2LOG("[SPOOF] off: %u requests, %u replies, %u unmatched\n", static_cast<unsigned>(g_st.requests), static_cast<unsigned>(g_st.replies),
          static_cast<unsigned>(g_st.unmatched));
}

bool active() { return g_st.active; }
bool matches(const emrec::Record& rec, const emk_quirk::Quirks& quirks) { return g_st.active && g_st.rec == rec && g_st.quirks == quirks; }
std::uint32_t generation() { return g_st.generation; }
std::uint32_t replies() { return g_st.replies; }
const emrec::Record& record() { return g_st.rec; }
std::uint32_t requests() { return g_st.requests; }
std::uint32_t frames() { return g_st.frames; }
std::uint32_t unmatched() { return g_st.unmatched; }
const emk_quirk::SeenLog& seen() { return g_st.seen; }
emrec::Record& scratch_record() { return g_st.rec; }
emk_quirk::Quirks& scratch_quirks() { return g_st.quirks; }

void set_mi_auth(const MiAuthCfg& c) { g_mi_auth = c; }
std::uint32_t mi_answered() { return g_st.mi_answered; }
std::uint16_t oppo_auth() { return g_st.oppo_auth; }
void oppo_auth_reset() { g_st.oppo_auth = 0; }
MiAuthCfg mi_auth() { return g_mi_auth; }

}  // namespace k2::emk_spoof
