// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The link form of a shared record (k2/ui/qrshare_link.hpp): base64url, the text, the version digit ('1' and the schema v2 '2'
// for the card and the cable), the worst-case length, that the symbol is a version 11 code the independent reader returns
// unchanged, and the golden vectors in tests/fixtures/qrlink.tsv that tests/test_qrlink.py and tests/test_cardpage.mjs (the web
// page's decoder) read back.
//
// The golden file has one row per record: name, packed (0/1), record hex (the bytes the link carries: the v2 record for the
// version '2' rows), link text, the card as CARDS.JSON (the firmware's render_json). `K2_QRLINK_WRITE=<path>
// host-build/test_qrshare_link` rewrites it (review the diff before committing). `K2_QRCORPUS_DUMP=<path>` writes the corpus
// rows (name, type, v1 record hex, v2 hex, v2 link) that tools/qr_corpus.py --v2-check compares against its Python prototype.
//
// The two-part links (a record past one code, docs/QR_SHARE.md "Two-part link") have their own golden file,
// tests/fixtures/qrlink_parts.tsv: name, packed (0/1), the record hex as carried, part 1's link, part 2's link. The records are
// real version 7 PD Spec records past one code: the all-wide worst this writer makes, and a dense run with 20 check ids from 200 up
// (a newer writer's, which the readers skip). The stored records are frozen; `K2_QRLINK_PARTS_WRITE=1` rewrites them.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "k2/chargertest/report_card.hpp"
#include "k2/chargertest/report_card_json.hpp"
#include "k2/chargertest/spec_record.hpp"
#include "k2/core/lz.hpp"
#include "k2/ui/qr.hpp"
#include "k2/ui/qrshare.hpp"
#include "k2/ui/qrshare_link.hpp"
#include "qr_decode.hpp"
#include "card_fixtures.h"
#include "qrshare_fixtures.h"
#include "test_util.h"

#define CHECK(cond) CHECK_EQ((cond) ? 1 : 0, 1)

using namespace k2;
namespace qs = k2::qrshare;
namespace lk = k2::qrshare::link;
namespace rc = k2::report_card;
namespace ct = k2::charger_test;
using A = ct::Algorithm;
using V = ct::Verdict;
using Bytes = std::vector<std::uint8_t>;

// `json` is the card as render_json writes it for a card row, "-" for the other kinds (tests/test_qrlink.py and
// tests/test_cardpage.mjs decode those with their own decoders and compare to tests/fixtures/qrlink_decoded.json).
// `v2` rows carry the schema v2 record and the version '2' link, the form the Share view now shows; `packed` rows carry the LZ4
// block and the upper case letter (version '1'); plain rows pin the version '1' plain form.
struct Golden { std::string name; qs::Type type; Bytes rec; bool packed; std::string json; rc::Card card; Bytes raw; bool v2 = false; };
static rc::Card card_fh22();
static Bytes card_record(const rc::Card& c);
static Bytes cable_record(unsigned rows);
static std::string link_of(const Golden& g);

static std::string b64(const std::string& s) {
    char out[64];
    const std::size_t n = lk::base64url_encode({reinterpret_cast<const std::uint8_t*>(s.data()), s.size()}, out);
    return std::string(out, n);
}

// A small reader of the same alphabet, so the round trip does not lean on the encoder.
static bool b64_decode(const std::string& in, Bytes& out) {
    out.clear();
    unsigned acc = 0, bits = 0;
    for (char c : in) {
        int v = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52
              : c == '-' ? 62 : c == '_' ? 63 : -1;
        if (v < 0) return false;
        acc = acc << 6 | unsigned(v);
        bits += 6;
        if (bits >= 8) { bits -= 8; out.push_back(std::uint8_t(acc >> bits)); acc &= (1u << bits) - 1; }
    }
    return true;
}

static void test_base64url() {
    CHECK(b64("") == "");                       // RFC 4648 section 10, without the padding
    CHECK(b64("f") == "Zg");
    CHECK(b64("fo") == "Zm8");
    CHECK(b64("foo") == "Zm9v");
    CHECK(b64("foob") == "Zm9vYg");
    CHECK(b64("fooba") == "Zm9vYmE");
    CHECK(b64("foobar") == "Zm9vYmFy");
    CHECK(b64(std::string("\xfb\xff", 2)) == "-_8");   // the URL safe letters, not '+' '/'
    CHECK(b64(std::string("\xfb\xef\xbe", 3)) == "--" "--");
    CHECK_EQ(lk::b64_len(184), 246u);
    char tiny[3];
    const std::uint8_t three[3] = {1, 2, 3};
    CHECK_EQ(lk::base64url_encode(three, tiny), 0u);   // 4 characters do not fit 3
}

// The link text of a record, in the form encode() picks (v2 first for a v1 card/cable record). `v1` forces the version '1'
// form, which stays valid and decodable.
static std::string link_of(qs::Type t, const Bytes& rec, bool packed, bool v1 = false) {
    char out[lk::kMaxText + 1];
    const std::size_t n = lk::encode(t, rec, packed, out, !v1);
    return std::string(out, n);
}

static Bytes pattern(std::size_t n, unsigned seed = 7) {
    Bytes v(n);
    unsigned x = seed;
    for (auto& b : v) { x = x * 1103515245u + 12345u; b = std::uint8_t(x >> 16); }
    return v;
}

static void test_text_and_refusals() {
    const Bytes rec = pattern(40);
    const std::string t = link_of(qs::Type::Card, rec, false);
    CHECK(t.rfind(std::string(lk::kBase) + "1c.", 0) == 0);          // 40 random bytes are not a card record: v1 stays
    CHECK_EQ(t.size(), lk::kBase.size() + 3 + lk::b64_len(rec.size()));
    Bytes back;
    CHECK(b64_decode(t.substr(lk::kBase.size() + 3), back));
    CHECK(back == rec);
    CHECK(link_of(qs::Type::Card, rec, true).rfind(std::string(lk::kBase) + "1z.", 0) == 0);   // the LZ4 kind
    CHECK(t.find('=') == std::string::npos && t.find('+') == std::string::npos);                // URL safe

    for (qs::Type t : {qs::Type::Card, qs::Type::Emarker, qs::Type::PdCaps, qs::Type::Identity, qs::Type::BootInfo, qs::Type::PdSpec}) {
        CHECK(lk::supported(t));
        CHECK(lk::kind_letter(t, false) != 0 && lk::kind_letter(t, true) != 0);
        CHECK(lk::kind_letter(t, false) != lk::kind_letter(t, true));
    }
    CHECK(!lk::supported(qs::Type::Log));                                  // the log is far too big for one code
    CHECK(link_of(qs::Type::Log, rec, false).empty());
    CHECK(link_of(qs::Type::Card, {}, false).empty());                     // nothing to link
    CHECK(link_of(qs::Type::Card, pattern(lk::kMaxRecord + 1), false).empty());
    char small[40];
    CHECK_EQ(lk::encode(qs::Type::Card, rec, false, small), 0u);           // an output too small is a refusal, not a cut link
}

// The kind letters of docs/QR_SHARE.md: lower case = as built (or the v2 record), upper case = the LZ4 block; the card keeps c / z.
static void test_kind_letters() {
    const Bytes rec = pattern(40);
    const struct { qs::Type t; char plain, packed; } k[] = {{qs::Type::Card, 'c', 'z'}, {qs::Type::Emarker, 'e', 'E'},
                                                          {qs::Type::PdCaps, 'p', 'P'}, {qs::Type::Identity, 'i', 'I'},
                                                          {qs::Type::BootInfo, 'b', 'B'}, {qs::Type::PdSpec, 's', 'S'}};
    for (const auto& x : k) {
        CHECK_EQ(lk::kind_letter(x.t, false), x.plain);
        CHECK_EQ(lk::kind_letter(x.t, true), x.packed);
        CHECK(link_of(x.t, rec, false, true).rfind(std::string(lk::kBase) + "1" + x.plain + ".", 0) == 0);
        CHECK(link_of(x.t, rec, true).rfind(std::string(lk::kBase) + "1" + x.packed + ".", 0) == 0);
    }
    // Kind 't': a plain ASCII text record at version '1', never packed.
    CHECK(lk::supported(lk::kKindText));
    CHECK(lk::supported('t') && lk::supported('s') && lk::supported('S'));
    // a PD Spec run has a link form up to one code's record cap, and the Share view's buffer is under it: the link is always there
    CHECK(lk::fits(qs::Type::PdSpec, lk::kMaxRecord) && !lk::fits(qs::Type::PdSpec, lk::kMaxRecord + 1) && !lk::fits(qs::Type::PdSpec, 0));
    CHECK(qs::records::kMaxCardDeepV2 <= lk::kMaxRecord);
    CHECK(!lk::supported('x') && !lk::supported('Z'));
    CHECK(lk::fits('t', 1) && lk::fits('t', lk::kMaxRecord) && !lk::fits('t', 0) && !lk::fits('t', lk::kMaxRecord + 1));
    const Bytes text = [] {
        Bytes b(64, 0);   // "QR scan test v11 3px", NUL padded
        const char* s = "QR scan test v11 3px";
        std::memcpy(b.data(), s, std::strlen(s));
        return b;
    }();
    char out[lk::kMaxText + 1];
    const std::size_t n = lk::encode_kind('t', text, out);
    CHECK(n != 0);
    const std::string t(out, n);
    CHECK(t.rfind(std::string(lk::kBase) + "1t.", 0) == 0);
    Bytes back;
    CHECK(b64_decode(t.substr(lk::kBase.size() + 3), back));
    CHECK(back == text);
    CHECK_EQ(lk::encode_kind('t', {}, out), 0u);                          // empty text: no link
    CHECK_EQ(lk::encode_kind('t', pattern(lk::kMaxRecord + 1), out), 0u); // too long for one code
    CHECK_EQ(lk::encode_kind('x', text, out), 0u);                         // an unknown kind
    CHECK(std::string(out, lk::encode_kind('c', rec, out)) == link_of(qs::Type::Card, rec, false, true));   // the letters go through encode()
    CHECK(std::string(out, lk::encode_kind('E', rec, out)) == link_of(qs::Type::Emarker, rec, true));
}

// One code or none: the rule that decides whether the Share view offers a Link at all. The cap is one code within the look
// policy (QR version 21, 929 characters), so every record the share view can hold fits, the 510 B cable record as held too;
// a v1 card/cable record is still judged by its (smaller) v2 size first.
static void test_fits_rule() {
    CHECK_EQ(lk::kMaxVersion, 21);
    CHECK_EQ(lk::kQrBytes, 929u);                                          // version 21, level L, byte mode
    CHECK_EQ(lk::kMaxRecord, 659u);                                        // 929 - the 50 character head, 4 characters per 3 bytes
    CHECK(lk::fits(qs::Type::Emarker, 91));                                // a plain cable record as held
    CHECK(lk::fits(qs::Type::Emarker, lk::kMaxRecord));
    CHECK(!lk::fits(qs::Type::Emarker, lk::kMaxRecord + 1));
    CHECK(lk::fits(qs::Type::Emarker, 510));                               // as held, every quirk row: under the cap now
    CHECK(!lk::fits(qs::Type::Emarker, 0));
    CHECK(lk::fits(qs::Type::Card, qs::records::kMaxCard));
    CHECK(lk::fits(qs::Type::PdCaps, qs::records::kMaxPdCaps));
    CHECK(lk::fits(qs::Type::Identity, qs::records::kMaxIdentity));
    CHECK(lk::fits(qs::Type::BootInfo, 180));
    CHECK(!lk::fits(qs::Type::Log, 40));

    const Bytes eight = cable_record(8);
    CHECK_EQ(eight.size(), qs::records::kMaxEmarker);
    CHECK(lk::fits(qs::Type::Emarker, {eight.data(), eight.size()}, false));   // via v2 it is 189 B -> 302 chars
    CHECK(lk::fits(qs::Type::Emarker, {eight.data(), eight.size()}, true));    // and the 510 B as held fits too (<= 659)
    CHECK(lk::fits(qs::Type::Card, {pattern(40).data(), 40}, false));        // not a card record: the plain length rule, no v2
    const Bytes card = card_record(card_fh22());
    CHECK(lk::fits(qs::Type::Card, {card.data(), card.size()}, false));
}

// The worst case: an incompressible record of kMaxRecord bytes. At most 929 characters, a version 21 symbol (101 modules, the
// largest the look policy shows to a main camera), and the independent reader gets the text back from the matrix. One record
// byte more is refused (it would be version 22).
static void test_worst_case_fits_version_21() {
    CHECK_EQ(lk::kMaxText, 929u);
    CHECK(lk::kMaxText <= lk::kQrBytes);
    for (unsigned seed : {1u, 2u, 3u}) {
        const Bytes rec = pattern(lk::kMaxRecord, seed);
        char out[lk::kMaxText + 1];
        const std::size_t n = lk::encode(qs::Type::Emarker, rec, false, out);
        CHECK_EQ(n, lk::kMaxText);
        static std::uint8_t code[qr::buf_len_for(lk::kMaxVersion)], temp[qr::buf_len_for(lk::kMaxVersion)];
        std::memcpy(temp, out, n);
        const int modules = qr::encode_placed(code, temp, n, lk::kMaxVersion);
        CHECK_EQ(modules, 101);                                                // version 21
        const qrdec::Result d = qrdec::decode(modules, [&](int x, int y) { return qr::dark_code(code, x, y); });
        CHECK(d.ok);
        CHECK_EQ(d.version, 21);
        CHECK(d.text == std::string(out, n));
        out[n] = 'x';                                                          // one character more needs version 22
        std::memcpy(temp, out, n + 1);
        CHECK_EQ(qr::encode_placed(code, temp, n + 1, lk::kMaxVersion), 0);
    }
    char big[1000];
    CHECK_EQ(lk::encode(qs::Type::Emarker, pattern(lk::kMaxRecord + 1, 1), false, big), 0u);   // refused, not a v22 code
}

// The worst report card as the store keeps it: format 10, the full 256 byte record, plain and incompressible, 392 characters
// of the 929 of one version 21 code. Its v2 form is 83 B for a real card and at most 242 B with every field at its limit (323
// characters), still one code.
static void test_worst_card_fits_one_code() {
    static_assert(rc::kMaxRecord <= lk::kMaxRecord, "the worst card record fits one code");
    static_assert(qs::records::kMaxCardV2 <= lk::kMaxRecord, "the worst v2 card record fits one code");
    CHECK_EQ(rc::kMaxRecord, 256u);
    CHECK_EQ(lk::b64_len(rc::kMaxRecord), 342u);
    CHECK(lk::fits(qs::Type::Card, rc::kMaxRecord));
    rc::Card c = cardfx::fh22_full();
    c.n_ranges = rc::kMaxRanges;
    for (auto& r : c.range) r = {uint8_t(ct::Algorithm::SprAvs), 255, 511, 511, 511, 511, 6350};
    for (auto& u : c.ufcs) u = {255, 511, 6350};
    for (auto& g : c.group) g = {rc::GV::Fail, 51100, uint8_t(159), uint8_t(ct::Reason::Voltage), 51100};   // detail 159 packs to 6 ones
    for (auto& e : c.epr) e = {480, {rc::GV::Fail, 51100, uint8_t(159), uint8_t(63), 51100}};   // a full EPR slot
    c.cable = {0xFFFFFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFF, 0xFF};
    c.id = {0xFFFFFFFF, 0xFFFF, 0xFFFF, 255};
    c.card_no = 0xFFFF; c.runs = 0xFFFF; c.handover_ds = 0xFFFF;
    c.fw = c.boots = c.uptime_s = 0xFFFFFFFF;
    c.times = 255; c.last_boots = 0xFFFF; c.last_uptime_s = 0xFFFFFF;
    std::strcpy(c.name, "12345678901234567890");
    const Bytes rec = card_record(c);
    CHECK_EQ(rec.size(), rc::kMaxRecord);
    const std::string t = link_of(qs::Type::Card, rec, false, true);
    CHECK_EQ(t.size(), 392u);
    CHECK(t.size() <= lk::kMaxText);
    // ... and its v2 form: 242 B worst case, 323 characters, still a version 11 code
    Bytes v2(qs::records::kMaxEmarker);
    const std::size_t vn = qs::records::pack_v2(qs::Type::Card, rec, v2);
    CHECK(vn <= qs::records::kMaxCardV2);   // the bit-count bound (242 B) covers the sweep and level blocks too; the packed worst card is 204 B
    CHECK_EQ(vn, 204u);
    v2.resize(vn);
    char out[lk::kMaxText + 1];
    const std::size_t n2 = lk::encode_v2(qs::Type::Card, v2, out);
    CHECK(n2 != 0);
    CHECK(std::string(out, n2).rfind(std::string(lk::kBase) + "2c.", 0) == 0);
    CHECK_EQ(n2, lk::kHead + lk::b64_len(vn));
    CHECK_EQ(n2, 322u);
    CHECK(n2 <= lk::kQrBytes);
    static qr::Workspace w;
    const int modules = qr::encode_text(out, w, qr::kMaxVersion);
    CHECK(modules >= 21 && modules <= 65);   // 322 characters: a version 12 code (65 modules)
    const qrdec::Result d = qrdec::decode(modules, [&](int x, int y) { return qr::dark(w, x, y); });
    CHECK(d.ok);
    CHECK(d.text == std::string(out, n2));

    // format 11: the same worst card at Deep with the worst Deep block (3274 bits, 412 B) is one code: 921 characters of 929.
    // Format 12 / 13's worst block (the Xiaomi section and the spec ranges on top, kMaxBits) would not fit one code: pack_v2 leaves it
    // out whole.
    c.level = ct::Level::Deep;
    const Bytes drec = card_record(c);
    const auto worst_blob = [](unsigned nbits) {
        Bytes b(2 + (nbits + 7) / 8);
        b[0] = std::uint8_t(nbits); b[1] = std::uint8_t(nbits >> 8);
        for (std::size_t i = 2; i < b.size(); i++) b[i] = std::uint8_t(0xA7 ^ (i * 29));
        if (nbits % 8) b.back() &= std::uint8_t((1u << (nbits % 8)) - 1);
        return b;
    };
    const unsigned v11_bits = rc::deep::kMaxBits - unsigned(qs::records::kMiWorstBits) - rc::deep::kSpecRangesBits - rc::deep::kSpecExtBits - rc::deep::kDepthBits -
                              unsigned(specsec::kCells - specsec::kCellsV1) * rc::deep::kCellFailBits;   // format 11 had kCellsV1 cells
    CHECK_EQ(v11_bits, 3274u);
    const Bytes blob = worst_blob(v11_bits);
    CHECK(rc::deep::blob_valid(blob));
    Bytes dv2(qs::records::kMaxCardDeepV2);
    const std::size_t dn = qs::records::pack_v2(qs::Type::Card, drec, dv2, blob);
    CHECK(dn != 0 && dn <= qs::records::kMaxCardDeepV11 && dn <= lk::kMaxRecord);
    CHECK_EQ(dn, 204u + 1 + (1 + 12 + v11_bits + 7) / 8);   // the packed worst card, the level byte, the block (the 653 B bound has slack)
    {
        Bytes over(qs::records::kMaxCardDeepV2);
        CHECK_EQ(qs::records::pack_v2(qs::Type::Card, drec, over, worst_blob(rc::deep::kMaxBits)), 205u);   // the card alone
        Bytes share(lk::kMaxPartsRecord);   // the share buffer holds a two-part link now: a card still stays one code
        CHECK_EQ(qs::records::pack_v2(qs::Type::Card, drec, share, worst_blob(rc::deep::kMaxBits)), 205u);
        CHECK_EQ(lk::link_parts(qs::Type::Card, qs::records::pack_v2(qs::Type::Card, drec, share, blob)), 1u);
    }
    dv2.resize(dn);
    char dout[lk::kMaxText + 1];
    const std::size_t dl = lk::encode_v2(qs::Type::Card, dv2, dout);
    CHECK_EQ(dl, lk::kHead + lk::b64_len(dn));
    CHECK(dl != 0 && dl <= lk::kQrBytes);
    CHECK_EQ(qs::records::kMaxCardDeepV11, 653u);
    CHECK_EQ(lk::kHead + lk::b64_len(qs::records::kMaxCardDeepV11), 921u);
    CHECK_EQ(qs::records::kMaxCardDeepV2, lk::kMaxRecord);   // the cap pack_v2 holds a block to: one code
    static std::uint8_t dcode[qr::buf_len_for(lk::kMaxVersion)], dtemp[qr::buf_len_for(lk::kMaxVersion)];
    std::memcpy(dtemp, dout, dl);
    const int dm = qr::encode_placed(dcode, dtemp, dl, lk::kMaxVersion);
    CHECK(dm != 0 && dm <= 101);
    const qrdec::Result dd = qrdec::decode(dm, [&](int x, int y) { return qr::dark_code(dcode, x, y); });
    CHECK(dd.ok);
    CHECK(dd.text == std::string(dout, dl));
}

// ---- the golden cards ----------------------------------------------------------------------------

static ct::Step step(A a, ct::Group g, std::uint8_t pos, unsigned mv, V v, unsigned measured = 0, ct::Reason why = ct::Reason::None,
                     std::uint32_t pdo = 0, bool cont = false, bool avs = false, std::uint8_t detail = 0) {
    ct::Step s;
    s.algorithm = a; s.group = g; s.pos = pos; s.mv = std::uint16_t(mv); s.verdict = v; s.measured_mv = std::uint16_t(measured);
    s.reason = why; s.pdo = pdo; s.continuous = cont; s.avs = avs; s.detail = detail;
    return s;
}

static ct::Evidence evidence(std::uint8_t pdos, std::uint8_t rev, std::uint8_t flags) {
    ct::Evidence e;
    e.wire_rev = rev; e.num_pdos = pdos; e.flags = flags;
    return e;
}

// Baseus FH22 100 W (hardware 2026-11-08): fixed PDOs pass, the PPS 5-21 V APDO stops at 19.4 V (Capped), QC does not answer.
static rc::Card card_fh22() {
    constexpr std::uint32_t kP = (3u << 30) | (210u << 17) | (50u << 8) | 100;   // 5-21 V 5 A
    const std::vector<ct::Step> steps = {
        step(A::Pd3Fixed, ct::Group::Pd, 1, 5000, V::Pass, 5030),
        step(A::Pd3Fixed, ct::Group::Pd, 2, 9000, V::Pass, 9010),
        step(A::Pd3Fixed, ct::Group::Pd, 3, 12000, V::Pass, 12010),
        step(A::Pd3Fixed, ct::Group::Pd, 4, 15000, V::Pass, 15020),
        step(A::Pd3Fixed, ct::Group::Pd, 5, 20000, V::Pass, 19413),
        step(A::Pps, ct::Group::Pd, 6, 5000, V::Pass, 5040, ct::Reason::None, kP, true),
        step(A::Pps, ct::Group::Pd, 6, 13000, V::Pass, 12965, ct::Reason::None, kP, true),
        step(A::Pps, ct::Group::Pd, 6, 21000, V::Fail, 19419, ct::Reason::Capped, kP, true),
        step(A::Qc2, ct::Group::Qc2, 0, 9000, V::Skip, 0, ct::Reason::NoOffer),
        step(A::Afc, ct::Group::Afc, 0, 9000, V::Skip, 0, ct::Reason::NoOffer),
    };
    rc::Identity id{.fp = 0x6B8A1F3C, .vid = 0, .pid = 0, .pdp_w = 100};
    rc::Card c = rc::build(steps, evidence(6, 3, ct::PpsOffer), {}, id, {.fw = 0x0FCB3128, .boots = 41, .uptime_s = 905},
                           ct::State::Done, ct::Reason::None);
    c.card_no = 7; c.runs = 2;
    std::strcpy(c.name, "FH22 100W");
    return c;
}

// The FH22 card re-tested three more times with the same results (format 7 repeat block): 4 runs of one result, the latest at boot 44
// after 1 h 2 m of uptime. The links and the decoders must show the repeat count.
static rc::Card card_fh22_repeat() {
    rc::Card c = card_fh22();
    c.runs = 5; c.times = 4; c.last_boots = 44; c.last_uptime_s = 3725;
    return c;
}

// Everything offered and everything reached: fixed levels, PPS and AVS in full, the EPR levels, QC and UFCS, a real cable.
static rc::Card card_all_pass() {
    constexpr std::uint32_t kP = (3u << 30) | (210u << 17) | (33u << 8) | 60;   // PPS 3.3-21 V 3 A
    const std::vector<ct::Step> steps = {
        step(A::Pd3Fixed, ct::Group::Pd, 1, 5000, V::Pass, 5020),
        step(A::Pd3Fixed, ct::Group::Pd, 2, 9000, V::Pass, 9010),
        step(A::Pd3Fixed, ct::Group::Pd, 3, 15000, V::Pass, 15010),
        step(A::Pd3Fixed, ct::Group::Pd, 4, 20000, V::Pass, 19950),
        step(A::Pps, ct::Group::Pd, 5, 3300, V::Pass, 3310, ct::Reason::None, kP, true),
        step(A::Pps, ct::Group::Pd, 5, 21000, V::Pass, 20990, ct::Reason::None, kP, true),
        step(A::Qc2, ct::Group::Qc2, 0, 9000, V::Pass, 8950),
        step(A::Qc3, ct::Group::Qc3, 0, 12000, V::Pass, 11900),
        step(A::Ufcs, ct::Group::Ufcs, 0, 20000, V::Pass, 19900),
    };
    rc::Identity id{.fp = 0x00C0FFEE, .vid = 0x2717, .pid = 0x1234, .pdp_w = 65};
    rc::Cable cable{.seq = 3, .vid = 0x2B1A, .pid = 0x0102, .max_mv = 50000, .max_ma = 5000, .kind = rc::kCableKindReal,
                    .flags = rc::kCableObserved};
    rc::Card c = rc::build(steps, evidence(5, 3, ct::PpsOffer), {}, id, {.fw = 0x0FCB3128, .boots = 12, .uptime_s = 3600},
                           ct::State::Done, ct::Reason::None, cable);
    c.card_no = 12; c.runs = 1;
    c.epr[0] = {280, {rc::GV::Pass, 28000, 0, 0, 0}};
    c.epr[1] = {360, {rc::GV::Pass, 36000, 0, 0, 0}};
    std::strcpy(c.name, "Desk 65W");
    return c;
}

static Bytes card_record(const rc::Card& c) {
    Bytes rec(rc::kMaxRecord);
    rec.resize(rc::encode_card(rec, c));
    return rec;
}

// The golden rows: every card as its v2 link (the form the Share view shows) plus two version '1' card vectors (plain and
// packed) so the old links stay pinned; every cable as v2, the 8-row one included (510 B raw -> 189 B v2 -> a 302 character link),
// plus one packed v1 cable; the other kinds plain and packed; and one kind 't' text record.
static Golden golden_v2(const char* name, qs::Type t, const Bytes& raw) {
    Golden g{name, t, Bytes(qs::records::kMaxEmarker), false, "-", {}, raw, true};
    g.rec.resize(qs::records::pack_v2(t, raw, g.rec));
    return g;
}

static Golden golden_card_v2(const char* name, const rc::Card& c) {
    Golden g = golden_v2(name, qs::Type::Card, card_record(c));
    g.card = c;
    char js[rc::kJsonMax];
    g.json.assign(js, rc::render_json(c, js));
    return g;
}

// The version '1' forms of a card: plain (the record as the store keeps it) and packed (its LZ4 block when that pays).
static Golden golden_card_v1(const char* name, const rc::Card& c, bool pack) {
    Golden g{name, qs::Type::Card, card_record(c), false, {}, c, card_record(c), false};
    if (pack) {
        Bytes z(lz::bound(g.rec.size()));
        if (const std::size_t n = qs::pack(g.rec, z)) { z.resize(n); g.rec = z; g.packed = true; }
    }
    char js[rc::kJsonMax];
    g.json.assign(js, rc::render_json(c, js));
    return g;
}

// Any other record: `force` makes the LZ4 block even when it saves nothing, so every upper case kind has a golden link.
static Golden golden_of(const char* name, qs::Type t, const Bytes& rec, bool force = false) {
    Golden g{name, t, rec, false, "-", {}, rec, false};
    Bytes z(lz::bound(rec.size()));
    const std::size_t n = force ? lz::compress(rec, z) : qs::pack(rec, z);
    if (n != 0) { z.resize(n); g.rec = z; g.packed = true; }
    return g;
}

template <typename F>
static Bytes build(F f, std::size_t cap) {
    Bytes b(cap);
    b.resize(f(std::span<std::uint8_t>(b)));
    return b;
}

// A source with the EPR levels (hardware shape: fixed 5 9 15 20 V, PPS, then 28 V, 36 V and the EPR AVS range).
static pd::SourceCaps caps_epr_real() {
    pd::SourceCaps c;
    c.valid = true;
    c.num_pdos = 10;
    c.active_cc = 2;
    c.spec_rev = 2;
    c.epr = true;
    c.raw_header = 0x5BB1;
    const std::uint32_t w[10] = {0x2A01912Cu | (1u << 23), 0x0002D12Cu, 0x0003C12Cu, 0x0004B1F4u, 3u << 30 | 210u << 17 | 33u << 8 | 100u,
                                 0, 0, 560u << 10 | 500u, 720u << 10 | 400u, 3u << 30 | 1u << 28 | 280u << 17 | 150u << 8 | 140u};
    for (unsigned i = 0; i < 10; i++) c.pdos[i].raw = w[i];
    return c;
}

static Bytes identity_record() {
    return build([](auto o) { return qs::records::identity("1.0", "fcb3128-dirty", 1, o); }, qs::records::kMaxIdentity);
}

// The e-marker record of a cable with `rows` response rows (as the Share page builds it, before the v2 re-pack).
static Bytes cable_record(unsigned rows) {
    return build([&](auto o) {
        return qs::records::emarker(qsfx::oneplus_mag_clone(), "OnePlus 100W mag", qsfx::quirk_rows(rows), o);
    }, qs::records::kMaxEmarker);
}

// The golden rows: every card as its v2 link (the form the Share view shows) plus two version '1' card vectors (plain and
// packed) so the old links stay pinned; every cable as v2, the 8-row one included (510 B raw -> 189 B v2 -> a 302 character link),
// plus one packed v1 cable; the other kinds plain and packed; and one kind 't' text record.
static std::vector<Golden> goldens() {
    namespace r = qs::records;
    using T = qs::Type;
    std::vector<Golden> g = {golden_card_v2("fh22", card_fh22()), golden_card_v2("allpass", card_all_pass()),
                             golden_card_v2("fh22_full", cardfx::fh22_full()), golden_card_v2("ufcs_modes", cardfx::ufcs_modes()),
                             golden_card_v2("fh22_repeat", card_fh22_repeat())};
    g.push_back(golden_card_v1("fh22_plain", card_fh22(), false));
    g.push_back(golden_card_v1("fh22_lz", card_fh22(), true));
    g.push_back(golden_v2("emk_plain", T::Emarker,
                          build([](auto o) { return r::emarker(emrec::builtin_cable(1), "EPR 50V 5A", {}, o); }, r::kMaxEmarker)));
    g.push_back(golden_v2("emk_clone", T::Emarker, cable_record(0)));
    g.push_back(golden_v2("emk_rows2", T::Emarker, cable_record(2)));
    g.push_back(golden_v2("emk_rows4", T::Emarker, cable_record(4)));
    g.push_back(golden_v2("emk_rows8", T::Emarker, cable_record(8)));   // 510 B raw: no v1 link, a v2 one now
    g.push_back(golden_v2("emk_req", T::Emarker,
                          build([](auto o) {
                              return r::emarker(qsfx::oneplus_mag_clone(), "OnePlus 100W mag", qsfx::quirk_rows_req(), o);
                          }, r::kMaxEmarker)));   // rows with request constraints (nreq 1 and 2, a partial header mask)
    g.push_back(golden_of("emk_rows4_lz", T::Emarker, cable_record(4)));
    g.push_back(golden_of("pdcaps_spr", T::PdCaps, build([](auto o) { return r::pdcaps(qsfx::caps_spr(), o); }, r::kMaxPdCaps)));
    g.push_back(golden_of("pdcaps_epr", T::PdCaps, build([](auto o) { return r::pdcaps(caps_epr_real(), o); }, r::kMaxPdCaps)));
    g.push_back(golden_of("pdcaps_epr_lz", T::PdCaps, build([](auto o) { return r::pdcaps(caps_epr_real(), o); }, r::kMaxPdCaps), true));
    g.push_back(golden_of("pdspec", T::PdSpec, qsfx::pdspec_record(qsfx::pdspec_result_v2())));
    g.push_back(golden_of("pdspec_lz", T::PdSpec, qsfx::pdspec_record(qsfx::pdspec_result_v2()), true));
    g.push_back(golden_of("pdspec_v1", T::PdSpec, qsfx::pdspec_record(qsfx::pdspec_result_v1())));
    g.push_back(golden_of("pdspec_v3", T::PdSpec, qsfx::pdspec_record_v3(qsfx::PdSpecV3{})));
    g.push_back(golden_of("pdspec_v7", T::PdSpec, qsfx::pdspec_record_v7()));
    g.push_back(golden_of("identity", T::Identity, identity_record()));
    g.push_back(golden_of("identity_lz", T::Identity, identity_record(), true));
    g.push_back(golden_of("boot", T::BootInfo, build([](auto o) { return r::boot(qsfx::boot_snapshot(), o); }, 256)));
    g.push_back(golden_of("boot_lz", T::BootInfo, build([](auto o) { return r::boot(qsfx::boot_snapshot(), o); }, 256), true));
    // The kind 't' text record of the qrtest scan-test links: ASCII, NUL padded.
    {
        Golden t{"qrtest", T::BootInfo, Bytes(64, 0), false, "-", {}, {}, false};
        const char* s = "QR scan test v11 3px";
        std::memcpy(t.rec.data(), s, std::strlen(s));
        t.raw = t.rec;
        g.push_back(t);
    }
    return g;
}

static std::string link_of(const Golden& g) {
    char out[lk::kMaxText + 1];
    std::size_t n = 0;
    if (g.name == "qrtest") n = lk::encode_kind('t', g.rec, out);
    else if (g.v2) n = lk::encode_v2(g.type, g.rec, out);
    else n = lk::encode(g.type, g.rec, g.packed, out, false);   // the pinned version '1' form of the row
    return std::string(out, n);
}

// The 8-row quirk cable: 510 B raw, 239 B packed. Under the old one-v11-code cap (203 B) it had no link form in v1; its v2 record
// is 189 B, a 302 character link, a v11 code. The cap is now one v21 code (659 B), so the 510 B record as held fits too, but the
// smaller v2 code still wins in encode().
static void test_big_cable_has_a_v2_link() {
    const Golden eight = golden_v2("rows8", qs::Type::Emarker, cable_record(8));
    CHECK_EQ(eight.raw.size(), qs::records::kMaxEmarker);
    CHECK_EQ(eight.rec.size(), 189u);
    CHECK(lk::fits(qs::Type::Emarker, eight.raw.size()));                // as held in v1: a link form too, since the cap is v21
    CHECK(lk::fits(qs::Type::Emarker, {eight.raw.data(), eight.raw.size()}, false));
    const std::string t = link_of(eight);
    CHECK(t.rfind(std::string(lk::kBase) + "2e.", 0) == 0);
    CHECK_EQ(t.size(), 302u);
    CHECK(t.size() <= lk::kMaxText);
    static qr::Workspace w;
    const int n = qr::encode_text(t.c_str(), w, qr::kMaxVersion);
    CHECK(n >= 21 && n <= 61);                                           // one version 11 code
    const qrdec::Result d = qrdec::decode(n, [&](int x, int y) { return qr::dark(w, x, y); });
    CHECK(d.ok);
    CHECK(d.text == t);
    for (unsigned rows : {0u, 2u, 4u}) {
        const Golden g = golden_v2("rows", qs::Type::Emarker, cable_record(rows));
        CHECK(lk::fits(qs::Type::Emarker, {g.raw.data(), g.raw.size()}, false));
        CHECK(!link_of(g).empty());
    }
}

// A v1 card or cable record is re-packed to v2 by encode() when that fits one code (the smaller code wins); the v1 forms stay
// available and decodable.
static void test_encode_picks_v2() {
    const Bytes card = card_record(card_fh22());
    Bytes v2(qs::records::kMaxEmarker);
    const std::size_t vn = qs::records::pack_v2(qs::Type::Card, card, v2);
    CHECK(vn != 0 && vn < card.size());
    v2.resize(vn);
    const std::string auto_link = link_of(qs::Type::Card, card, false);
    CHECK(auto_link.rfind(std::string(lk::kBase) + "2c.", 0) == 0);     // v2 preferred
    CHECK(auto_link.size() < link_of(qs::Type::Card, card, false, true).size());
    CHECK(link_of(qs::Type::Card, card, false, true).rfind(std::string(lk::kBase) + "1c.", 0) == 0);   // forced v1
    Bytes z(lz::bound(card.size()));
    const std::size_t zn = qs::pack(card, z);
    CHECK(zn != 0);
    z.resize(zn);
    CHECK(link_of(qs::Type::Card, z, true).rfind(std::string(lk::kBase) + "1z.", 0) == 0);              // a block stays v1 packed
    CHECK(link_of(qs::Type::Card, z, true, true).size() == link_of(qs::Type::Card, z, true).size());
    // encode_v2 emits an already packed v2 record; garbage is refused
    char out[lk::kMaxText + 1];
    CHECK_EQ(lk::encode_v2(qs::Type::Card, v2, out), lk::kHead + lk::b64_len(vn));
    CHECK_EQ(lk::encode_v2(qs::Type::Card, card, out), 0u);             // not a v2 record
    CHECK_EQ(lk::encode_v2(qs::Type::PdCaps, v2, out), 0u);             // only the card and the cable have v2
    // the v2 payload of the picked link is the packed record
    Bytes back;
    CHECK(b64_decode(auto_link.substr(lk::kBase.size() + 3), back));
    CHECK(back == v2);
    // a cable record: same rule
    const Bytes emk = cable_record(2);
    CHECK(link_of(qs::Type::Emarker, emk, false).rfind(std::string(lk::kBase) + "2e.", 0) == 0);
    CHECK(link_of(qs::Type::Emarker, emk, false, true).rfind(std::string(lk::kBase) + "1e.", 0) == 0);
}

static std::string hex(const Bytes& b) {
    static const char* d = "0123456789abcdef";
    std::string s;
    for (auto x : b) { s += d[x >> 4]; s += d[x & 15]; }
    return s;
}

static std::string row_of(const Golden& g) {
    return g.name + "\t" + (g.packed ? "1" : "0") + "\t" + hex(g.rec) + "\t" + link_of(g) + "\t" + g.json;
}

static std::vector<std::vector<std::string>> read_golden(const char* path = "tests/fixtures/qrlink.tsv") {
    std::vector<std::vector<std::string>> rows;
    std::ifstream in(path);
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> f;
        std::stringstream ss(line);
        std::string cell;
        while (std::getline(ss, cell, '\t')) f.push_back(cell);
        rows.push_back(f);
    }
    return rows;
}

static void test_cards_are_what_the_ui_tests_say() {
    const rc::Card c = card_fh22();
    CHECK_EQ(c.n_ranges, 1);
    CHECK_EQ(c.range[0].max_dv, 194);                 // the cap: reached 19.4 V
    CHECK_EQ(c.range[0].fail_dv, 210);
    CHECK_EQ(c.group[unsigned(ct::Group::Pd)].reason, int(ct::Reason::Capped));
    const rc::Card a = card_all_pass();
    CHECK_EQ(int(a.group[unsigned(ct::Group::Pd)].verdict), int(rc::GV::Pass));
    CHECK_EQ(a.range[0].max_dv, a.range[0].hi_dv);
    CHECK_EQ(a.range[0].fail_dv, 0);
}

// The corpus rows for tools/qr_corpus.py --v2-check: name, type, the v1 record, the firmware's v2 record, its v2 link.
static void dump_corpus(const char* path) {
    std::ofstream o(path);
    o << "# name\ttype\tv1 hex\tv2 hex\tv2 link\n";
    for (const Golden& g : goldens()) {
        if (!qs::records::has_v2(g.type)) continue;
        Bytes v2(qs::records::kMaxEmarker);
        const std::size_t n = qs::records::pack_v2(g.type, g.raw, v2);
        if (n == 0) continue;
        v2.resize(n);
        char out[lk::kMaxText + 1];
        const std::size_t ln = lk::encode_v2(g.type, v2, out);
        o << g.name << "\t" << unsigned(g.type) << "\t" << hex(g.raw) << "\t" << hex(v2) << "\t" << std::string(out, ln) << "\n";
    }
    // the synthetic all-limits card as well (the worst case for the v2 packer)
    rc::Card c = cardfx::fh22_full();
    c.n_ranges = rc::kMaxRanges;
    for (auto& r : c.range) r = {uint8_t(ct::Algorithm::SprAvs), 255, 511, 511, 511, 511, 6350};
    for (auto& u : c.ufcs) u = {255, 511, 6350};
    for (auto& g : c.group) g = {rc::GV::Fail, 51100, uint8_t(159), uint8_t(ct::Reason::Voltage), 51100};
    for (auto& e : c.epr) e = {480, {rc::GV::Fail, 51100, uint8_t(159), uint8_t(63), 51100}};   // a full EPR slot
    c.cable = {0xFFFFFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFF, 0xFF};
    c.id = {0xFFFFFFFF, 0xFFFF, 0xFFFF, 255};
    c.card_no = 0xFFFF; c.runs = 0xFFFF; c.handover_ds = 0xFFFF;
    c.fw = c.boots = c.uptime_s = 0xFFFFFFFF;
    c.times = 255; c.last_boots = 0xFFFF; c.last_uptime_s = 0xFFFFFF;
    c.rebalanced = 255;   // the v8 varint's worst case (2 bytes)
    std::strcpy(c.name, "12345678901234567890");
    const Bytes rec = card_record(c);
    Bytes v2(qs::records::kMaxEmarker);
    const std::size_t n = qs::records::pack_v2(qs::Type::Card, rec, v2);
    v2.resize(n);
    char out[lk::kMaxText + 1];
    const std::size_t ln = lk::encode_v2(qs::Type::Card, v2, out);
    o << "card_worst\t4\t" << hex(rec) << "\t" << hex(v2) << "\t" << std::string(out, ln) << "\n";
    std::printf("wrote %s\n", path);
}

static void test_golden() {
    if (const char* w = std::getenv("K2_QRLINK_WRITE")) {
        std::ofstream o(w);
        o << "# name\tpacked\trecord hex (the bytes the link carries: the v2 record on a version '2' row)\tlink text\tcard JSON (render_json), \"-\" for a record that is not a card\n";
        for (const Golden& g : goldens()) o << row_of(g) << "\n";
        std::printf("wrote %s\n", w);
    }
    if (const char* d = std::getenv("K2_QRCORPUS_DUMP")) dump_corpus(d);
    const auto rows = read_golden();
    const auto gs = goldens();
    CHECK_EQ(rows.size(), gs.size());
    std::size_t worst_card_link = 0;
    for (std::size_t i = 0; i < gs.size() && i < rows.size(); i++) {
        const auto& r = rows[i];
        CHECK_EQ(r.size(), 5u);
        if (r.size() != 5) continue;
        CHECK(r[0] == gs[i].name);
        CHECK(r[1] == (gs[i].packed ? "1" : "0"));
        CHECK(r[2] == hex(gs[i].rec));
        CHECK(r[3] == link_of(gs[i]));
        CHECK(r[4] == gs[i].json);
        CHECK(r[3].size() <= lk::kMaxText);
        if (gs[i].v2 && gs[i].type == qs::Type::Card) worst_card_link = std::max(worst_card_link, r[3].size());
        // The reader side: strip the address, decode, inflate when marked, and the record is the one that went in.
        const std::string& t = r[3];
        const char version = t[lk::kBase.size()];
        const char kind = t[lk::kBase.size() + 1];
        CHECK(t[lk::kBase.size() + 2] == '.');
        if (gs[i].v2) {
            CHECK_EQ(version, lk::kVersionV2);
            CHECK(kind == lk::kind_letter(gs[i].type, false));
            CHECK(!gs[i].packed);
            Bytes rec;
            CHECK(b64_decode(t.substr(lk::kBase.size() + 3), rec));
            CHECK(rec == gs[i].rec);                       // the v2 record the firmware packed
            Bytes again(qs::records::kMaxEmarker);
            CHECK_EQ(qs::records::pack_v2(gs[i].type, gs[i].raw, again), rec.size());
            again.resize(rec.size());
            CHECK(again == rec);
        } else if (gs[i].name == "qrtest") {
            CHECK_EQ(version, lk::kVersion);
            CHECK_EQ(kind, 't');
            Bytes rec;
            CHECK(b64_decode(t.substr(lk::kBase.size() + 3), rec));
            CHECK(rec == gs[i].rec);
        } else {
            CHECK_EQ(version, lk::kVersion);
            CHECK(kind == lk::kind_letter(gs[i].type, gs[i].packed));
            Bytes rec;
            CHECK(b64_decode(t.substr(lk::kBase.size() + 3), rec));
            if (gs[i].packed) {
                Bytes raw(qs::records::kMaxEmarker);
                const std::size_t n = lz::decompress(rec, raw);
                CHECK(n != lz::kError);
                raw.resize(n == lz::kError ? 0 : n);
                rec = raw;
            }
            if (gs[i].type == qs::Type::Card) {
                CHECK_EQ(rec.size(), rc::kMaxRecord);
                rc::Card d;
                CHECK(rec.size() > 4 && rc::decode_card(std::span(rec).subspan(4, std::min<std::size_t>(rc::kPayload, rec.size() - 4)), d));   // v1 rows pin older (shorter) records too
                CHECK(d == gs[i].card);
            } else {
                CHECK(rec == gs[i].raw);
            }
        }
        // And it is one QR symbol the link encoder allows (a card link grew to 392 characters with v10: version 13;
        // lk::kMaxVersion is the cap, the share view reads it, qrview.hpp).
        static std::vector<std::uint8_t> code(qr::buf_len_for(lk::kMaxVersion)), temp(qr::buf_len_for(lk::kMaxVersion));
        const int n = qr::encode_version(t, code.data(), temp.data(), qr::buf_len_for(lk::kMaxVersion), lk::kMaxVersion);
        CHECK(n >= 21 && n <= lk::kMaxVersion * 4 + 17);
        const qrdec::Result q = qrdec::decode(n, [&](int x, int y) { return qr::dark_code(code.data(), x, y); });
        CHECK(q.ok);
        CHECK(q.text == t);
    }
    // The real cards' v2 links stay well under the cap: at most 40 % of the 929 characters of a version 21 code (they are version
    // 11 or smaller, so a card never needs the 2 px symbol).
    CHECK(worst_card_link != 0);
    CHECK(worst_card_link * 100 <= 40 * lk::kQrBytes);
}

// The frozen v5 cards (tests/fixtures/qrlink_v5.tsv, 184 byte records from before the UFCS modes): their version '1' links still
// decode, the card reads back with no modes, and its JSON is what v5 firmware wrote (no "ufcs" key). A 184 byte record is under
// the 659 limit.
static void test_v5_links_still_decode() {
    const auto rows = read_golden("tests/fixtures/qrlink_v5.tsv");
    CHECK_EQ(rows.size(), 5u);
    for (const auto& r : rows) {
        CHECK_EQ(r.size(), 5u);
        if (r.size() != 5) continue;
        CHECK_EQ(r[3][lk::kBase.size()], '1');
        Bytes rec;
        CHECK(b64_decode(r[3].substr(lk::kBase.size() + 3), rec));
        if (r[1] == "1") {
            Bytes raw(qs::records::kMaxEmarker);
            const std::size_t n = lz::decompress(rec, raw);
            CHECK(n != lz::kError);
            raw.resize(n == lz::kError ? 0 : n);
            rec = raw;
        }
        CHECK_EQ(rec.size(), size_t(184));
        if (rec.size() != 184) continue;
        std::array<std::uint8_t, rc::kPayload> payload{};   // the store's zero padding to the current payload
        std::memcpy(payload.data(), rec.data() + 4, 178);
        rc::Card d;
        CHECK(rc::decode_card(payload, d));
        CHECK_EQ(d.format, 5u);
        CHECK_EQ(rc::ufcs_modes(d), 0u);
        char js[rc::kJsonMax];
        CHECK(std::string(js, rc::render_json(d, js)) == r[4]);
    }
}

// The frozen v16 cards (tests/fixtures/qrlink_v16.tsv, links shared before format 17): the version '1' rows decode to a format 16
// card whose JSON is the current golden's; the version '2' rows carry the v2 packing of that same card (format byte apart).
static void test_v16_links_still_decode() {
    const auto rows = read_golden("tests/fixtures/qrlink_v16.tsv");
    CHECK_EQ(rows.size(), 7u);
    const auto gs = goldens();
    for (const auto& r : rows) {
        CHECK_EQ(r.size(), 5u);
        if (r.size() != 5) continue;
        const Golden* g = nullptr;
        for (const auto& x : gs) if (x.name == r[0]) g = &x;
        CHECK(g != nullptr);
        if (!g) continue;
        CHECK(r[4] == g->json);   // the same card as the current row
        Bytes rec;
        CHECK(b64_decode(r[3].substr(lk::kBase.size() + 3), rec));
        if (r[3][lk::kBase.size()] == lk::kVersionV2) {
            CHECK_EQ(rec.size(), g->rec.size());   // v2: the same packing, only the format byte and the CRC moved
            continue;
        }
        if (r[1] == "1") {
            Bytes raw(qs::records::kMaxEmarker);
            const std::size_t n = lz::decompress(rec, raw);
            CHECK(n != lz::kError);
            raw.resize(n == lz::kError ? 0 : n);
            rec = raw;
        }
        CHECK_EQ(rec.size(), rc::kMaxRecord);
        if (rec.size() != rc::kMaxRecord) continue;
        rc::Card d;
        CHECK(rc::decode_card(std::span(rec).subspan(4, rc::kPayload), d));
        CHECK_EQ(d.format, 16u);
        char js[rc::kJsonMax];
        CHECK(std::string(js, rc::render_json(d, js)) == r[4]);
        d.format = g->card.format;
        CHECK(d == g->card);
    }
}


// ---- two-part links -------------------------------------------------------------------------------------------------------------

namespace sp = k2::specsec;
namespace psc = k2::pdspec;

static std::string part_of(qs::Type t, const Bytes& rec, bool packed, unsigned i) {
    char out[lk::kMaxPartText + 1];
    const std::size_t n = lk::encode_part(t, rec, packed, false, i, out);
    return std::string(out, n);
}

// The rule: one code up to kMaxRecord, two parts up to kMaxPartsRecord (each a version 20 link), none past it or for the log.
static void test_two_part_rule() {
    CHECK_EQ(lk::kMaxPartSlice, 600u);
    CHECK_EQ(lk::kMaxPartsRecord, 1200u);
    CHECK_EQ(lk::kMaxPartText, 858u);                              // version 20's byte capacity, to the character
    CHECK_EQ(lk::link_parts(qs::Type::PdSpec, 0), 0u);
    CHECK_EQ(lk::link_parts(qs::Type::PdSpec, 300), 1u);
    CHECK_EQ(lk::link_parts(qs::Type::PdSpec, lk::kMaxRecord), 1u);
    CHECK_EQ(lk::link_parts(qs::Type::PdSpec, lk::kMaxRecord + 1), 2u);
    CHECK_EQ(lk::link_parts(qs::Type::PdSpec, lk::kMaxPartsRecord), 2u);
    CHECK_EQ(lk::link_parts(qs::Type::PdSpec, lk::kMaxPartsRecord + 1), 0u);
    CHECK_EQ(lk::link_parts(qs::Type::Log, 900), 0u);
    char out[lk::kMaxPartText + 1];
    CHECK_EQ(lk::encode_part(qs::Type::PdSpec, pattern(500), false, false, 0, out), 0u);   // one code: no part form
    CHECK_EQ(lk::encode_part(qs::Type::PdSpec, pattern(900), false, false, 2, out), 0u);   // there is no third part
    CHECK_EQ(lk::encode_part(qs::Type::PdSpec, pattern(1201), false, false, 0, out), 0u);
    CHECK_EQ(lk::encode_part(qs::Type::Log, pattern(900), false, false, 0, out), 0u);
    char small[lk::kMaxPartText];
    CHECK_EQ(lk::encode_part(qs::Type::PdSpec, pattern(900), false, false, 0, small), 0u);
}

// Each part: "<base><version><kind><i>2.", then the record's CRC-32 and the part's slice; the slices join to the record. Both parts
// are QR symbols of version 20 or less that the independent reader returns unchanged, up to the worst 1200 B record.
static void test_two_part_encode() {
    for (const std::size_t len : {std::size_t(lk::kMaxRecord + 1), std::size_t(901), std::size_t(lk::kMaxPartsRecord)}) {
        for (const bool packed : {false, true}) {
            const Bytes rec = pattern(len, unsigned(len));
            const std::uint32_t crc = qs::crc32(rec);
            Bytes joined;
            for (unsigned i = 0; i < 2; i++) {
                const std::string t = part_of(qs::Type::PdSpec, rec, packed, i);
                CHECK(t.size() <= lk::kMaxPartText);
                CHECK(t.compare(0, lk::kBase.size(), lk::kBase) == 0);
                const std::string head = t.substr(lk::kBase.size(), 5);
                CHECK(head == std::string("1") + (packed ? 'S' : 's') + char('1' + i) + "2.");
                Bytes body;
                CHECK(b64_decode(t.substr(lk::kPartHead), body));
                CHECK(body.size() > 4);
                if (body.size() <= 4) continue;
                CHECK_EQ(std::uint32_t(body[0] | body[1] << 8 | body[2] << 16 | std::uint32_t(body[3]) << 24), crc);
                CHECK_EQ(body.size() - 4, i == 0 ? (len + 1) / 2 : len / 2);
                joined.insert(joined.end(), body.begin() + 4, body.end());
                static std::vector<std::uint8_t> code(qr::buf_len_for(lk::kMaxVersion)), temp(qr::buf_len_for(lk::kMaxVersion));
                const int n = qr::encode_version(t, code.data(), temp.data(), qr::buf_len_for(lk::kMaxVersion), lk::kMaxVersion);
                CHECK(n >= 21 && n <= lk::kPartMaxVersion * 4 + 17);
                const qrdec::Result q = qrdec::decode(n, [&](int x, int y) { return qr::dark_code(code.data(), x, y); });
                CHECK(q.ok && q.text == t);
            }
            CHECK(joined == rec);
        }
    }
    // a v2 record (none needs two parts today, the rule holds anyway): version '2', the plain letter
    char out[lk::kMaxPartText + 1];
    CHECK(lk::encode_part(qs::Type::Card, pattern(900), true, true, 1, out) != 0);
    CHECK(std::string(out).substr(lk::kBase.size(), 5) == "2c22.");
}

static sp::Cell wide_cell(psc::Verdict v, std::int16_t value, std::int16_t lo, std::int16_t hi, std::uint16_t n, std::uint8_t a, std::uint8_t b) {
    sp::Cell c = sp::make_cell(v, psc::Skip::None, v == psc::Verdict::Fail ? 1 : 0, value);
    c.lo = lo; c.hi = hi; c.n = n; c.a = a; c.b = b;
    return c;
}
// A caps check's cell as a run makes it: its words (a finding bit), the PDO it names, the revision heard (rev 3.2). The readers
// put these into words, so values no run makes would only test their guesses.
static sp::Cell caps_cell(std::size_t id) { return wide_cell(psc::Verdict::Fail, std::int16_t(1 << (id % 3)), 0, 0, 1, std::uint8_t(2 + id % 5), 0x32); }
struct SpecCells {
    std::array<sp::Cell, psc::kChecks> c{};
    std::array<std::uint16_t, psc::kChecks> fails{};
};
static sp::Cell spec_cell_at(const void* ctx, std::size_t id) { return static_cast<const SpecCells*>(ctx)->c[id]; }
static std::uint16_t spec_fails_at(const void* ctx, std::size_t id) { return static_cast<const SpecCells*>(ctx)->fails[id]; }
static Bytes spec_write(const SpecCells& cs, const psc::Matrix& mx) {
    Bytes out(2048);
    sp::rec::Head h;
    h.end = sp::End::Done; h.families = psc::kFamAll; h.rev = 0x32; h.cable_id = 3; h.cable_ma50 = 100; h.cable_mv1000 = 20;
    out.resize(sp::rec::write(h, spec_cell_at, spec_fails_at, &cs, &mx, {}, out));
    return out;
}

// The all-wide worst record this writer makes (every check failing with every field at its widest, the widest matrix): two parts.
// Bounded by size, not by the check count: a longer check table leaves out its highest ids until the record fits two parts.
static Bytes spec_all_wide() {
    psc::Matrix kinds;
    for (std::size_t col = 0; col < psc::kCols; ++col) {   // each column the kind most rows take
        std::size_t best = 0, most = 0;
        for (std::uint8_t k = 1; k <= 3; ++k) {
            std::size_t rows = 0;
            for (const psc::CheckDef& def : psc::kDefs) rows += (def.cols & psc::col_bit(k, col)) != 0;
            if (rows > most) { most = rows; best = k; }
        }
        kinds.kinds |= std::uint32_t(best) << (2 * col);
    }
    for (std::size_t ids = psc::kChecks; ids > 0; --ids) {
        SpecCells cs;
        psc::Matrix mx = kinds;
        for (std::size_t id = 0; id < ids; ++id) {
            cs.c[id] = wide_cell(psc::Verdict::Fail, std::int16_t(-32766 + int(id) * 97), -32766, 32766, std::uint16_t(65535 - id * 31), 255, 255);
            if (psc::kDefs[id].fam == 'C') cs.c[id] = caps_cell(id);
            cs.fails[id] = std::uint16_t(65535 - id * 7);
            for (std::size_t col = 0; col < psc::kCols; ++col)
                if (mx.has(psc::Check(id), col)) mx.add(psc::Check(id), std::uint8_t(col + 1), (id + col) % 3 == 0);
        }
        const Bytes w = spec_write(cs, mx);
        if (w.size() <= lk::kMaxPartsRecord) return w;
    }
    return {};
}

// Ids a newer writer may use: far past this table and the checks being added next to it, so the readers skip them for a while.
inline constexpr std::size_t kFutureId = 200;
static_assert(psc::kChecks < kFutureId, "the future ids are known now: pick higher ones (and rewrite the parts goldens)");

// A dense run of this firmware's checks (two-byte values, limits and counts, a full 11-PDO list) plus `extra` checks with ids from
// kFutureId (a newer writer's, as the ~20 checks being added): each a failing cell with two-byte fields, no matrix row. Bounded by
// size like spec_all_wide().
static Bytes spec_future(unsigned extra) {
    for (std::size_t known = psc::kChecks; known > 0; --known) {
        SpecCells cs;
        psc::Matrix mx;
        for (std::size_t c = 0; c < 7; ++c) mx.kinds |= std::uint32_t(c < 6 ? psc::kColKindFix : psc::kColKindPps) << (2 * c);
        mx.kinds |= std::uint32_t(psc::kColKindFix) << 14 | std::uint32_t(psc::kColKindFix) << 16 | std::uint32_t(psc::kColKindAvs) << 18 |
                    std::uint32_t(psc::kColKindAvs) << 20;
        for (std::size_t id = 0; id < known; ++id) {
            const psc::Check c = psc::Check(id);
            const sp::rec::CommonLimit* l = sp::rec::common_limit(c, 1);
            cs.c[id] = wide_cell(id % 5 ? psc::Verdict::Pass : psc::Verdict::Fail, std::int16_t(700 + id * 53), l ? l->lo : std::int16_t(-900 - id),
                                 l ? l->hi : std::int16_t(900 + id * 3), std::uint16_t(150 + id * 41), std::uint8_t(id * 5), std::uint8_t(90 + id));
            if (psc::kDefs[id].fam == 'C') cs.c[id] = caps_cell(id);
            cs.fails[id] = id % 5 ? 0 : std::uint16_t(130 + id);
            for (std::size_t col = 0; col < psc::kCols; ++col)
                if (mx.has(c, col)) mx.add(c, std::uint8_t(col + 1), (id * 3 + col) % 7 == 0);
        }
        const Bytes w = spec_write(cs, mx);
        sp::rec::Index x;
        if (!sp::rec::parse(w.data(), w.size(), x) || !x.matrix_at) return {};
        const std::size_t last = kFutureId + extra - 1, nid = last / 8 + 1;
        Bytes u(w.begin(), w.begin() + std::ptrdiff_t(sp::rec::kHead));
        u.push_back(std::uint8_t(nid));
        Bytes ids(nid, 0);
        std::copy(w.begin() + std::ptrdiff_t(sp::rec::kHead + 1), w.begin() + std::ptrdiff_t(sp::rec::kHead + 1 + sp::rec::kIdBytes), ids.begin());
        for (std::size_t id = kFutureId; id <= last; ++id) ids[id / 8] |= std::uint8_t(1u << (id % 8));
        u.insert(u.end(), ids.begin(), ids.end());
        u.insert(u.end(), w.begin() + std::ptrdiff_t(sp::rec::kHead + 1 + sp::rec::kIdBytes), w.begin() + std::ptrdiff_t(x.matrix_at));
        const auto leb = [&](unsigned v) { do { u.push_back(std::uint8_t((v & 0x7F) | (v > 0x7F ? 0x80 : 0))); v >>= 7; } while (v); };
        const auto zz = [](int v) { return unsigned(v < 0 ? -2 * v - 1 : 2 * v); };
        for (std::size_t id = kFutureId; id <= last; ++id) {   // code fail, fails, fields value|lo|hi|n, then the four
            u.push_back(2);
            leb(unsigned(200 + id));
            u.push_back(0x0F);
            leb(zz(int(1100 + id * 17))); leb(zz(-int(1000 + id))); leb(zz(int(1000 + id * 2))); leb(unsigned(1500 + id * 11));
        }
        u.insert(u.end(), w.begin() + std::ptrdiff_t(x.matrix_at), w.end());
        if (u.size() <= lk::kMaxPartsRecord) return u;
    }
    return {};
}

struct PartGolden { std::string name; Bytes rec; bool packed; };
// What the Share view carries for each: LZ4-packed when that saves a quarter (ShareRecord::begin), and still two parts either way.
static std::vector<PartGolden> part_goldens() {
    std::vector<PartGolden> g;
    for (auto [name, raw] : {std::pair<const char*, Bytes>{"pdspec_wide", spec_all_wide()}, {"pdspec_future", spec_future(20)}}) {
        Bytes z(lz::bound(raw.size()));
        const std::size_t n = qs::pack(raw, z);
        if (n != 0) { z.resize(n); g.push_back({name, z, true}); }
        else g.push_back({name, raw, false});
    }
    return g;
}

static Bytes unhex(const std::string& h) {
    Bytes b;
    for (std::size_t i = 0; i + 1 < h.size(); i += 2) b.push_back(std::uint8_t(std::stoul(h.substr(i, 2), nullptr, 16)));
    return b;
}

// The goldens are frozen bytes (the Python and JS readers pin what they decode from them), so a longer check table does not move
// them: each stored record still encodes to its stored part links. The builders only have to stay two parts.
// K2_QRLINK_PARTS_WRITE=1 rewrites the file from the builders (then K2_QRLINK_WRITE=1 tests/test_qrlink.py for the decoded pins).
static void test_two_part_goldens() {
    const Bytes wide = spec_all_wide(), fut = spec_future(20);
    std::printf("  two-part: all-wide %zu B, dense + 20 ids %zu B\n", wide.size(), fut.size());
    sp::rec::Index x;
    CHECK(sp::rec::parse(fut.data(), fut.size(), x));   // a newer writer's record this reader still takes
    CHECK(x.has(kFutureId + 19) && x.matrix_at != 0);
    CHECK(wide.size() > lk::kMaxRecord && wide.size() <= lk::kMaxPartsRecord);
    CHECK(fut.size() > lk::kMaxRecord && fut.size() <= lk::kMaxPartsRecord);
    const char* path = "tests/fixtures/qrlink_parts.tsv";
    if (std::getenv("K2_QRLINK_PARTS_WRITE")) {
        std::ofstream o(path);
        o << "# name\tpacked\trecord hex (as the link carries it)\tpart 1 link\tpart 2 link\n";
        for (const PartGolden& g : part_goldens()) {
            std::printf("  %s: %zu B as carried%s\n", g.name.c_str(), g.rec.size(), g.packed ? " (LZ4)" : "");
            o << g.name << "\t" << (g.packed ? 1 : 0) << "\t" << hex(g.rec) << "\t" << part_of(qs::Type::PdSpec, g.rec, g.packed, 0) << "\t"
              << part_of(qs::Type::PdSpec, g.rec, g.packed, 1) << "\n";
        }
        std::printf("wrote %s\n", path);
    }
    const auto rows = read_golden(path);
    CHECK_EQ(rows.size(), 2u);
    for (const auto& r : rows) {
        CHECK_EQ(r.size(), 5u);
        if (r.size() != 5) continue;
        const Bytes rec = unhex(r[2]);
        const bool packed = r[1] == "1";
        CHECK_EQ(lk::link_parts(qs::Type::PdSpec, rec.size()), 2u);
        CHECK(r[3] == part_of(qs::Type::PdSpec, rec, packed, 0));
        CHECK(r[4] == part_of(qs::Type::PdSpec, rec, packed, 1));
        Bytes raw = rec;
        if (packed) {
            raw.assign(2048, 0);
            const std::size_t n = lz::decompress(rec, raw);
            CHECK(n != lz::kError);
            raw.resize(n == lz::kError ? 0 : n);
            Bytes z(lz::bound(raw.size()));
            CHECK_EQ(qs::pack(raw, z), rec.size());   // what the Share view makes of the raw record
        }
        CHECK(raw.size() > lk::kMaxRecord && raw.size() <= lk::kMaxPartsRecord);
    }
}

int main() {
    test_base64url();
    test_text_and_refusals();
    test_kind_letters();
    test_fits_rule();
    test_worst_case_fits_version_21();
    test_worst_card_fits_one_code();
    test_encode_picks_v2();
    test_big_cable_has_a_v2_link();
    test_cards_are_what_the_ui_tests_say();
    test_golden();
    test_v5_links_still_decode();
    test_v16_links_still_decode();
    test_two_part_rule();
    test_two_part_encode();
    test_two_part_goldens();
    return test_report("qrshare_link");
}
