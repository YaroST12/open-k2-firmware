// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// USB link classifier, see k2/pd/usb_link.hpp for what is and is not observable.
// Speed ranks used internally: 0 USB 2.0 480M, 1 USB 3.2 Gen1 5G, 2 Gen2 10G, 3 USB4 Gen2 20G, 4 USB4 Gen3 40G,
// 5 USB4 Gen4 80G. PD speed code (UFP VDO 2:0, cable VDO 2:0, Enter_USB cable speed): 0 USB2, 1 Gen1,
// 2 Gen2 (USB4 Gen2 when USB4 is in play), 3 USB4 Gen3, 4 USB4 Gen4.
#include "k2/pd/usb_link.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include "k2/core/strpack.hpp"

namespace k2::usblink {

namespace {

constexpr std::uint8_t kMsgEnterUsb = 0x08, kMsgVdm = 0x0F;
constexpr std::uint8_t kCtlAccept = 3, kCtlReject = 4, kCtlDataReset = 14, kCtlNotSupported = 16;
constexpr std::uint16_t kSvidPd = 0xFF00, kSvidTbt = 0x8087, kSvidDp = 0xFF01;
constexpr unsigned kCmdIdentity = 1, kCmdSvids = 2, kCmdModes = 3, kCmdEnter = 4, kCmdExit = 5, kCmdDpConfigure = 17;

std::uint32_t le32(const std::uint8_t* p) { std::uint32_t v; __builtin_memcpy(&v, p, 4); return v; }

int code_rank(unsigned code, bool usb4) {
    switch (code) {
        case 0: return 0;
        case 1: return 1;
        case 2: return usb4 ? 3 : 2;
        case 3: return 4;
        default: return 5;
    }
}

struct Speed { Family family; std::uint32_t mbps; };
Speed rank_speed(int r) {
    switch (r) {
        case 0: return {Family::Usb2, 480};
        case 1: return {Family::Usb32, 5000};
        case 2: return {Family::Usb32, 10000};
        case 3: return {Family::Usb4, 20000};
        case 4: return {Family::Usb4, 40000};
        default: return {Family::Usb4v2, 80000};
    }
}

class Out {
public:
    explicit Out(std::span<char> b) : b_(b) {}
    void put(const char* s) {
        strpack::for_chars(s, [this](char c) { if (n_ + 1 < b_.size()) b_[n_++] = c; });   // packed or plain
    }
    std::size_t finish() {
        if (!b_.empty()) b_[n_] = 0;
        return n_;
    }
private:
    std::span<char> b_;
    std::size_t n_ = 0;
};

}  // namespace

const char* family_name(Family f) {
    switch (f) {
        case Family::LowSpeed: return K2_P("USB LS");
        case Family::FullSpeed: return K2_P("USB FS");
        case Family::Usb2: return K2_P("USB 2.0");
        case Family::Usb32: return K2_P("USB 3.2");
        case Family::Usb4: return "USB4";
        case Family::Usb4v2: return K2_P("USB4v2");
        default: return K2_P("n/a");
    }
}
const char* tbt_name(Tbt t) {
    switch (t) {
        case Tbt::Tbt3: return K2_P("TB3/4");   // legacy TBT mode: a TB4 port in TB3 compat looks the same
        case Tbt::Tbt4: return "TBT4";
        case Tbt::Tbt5: return "TBT5";
        default: return "";
    }
}
const char* source_name(Source s) {
    switch (s) {
        case Source::DpDm: return K2_P("D+/D-");
        case Source::Identity: return K2_P("Identity");
        case Source::Cable: return K2_P("Cable");
        case Source::EnterUsb: return K2_P("Enter_USB");
        case Source::EnterTbt: return K2_P("Enter_Mode TBT");
        case Source::DpAlt: return K2_P("DP alt");
        case Source::DataReset: return K2_P("Data_Reset");
        default: return "none";
    }
}
const char* confidence_name(Confidence c) {
    switch (c) {
        case Confidence::Hint: return "hint";
        case Confidence::Advertised: return "adv";
        case Confidence::Negotiated: return "neg";
        default: return "none";
    }
}

std::size_t format(const Link& l, std::span<char> out) {
    Out o(out);
    if (l.family == Family::Unknown && l.tbt == Tbt::None) {
        o.put(l.dp ? K2_P("DP alt") : "--");
        if (l.dp) {
            o.put(" (");
            o.put(confidence_name(l.conf));
            o.put(")");
        }
        return o.finish();
    }
    switch (l.family) {
        case Family::LowSpeed: o.put(K2_P("USB 1.x LS")); break;
        case Family::FullSpeed: o.put(K2_P("USB 1.1/2.0 FS")); break;
        case Family::Usb2: o.put(K2_P("USB 2.0 480M")); break;
        case Family::Usb32: o.put(l.mbps >= 10000 ? K2_P("USB 3.2 Gen2 10G") : K2_P("USB 3.2 Gen1 5G")); break;
        case Family::Usb4: o.put(l.mbps >= 40000 ? K2_P("USB4 40G") : K2_P("USB4 20G")); break;
        case Family::Usb4v2: o.put(K2_P("USB4v2 80G")); break;
        default: break;
    }
    if (l.tbt != Tbt::None) {
        if (l.family != Family::Unknown) o.put(" ");
        o.put(tbt_name(l.tbt));
        if (l.family == Family::Unknown && l.mbps) o.put(l.mbps >= 40000 ? " 40G" : l.mbps >= 20000 ? " 20G" : " 10G");
    }
    if (l.dp) o.put(" +DP");
    o.put(" (");
    o.put(confidence_name(l.conf));
    o.put(")");
    return o.finish();
}

namespace {
void put_speed(Out& o, const Link& l) {
    switch (l.family) {
        case Family::LowSpeed: o.put(K2_P("1.x LS")); break;
        case Family::FullSpeed: o.put("FS"); break;
        case Family::Usb2: o.put(K2_P("2.0 480M")); break;
        case Family::Usb32: o.put(l.mbps >= 10000 ? K2_P("3.2 Gen2 10G") : K2_P("3.2 Gen1 5G")); break;
        case Family::Usb4: o.put(l.mbps >= 40000 ? K2_P("USB4 40G") : K2_P("USB4 20G")); break;
        case Family::Usb4v2: o.put(K2_P("USB4v2 80G")); break;
        default: break;
    }
}
}  // namespace

std::size_t format_speed(const Link& l, std::span<char> out) {
    Out o(out);
    const bool hint_only = l.conf <= Confidence::Hint;
    if (l.family == Family::Unknown || (hint_only && l.tbt == Tbt::None)) {
        // A TBT link entered without a USB speed still has a rate; otherwise no guess.
        o.put(l.tbt != Tbt::None && l.mbps ? (l.mbps >= 40000 ? "40G" : l.mbps >= 20000 ? "20G" : "10G") : K2_P("n/a"));
        return o.finish();
    }
    put_speed(o, l);
    return o.finish();
}

AltState format_alt(const Link& l, std::span<char> out, bool tag) {
    Out o(out);
    bool first = true;
    const auto sep = [&] { if (!first) o.put(", "); first = false; };
    if (l.dp || l.tbt != Tbt::None) {
        if (l.dp) { sep(); o.put(l.dp_4lane ? K2_P("DP 4-lane") : l.dp_2lane ? K2_P("DP 2-lane") : "DP"); }
        if (l.tbt != Tbt::None) { sep(); o.put(tbt_name(l.tbt)); }
        o.finish();
        return AltState::Entered;
    }
    if (l.dp_adv) { sep(); o.put("DP"); }
    if (l.tbt_adv) { sep(); o.put(l.tbt_seen == AltSeen::Read ? "TB3" : "TB"); }
    if (first) { o.put("-"); o.finish(); return AltState::None; }
    if (tag) o.put(K2_P(" (adv)"));
    o.finish();
    return AltState::Advertised;
}

// A question that did not get the mode: the same words for both modes.
static const char* unread_text(AltSeen s) {
    return s == AltSeen::Nak ? K2_P("NAK") : s == AltSeen::Busy ? "busy" : s == AltSeen::Silent ? K2_P("no reply") : nullptr;
}

std::size_t format_tbt(const Link& l, std::span<char> out) {
    Out o(out);
    switch (l.tbt_seen) {
        case AltSeen::None: break;
        case AltSeen::Listed: o.put(K2_P("Thunderbolt listed")); break;
        case AltSeen::Read: o.put(K2_P("Thunderbolt 3")); break;
        case AltSeen::Entered:   // TB4 / TB5 are certification names: "class" is what Enter_USB plus 0x8087 lets us say
            o.put(l.tbt == Tbt::Tbt4 ? K2_P("TB4 class") : l.tbt == Tbt::Tbt5 ? K2_P("TB5 class") : K2_P("TB3 entered"));
            break;
        default: o.put(K2_P("TB listed, ")); o.put(unread_text(l.tbt_seen)); break;
    }
    return o.finish();
}

std::size_t format_dp(const Link& l, std::span<char> out) {
    Out o(out);
    switch (l.dp_seen) {
        case AltSeen::None: break;
        case AltSeen::Listed: o.put(K2_P("listed")); break;
        case AltSeen::Entered: o.put(l.dp_4lane ? K2_P("4 lanes") : l.dp_2lane ? K2_P("2 lanes") : K2_P("entered")); break;
        case AltSeen::Read: {   // DP capability VDO: 1:0 UFP_D / DFP_D, 6 receptacle, pins 15:8 and 23:16 (a plug swaps them)
            const unsigned cap = l.dp_mode & 3;
            if (cap == 0) { o.put(K2_P("no DP role")); break; }
            if (cap == 3) { o.put(K2_P("source and sink")); break; }
            const bool source = cap == 2, receptacle = l.dp_mode & (1u << 6);
            const unsigned pins = (l.dp_mode >> (source == receptacle ? 8 : 16)) & 0x3F;
            o.put(source ? K2_P("source") : "sink");
            if (!pins) { o.put(K2_P(", no pins")); break; }
            o.put(K2_P(", pins "));
            for (unsigned i = 0; i < 6; i++)
                if (pins & (1u << i)) {
                    const char letter[2] = {char('A' + i), 0};
                    o.put(letter);
                }
            break;
        }
        default: o.put(K2_P("listed, ")); o.put(unread_text(l.dp_seen)); break;
    }
    return o.finish();
}

std::size_t format_ui(const Link& l, std::span<char> out) {
    Out o(out);
    // Nothing PD-backed (no identity/mode data, only D+/D- hints): no guess.
    const bool hint_only = l.conf <= Confidence::Hint;
    if (l.tbt == Tbt::None && (l.family == Family::Unknown || hint_only)) {
        o.put(l.dp ? K2_P("DP alt") : K2_P("n/a"));
        return o.finish();
    }
    put_speed(o, l);
    if (l.tbt != Tbt::None) {
        if (l.family != Family::Unknown) o.put(" ");
        o.put(l.tbt == Tbt::Tbt3 ? K2_P("TB3/4") : l.tbt == Tbt::Tbt4 ? "TB4" : "TB5");
        if (l.family == Family::Unknown && l.mbps) o.put(l.mbps >= 40000 ? " 40G" : l.mbps >= 20000 ? " 20G" : " 10G");
    }
    if (l.dp) o.put(" +DP");
    return o.finish();
}

void Classifier::on_lines(std::int32_t dp_mv, std::int32_t dm_mv) {
    dp_mv_ = dp_mv;
    dm_mv_ = dm_mv;
}

void Classifier::on_identity(Sop sop, std::span<const std::uint32_t> v, std::size_t n) {
    if (n < 2) return;
    const std::uint32_t id = v[1];
    const unsigned ufp_type = (id >> 27) & 7, dfp_type = (id >> 23) & 7;
    if (sop == Sop::Sop) {
        id_ = true;
        id_usb_host_ = id >> 31;
        id_usb_dev_ = (id >> 30) & 1;
        const bool ufp = ufp_type == 1 || ufp_type == 2;  // PDUSB hub / peripheral
        if (ufp && n > 4 && (v[4] & 7) <= 4) ufp_vdo_ = v[4];
        if (ufp_type == 5 && n > 4) {  // Alternate Mode Adapter VDO, b2:0 USB SS signalling
            static constexpr std::uint8_t kAma[8] = {1, 2, 3, 1, 0, 0, 0, 0};  // rank + 1, 0 none; 3 = billboard only
            ama_rank1_ = kAma[v[4] & 7];
        }
        std::size_t di = 4;   // after a UFP VDO: PD 3.x puts a zero pad word before the DFP VDO
        if (ufp) di = n > 6 && v[5] == 0 ? 6 : 5;
        if ((dfp_type == 1 || dfp_type == 2) && n > di) dfp_vdo_ = v[di];  // PDUSB hub / host
    } else if ((ufp_type == 3 || ufp_type == 4) && n > 4 && (v[4] & 7) <= 4) {  // passive / active cable
        cable_ = true;
        cable_active_ = ufp_type == 4;
        cable_intel_ = (id & 0xFFFF) == kSvidTbt;
        cable_speed_ = std::uint8_t(v[4] & 7);
        if (cable_active_ && n > 5) {
            cable_no_usb4_ = (v[5] >> 8) & 1;
            cable_no_usb3_ = (v[5] >> 4) & 1;
        }
    }
}

void Classifier::on_vdm(Sop sop, std::span<const std::uint8_t> payload) {
    if (payload.size() < 4) return;
    std::array<std::uint32_t, 7> v{};
    const std::size_t n = std::min(payload.size() / 4, v.size());
    for (std::size_t i = 0; i < n; i++) v[i] = le32(&payload[4 * i]);
    const std::uint32_t h = v[0];
    if (!((h >> 15) & 1)) return;  // unstructured
    const std::uint16_t svid = std::uint16_t(h >> 16);
    const unsigned type = (h >> 6) & 3, cmd = h & 0x1F;  // type 0 REQ, 1 ACK, 2 NAK, 3 BUSY
    if (svid == kSvidPd && type == 1) {
        if (cmd == kCmdIdentity) on_identity(sop, v, n);
        else if (cmd == kCmdSvids && sop == Sop::Sop) {
            for (std::size_t i = 1; i < n; i++)
                for (const std::uint16_t s : {std::uint16_t(v[i] >> 16), std::uint16_t(v[i] & 0xFFFF)}) {
                    if (s == kSvidTbt) tbt_svid_ = true;
                    if (s == kSvidDp) dp_svid_ = true;
                }
        }
        return;
    }
    if (svid != kSvidTbt && svid != kSvidDp) return;
    if (sop != Sop::Sop) {  // alt modes are entered with the partner; of the plug only its Thunderbolt cable mode counts
        if (svid == kSvidTbt && cmd == kCmdModes && type == 1 && n >= 2) cable_tbt_ = v[1];
        return;
    }
    const bool tb = svid == kSvidTbt;
    if (cmd == kCmdModes) {
        AltSeen& q = tb ? tbt_q_ : dp_q_;
        if (type == 1 && n >= 2) {
            q = AltSeen::Read;
            (tb ? tbt_mode_vdo_ : dp_mode_vdo_) = v[1];
        } else if (type >= 2 && q != AltSeen::Read) {
            q = type == 2 ? AltSeen::Nak : AltSeen::Busy;
        }
        return;
    }
    bool& pend = tb ? tbt_pend_ : dp_pend_;
    bool& active = tb ? tbt_active_ : dp_active_;
    if (cmd == kCmdEnter) {
        if (type == 0) {
            pend = true;
            if (svid == kSvidTbt) tbt_enter_vdo_ = n > 1 ? v[1] : 0;
        } else if (pend && type == 1) {
            active = true;
            pend = false;
        } else if (pend) pend = false;
    } else if (cmd == kCmdExit && type == 1) {
        active = false;
        if (svid == kSvidDp) dp_pin_ = 0;
    } else if (cmd == kCmdDpConfigure && svid == kSvidDp) {
        if (type == 0 && n > 1) dp_cfg_pin_ = std::uint8_t((v[1] >> 8) & 0x3F);
        else if (type == 1) dp_pin_ = dp_cfg_pin_;
    }
}

void Classifier::on_message(Sop sop, std::uint16_t header, std::span<const std::uint8_t> payload) {
    if ((header >> 15) & 1) return;  // extended messages carry nothing we use
    const unsigned type = header & 0x1F, ndo = (header >> 12) & 7;
    if (ndo == 0) {
        if (sop != Sop::Sop) return;
        if (type == kCtlAccept && eu_pend_) {
            eu_pend_ = false;
            eu_ok_ = true;
            reset_ = false;
        } else if ((type == kCtlReject || type == kCtlNotSupported) && eu_pend_) {
            eu_pend_ = false;
        } else if (type == kCtlDataReset) {  // USB goes back to USB 2.0 until Enter_USB runs again
            eu_pend_ = eu_ok_ = false;
            tbt_active_ = tbt_pend_ = dp_active_ = dp_pend_ = false;
            dp_pin_ = 0;
            reset_ = true;
        }
        return;
    }
    if (type == kMsgEnterUsb && sop == Sop::Sop && payload.size() >= 4) {
        eu_vdo_ = le32(payload.data());
        eu_pend_ = true;
        eu_ok_ = false;
    } else if (type == kMsgVdm) {
        on_vdm(sop, payload);
    }
}

void Classifier::on_source_reset() {
    const Classifier old = *this;
    on_reset();
    cable_ = old.cable_;
    cable_active_ = old.cable_active_;
    cable_intel_ = old.cable_intel_;
    cable_speed_ = old.cable_speed_;
    cable_no_usb3_ = old.cable_no_usb3_;
    cable_no_usb4_ = old.cable_no_usb4_;
    cable_tbt_ = old.cable_tbt_;
}

void Classifier::on_cable_reset() {
    cable_ = cable_active_ = cable_intel_ = cable_no_usb3_ = cable_no_usb4_ = false;
    cable_speed_ = 0;
    cable_tbt_ = 0;
}

void Classifier::on_modes_silent(std::uint8_t mask) {
    if ((mask & 1) && tbt_q_ == AltSeen::None) tbt_q_ = AltSeen::Silent;
    if ((mask & 2) && dp_q_ == AltSeen::None) dp_q_ = AltSeen::Silent;
}

int Classifier::partner_rank() const {
    int r = -1;
    if (ufp_vdo_) r = code_rank(ufp_vdo_ & 7, (ufp_vdo_ >> 24) & 8);
    else if (ama_rank1_) r = ama_rank1_ - 1;
    if (dfp_vdo_) {
        const unsigned cap = dfp_vdo_ >> 24;
        const int d = (cap & 4) ? 4 : (cap & 2) ? 1 : 0;
        r = r < 0 ? d : std::min(r, d);
    }
    return r;
}

int Classifier::cable_rank(int partner) const {
    if (!cable_) return -1;
    int r = code_rank(cable_speed_, partner >= 3 || partner < 0);
    if (cable_no_usb4_ && r >= 3) r = 2;
    return r;
}

Link Classifier::link() const {
    Link l = link_core();
    // A mode answer proves the SVID, even when the list itself was missed.
    l.dp_adv = dp_svid_ || dp_q_ == AltSeen::Read;
    l.tbt_adv = tbt_svid_ || tbt_q_ == AltSeen::Read || (ufp_vdo_ & (1u << 3));
    l.dp_2lane = dp_active_ && dp_pin_ != 0 && (dp_pin_ & 0x14) == 0;
    // Entered wins; a question's outcome only speaks for a mode that is there to be asked.
    const auto seen = [](bool entered, bool listed, AltSeen q) {
        return entered ? AltSeen::Entered : !listed ? AltSeen::None : q != AltSeen::None ? q : AltSeen::Listed;
    };
    l.dp_seen = seen(l.dp, l.dp_adv, dp_q_);
    l.tbt_seen = seen(l.tbt != Tbt::None, l.tbt_adv, tbt_q_);
    l.cable = std::uint8_t(cable_ ? 1 | (cable_active_ ? 2 : 0) | cable_speed_ << 2 : 0);
    l.dp_mode = dp_mode_vdo_;
    l.tbt_mode = tbt_mode_vdo_;
    l.cable_tbt = cable_tbt_;
    l.ufp_vdo = ufp_vdo_;
    l.dfp_vdo = dfp_vdo_;
    return l;
}

Link Classifier::link_core() const {
    Link l;
    l.billboard = (ufp_vdo_ >> 24) & 2;
    const auto set_rank = [&](int r) {
        const Speed s = rank_speed(r);
        l.family = s.family;
        l.mbps = s.mbps;
    };
    const auto tbt_level = [&](int r) { return r >= 5 ? Tbt::Tbt5 : r >= 3 ? Tbt::Tbt4 : Tbt::Tbt3; };

    // 1. Negotiated state: what the host and dock actually entered.
    int neg = -1;
    if (eu_ok_) {
        const unsigned mode = (eu_vdo_ >> 28) & 7, cs = (eu_vdo_ >> 21) & 7;
        neg = mode == 2 ? std::max(3, code_rank(cs, true)) : mode == 1 ? (cs >= 2 ? 2 : cs == 1 ? 1 : 0) : 0;
    }
    const bool dp4 = dp_active_ && (dp_pin_ & 0x14);  // pin assignments C (b2) and E (b4) use all four lanes
    if (dp4) {
        set_rank(0);
        l.dp = true;
        l.dp_4lane = true;
        l.conf = Confidence::Negotiated;
        l.source = Source::DpAlt;
        return l;
    }
    if (eu_ok_ || tbt_active_) {
        l.conf = Confidence::Negotiated;
        l.dp = dp_active_;
        if (eu_ok_) {
            set_rank(neg);
            l.source = Source::EnterUsb;
        }
        if (tbt_active_) {
            l.tbt = eu_ok_ ? tbt_level(neg) : Tbt::Tbt3;
            if (!eu_ok_) {
                // Enter_Mode VDO 18:16 cable speed (per lane): 1 USB3 Gen1, 2 USB3 passive (10 Gbps),
                // 3 "10 and 20 Gbps". TBT3 bonds two lanes: 20 Gbps per lane = 40G, 10 per lane = 20G.
                const std::uint32_t spd = (tbt_enter_vdo_ >> 16) & 7;
                l.mbps = spd >= 3 ? 40000 : spd == 2 ? 20000 : 10000;
                l.source = Source::EnterTbt;
            }
        }
        return l;
    }
    if (reset_) {
        set_rank(0);
        l.conf = Confidence::Hint;
        l.source = Source::DataReset;
        return l;
    }

    // 2. Advertised capability, clamped by the cable.
    const int p = partner_rank(), c = cable_rank(p);
    // A cable only limits: alone it says nothing about the ends (a 240 W USB4 cable on a 10G dock).
    const int r = p < 0 ? -1 : c < 0 ? p : std::min(p, c);
    if (r >= 0) {
        set_rank(r);
        l.cable_limited = p >= 0 && c >= 0 && c < p;
        l.source = l.cable_limited || p < 0 ? Source::Cable : Source::Identity;
        l.conf = p < 0 ? Confidence::Hint : Confidence::Advertised;
    }
    if (dp_active_) {  // DP entered: the alt mode is negotiated, TBT stays unclaimed (advertised only)
        l.dp = true;
        l.conf = Confidence::Negotiated;
        l.source = Source::DpAlt;
        return l;
    }
    // Thunderbolt is claimed only from a TBT Enter_Mode ACK or Enter_USB (section 1): advertised
    // SVID / alt-mode flags are capability, never the link, so no TBT tag here.
    if (l.conf != Confidence::None) return l;

    // 3. D+/D- pull-up: the only thing left when no PD data was seen.
    const bool dp_hi = dp_mv_ >= 2000, dm_hi = dm_mv_ >= 2000;
    if (dp_hi != dm_hi) {  // both high is a charger shorting the lines, not a device
        l.family = dp_hi ? Family::FullSpeed : Family::LowSpeed;
        l.mbps = dp_hi ? 12 : 2;
        l.conf = Confidence::Hint;
        l.source = Source::DpDm;
    }
    return l;
}

}  // namespace k2::usblink
