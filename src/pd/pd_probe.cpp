// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/pd/pd_probe.hpp"
#include "k2/chargertest/le_bytes.hpp"

#include <algorithm>

namespace k2::pd {

namespace {
constexpr std::uint16_t kPdSvid = 0xFF00;
constexpr std::uint8_t kVdmDiscoverIdentity = 1;
}  // namespace

bool SourceAsks::next() {
    if (!x) return false;
    const SourceReadout& r = x->asked;
    for (q = 0; q < n; q++) {
        if (r.ask[q] != Asked::No || r.len[q]) continue;
        if ((q == kAskBatteryCap || q == kAskBatteryStatus) && first_battery(x->ext.caps_ext.batteries) < 0) continue;   // also: never read
        if (q == kAskCountryInfo && (r.len[kAskCountryCodes] < 4 || !r.answer(kAskCountryCodes)[0])) continue;
        return true;
    }
    return false;
}

TxMsg SourceAsks::msg(std::uint8_t rev) const {
    const std::uint8_t t = kAskSlots[q].ask;
    std::uint32_t w = 0;
    if (t & kAskExt) {   // Get_Battery_Cap / Get_Battery_Status: chunked, one byte, the battery reference
        w = 0x8001u | std::uint32_t(first_battery(x->ext.caps_ext.batteries)) << 16;
    } else if (q == kAskCountryInfo) {   // CCDO: the first letter in bits 31..24, the second in 23..16
        const auto c = x->asked.answer(kAskCountryCodes);
        w = std::uint32_t(c[2]) << 24 | std::uint32_t(c[3]) << 16;
    }
    TxMsg m;
    m.header = make_header(t & 0x1F, w ? 1 : 0, rev, t & kAskExt);
    if (w) { m.len = 4; k2::le::put32(&m.data[0], w); }
    return m;
}

int SourceAsks::reply(std::uint16_t header) {
    const std::uint8_t type = header & 0x1F;
    const bool ext = header >> 15;
    if (!ext && !((header >> 12) & 7)) {
        if (type == kCtlNotSupported) x->asked.ask[q] = Asked::NotSupported;
        else if (type == kCtlReject) x->asked.ask[q] = Asked::Rejected;
        else if (type != kCtlWait) return -1;
        return 0;
    }
    return (type | (ext ? 0x80 : 0)) == kAskSlots[q].key ? 1 : -1;
}

void Probe::start(std::uint8_t rev, std::uint32_t now, std::uint8_t known, std::span<const std::uint32_t> id_vdos, Engine* ask,
                  unsigned asks) {
    st_ = {};
    asks_ = {ask, std::uint8_t(asks)};
    st_.state = ProbeState::Running;
    rev_ = rev;
    started_ = now;
    awaiting_ = tx_pending_ = tx_sent_ = false;
    if (rev < 2) st_.skipped_mask = probe_bit(ProbeStep::MfrInfo) | probe_bit(ProbeStep::CapsExt);   // PD 2.0 has neither
    st_.ok_mask = std::uint8_t(known & ~st_.skipped_mask);
    if (st_.ok_mask & probe_bit(ProbeStep::Identity)) {
        id_end(IdOut::Ack);
        st_.id_n = std::uint8_t(std::min(id_vdos.size(), kIdVdos));
        std::copy_n(id_vdos.begin(), st_.id_n, st_.id_vdo.begin());
    }
    next_step();
}

void Probe::next_step() {
    while (st_.step < ProbeStep::Done && ((st_.skipped_mask | st_.ok_mask) & probe_bit(st_.step))) st_.step = ProbeStep(unsigned(st_.step) + 1);
    if (st_.step >= ProbeStep::Done) {
        st_.step = rev_ >= 2 && asks_.next() ? ProbeStep::Ask : ProbeStep::Done;
        if (st_.step == ProbeStep::Done) st_.state = ProbeState::Done;
    }
}

void Probe::step_done(bool ok) {
    if (st_.step == ProbeStep::Identity) id_end(ok ? IdOut::Ack : IdOut::NoReply);   // a refusal set its own outcome first
    if (st_.step < ProbeStep::Done) (ok ? st_.ok_mask : st_.skipped_mask) |= probe_bit(st_.step);   // the tail has its own record
    awaiting_ = tx_pending_ = tx_sent_ = false;
    next_step();
}

void Probe::build() {
    TxMsg m;
    switch (st_.step) {
        case ProbeStep::Identity: {
            const std::uint32_t h = vdm_header(kPdSvid, kVdmDiscoverIdentity, rev_);
            m.header = make_header(kMsgVendorDefined, 1, rev_);
            m.len = 4;
            k2::le::put32(&m.data[0], h);
            break;
        }
        case ProbeStep::MfrInfo: m = get_manufacturer_info_msg(rev_); break;
        case ProbeStep::CapsExt: m.header = make_header(kCtlGetSourceCapExt, 0, rev_); break;
        case ProbeStep::Ask: m = asks_.msg(rev_); break;
        case ProbeStep::Done: return;
    }
    tx_ = m;
    tx_pending_ = true;
}

void Probe::tick(std::uint32_t now, bool cc_idle, bool hold) {
    if (st_.state != ProbeState::Running) return;
    if (std::int32_t(now - started_) >= std::int32_t(kProbeTotalMs)) {   // out of time: what was not answered is skipped
        id_end(IdOut::NoReply);
        for (auto s : {ProbeStep::Identity, ProbeStep::MfrInfo, ProbeStep::CapsExt})
            if (!(st_.ok_mask & probe_bit(s))) st_.skipped_mask |= probe_bit(s);
        st_.state = ProbeState::Done; st_.step = ProbeStep::Done; tx_pending_ = awaiting_ = false;
        return;
    }
    if (tx_pending_) return;
    if (awaiting_) {
        if (std::int32_t(now - deadline_) >= 0) step_done(false);   // silence: the source ignores it
        return;
    }
    if (cc_idle && !(hold && st_.step == ProbeStep::Ask)) build();
}

bool Probe::take_tx(TxMsg& out) {
    if (!tx_pending_) return false;
    out = tx_;
    tx_pending_ = false;
    tx_sent_ = true;
    if (st_.step == ProbeStep::Ask) {
        asks_.x->asked.ask[asks_.q] = Asked::NoAnswer;
        st_.asked |= std::uint8_t(1u << asks_.q);
    }
    return true;
}

void Probe::on_tx_result(bool ok, std::uint32_t now) {
    if (st_.state != ProbeState::Running || !tx_sent_) return;
    tx_sent_ = false;
    if (!ok) {   // no GoodCRC: not retried
        if (st_.step == ProbeStep::Identity) id_end(IdOut::TxFail);
        step_done(false);
        return;
    }
    awaiting_ = true;
    deadline_ = now + (st_.step == ProbeStep::Ask ? kAskRespMs : kProbeRespMs);
}

void Probe::on_message(Sop sop, std::uint16_t header, std::span<const std::uint8_t> payload, std::uint32_t) {
    if (st_.state != ProbeState::Running || !awaiting_ || sop != Sop::Sop) return;
    const std::uint8_t type = header & 0x1F;
    const unsigned num_do = (header >> 12) & 7;
    const bool ext = (header >> 15) & 1;
    if (st_.step == ProbeStep::Ask) {
        if (const int r = asks_.reply(header); r >= 0) step_done(r != 0);
        return;
    }
    if (num_do == 0 && !ext) {
        if (type == kCtlReject || type == kCtlNotSupported || type == kCtlWait) {
            if (st_.step == ProbeStep::Identity)
                id_end(type == kCtlReject ? IdOut::Reject : type == kCtlWait ? IdOut::Wait : IdOut::NotSupported);
            step_done(false);
        }
        return;
    }
    switch (st_.step) {
        case ProbeStep::Identity: {
            if (ext || type != kMsgVendorDefined || payload.size() < 4 || !(payload[1] & 0x80)) return;
            if ((payload[0] & 0x1F) != kVdmDiscoverIdentity) return;
            const std::uint8_t ctype = (payload[0] >> 6) & 3;   // 0 is our own request echoed
            if (ctype == 1) {   // this probe's own ACK: its VDOs, whatever else the engine heard before
                st_.id_n = std::uint8_t(std::min<std::size_t>(payload.size() / 4 - 1, kIdVdos));
                for (unsigned i = 0; i < st_.id_n; ++i) {
                    const std::uint8_t* v = &payload[4 + 4 * i];
                    st_.id_vdo[i] = k2::le::get32(v);
                }
                step_done(true);
            } else if (ctype != 0) {   // NAK or BUSY
                id_end(ctype == 2 ? IdOut::Nak : IdOut::Busy);
                step_done(false);
            }
            break;
        }
        case ProbeStep::MfrInfo:
            if (ext && type == kExtManufacturerInfo) step_done(true);
            break;
        case ProbeStep::CapsExt:
            if (ext && type == kExtSourceCapsExt) step_done(true);
            break;
        case ProbeStep::Done: case ProbeStep::Ask: break;
    }
}

std::uint8_t known_steps(const VdmInfo& vdm, const ExtInfo& ext, const SourceCaps& caps, const SourceCaps& epr) {
    std::uint8_t k = vdm.identity.valid ? probe_bit(ProbeStep::Identity) : std::uint8_t(0);
    if (ext.mfr.valid) k |= probe_bit(ProbeStep::MfrInfo);
    std::uint32_t mw = 0;
    for (const SourceCaps* c : {&caps, &epr})
        for (unsigned i = 0; c->valid && i < c->num_pdos && i < c->pdos.size(); ++i)
            if (c->pdos[i].type == PdoType::Fixed) mw = std::max(mw, std::uint32_t(c->pdos[i].max_mv) * c->pdos[i].max_ma / 1000u);
    if (ext.caps_ext.valid && std::max<std::uint32_t>(ext.caps_ext.pdp_w, ext.caps_ext.epr_pdp_w) * 1000u >= mw) k |= probe_bit(ProbeStep::CapsExt);
    return k;
}

VidPid resolve_vid_pid(const Identity& id, const ExtInfo& ext) {
    if (id.valid && real_vid(id.vid)) return {id.vid, id.pid};
    if (ext.mfr.valid && real_vid(ext.mfr.vid)) return {ext.mfr.vid, ext.mfr.pid};
    if (ext.caps_ext.valid && real_vid(ext.caps_ext.vid)) return {ext.caps_ext.vid, ext.caps_ext.pid};
    return {};
}

ProbeResult probe_result(const ProbeStatus& st, const VdmInfo& vdm, const ExtInfo& ext, const SourceCaps& caps) {
    ProbeResult r;
    const bool mfr = (st.ok_mask & probe_bit(ProbeStep::MfrInfo)) && ext.mfr.valid;
    const bool cex = (st.ok_mask & probe_bit(ProbeStep::CapsExt)) && ext.caps_ext.valid;
    if (vdm.identity.valid && real_vid(vdm.identity.vid)) { r.vid = vdm.identity.vid; r.pid = vdm.identity.pid; }
    else if (mfr && real_vid(ext.mfr.vid)) { r.vid = ext.mfr.vid; r.pid = ext.mfr.pid; }
    else if (cex && real_vid(ext.caps_ext.vid)) { r.vid = ext.caps_ext.vid; r.pid = ext.caps_ext.pid; }
    if (mfr) {
        unsigned n = 0;
        for (unsigned i = 0; i < sizeof ext.mfr.name && n < sizeof r.mfr - 1 && ext.mfr.name[i]; ++i) {
            const char c = ext.mfr.name[i];
            if (c >= 0x20 && c < 0x7F) r.mfr[n++] = c;
        }
        while (n && r.mfr[n - 1] == ' ') r.mfr[--n] = 0;
    }
    // The SCEDB PDP (byte 23) is the SPR rating: an EPR charger is rated by its EPR PDP or its EPR offers (positions 8 on).
    std::uint32_t mw = 0, epr_mw = 0;
    if (caps.valid)
        for (unsigned i = 0; i < caps.num_pdos && i < caps.pdos.size(); ++i) {
            mw = std::max(mw, caps.pdos[i].max_mw);
            if (i >= 7) epr_mw = std::max(epr_mw, caps.pdos[i].max_mw);
        }
    const std::uint32_t claim = cex ? std::max<std::uint32_t>(ext.caps_ext.pdp_w, ext.caps_ext.epr_pdp_w) * 1000u : 0u;
    const std::uint32_t pick = claim ? std::max(claim, epr_mw) : mw;
    r.pdp_w = std::uint8_t(std::min<std::uint32_t>((pick + 500) / 1000, 255));
    return r;
}

}  // namespace k2::pd
