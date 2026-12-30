// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/core/math_opt.hpp"
#include "k2/pd/pd_engine.hpp"
#include "k2/chargertest/le_bytes.hpp"

#include <algorithm>

#include "k2/core/hot.h"

namespace k2::pd {

namespace {

std::uint32_t le32(const std::uint8_t* p) { std::uint32_t v; __builtin_memcpy(&v, p, 4); return v; }

// A lone PDO with one of these halfwords is receiver noise, not a charger.
bool is_noise_frame(std::uint16_t header, std::span<const std::uint8_t> payload) {
    if (((header >> 12) & 7) != 1 || payload.size() < 4) return false;
    const std::uint32_t pdo = le32(payload.data());
    for (const std::uint16_t n : {0x639C, 0xC7CE, 0x27F6})
        if ((pdo & 0xFFFF) == n || (pdo >> 16) == n) return true;
    return false;
}

}  // namespace

ExtHeader decode_ext_header(std::uint16_t raw) {
    ExtHeader h;
    h.data_size = raw & 0x1FF;
    h.request = (raw >> 10) & 1;
    h.chunk_number = (raw >> 11) & 0xF;
    h.chunked = (raw >> 15) & 1;
    return h;
}

void Engine::on_message(Sop sop, std::uint16_t header, std::span<const std::uint8_t> payload,
                        std::uint8_t cc) {
    usb.on_message(static_cast<usblink::Sop>(sop), header, payload);
    if (sop != Sop::Sop) {
        on_cable_message(sop, header, payload);
        return;
    }
    const bool ext = (header >> 15) & 1;
    const std::uint8_t type = header & 0x1F;
    asked.keep(header, payload);
    if (ext && type == kExtStatus && (header & 0x100) && !++status_rx) status_rx = 1;
    // A dual-role sink's own offers (the source sent it Get_Source_Cap) never replace the source's list. Only then the role bit
    // decides: a source that leaves it clear in its first list is still read.
    if (caps.valid && (caps.raw_header & ~header & 0x100) && type == (ext ? kExtEprSourceCaps : 0x01) && ((header >> 12) & 7) > 0) return;
    if (!ext && type == 0x01 && ((header >> 12) & 7) > 0) {
        if (is_noise_frame(header, payload)) return;
        decode_source_caps(caps, header, payload, cc);
        epr_total_ = 0;  // a plain Source_Capabilities supersedes any EPR message
        epr_mask_ = 0;
        // EPR withdrawn mid-attach (a port split on a shared charger): the EPR list heard before it no longer stands.
        if (!(caps.pdos[0].raw >> 23 & 1u)) epr_info = {};
        // Caps sniffed after the Request (a boot mid-contract, a re-announce while inline): the
        // contract on record is re-decoded against the list that just arrived.
        if (contract.valid && contract.rdo) apply_rdo(contract.rdo, contract.pos);
    } else if (ext && type == kExtEprSourceCaps) {
        on_epr_caps_chunk(header, payload, cc);
    } else if (ext) {
        on_ext_message(type, payload);
    } else if (!ext && (type == 0x02 || type == 0x09) && ((header >> 12) & 7) > 0) {
        on_request(header, payload);
    } else if (!ext && type == 0x04 && ((header >> 12) & 7) > 0 && !((header >> 8) & 1)) {  // a sink's Sink_Capabilities
        const unsigned n = std::min<unsigned>((header >> 12) & 7, 7);
        sink.valid = payload.size() >= n * 4;
        sink.n = sink.valid ? std::uint8_t(n) : 0;
        for (unsigned i = 0; sink.valid && i < n; i++) sink.raw[i] = le32(payload.data() + 4 * i);
    } else if (!ext && type == kMsgVendorDefined) {
        parse_vdm((header >> 8) & 1 ? vdm : sink_vdm, payload);  // bit 8 on SOP: the sender's power role
    } else if (!ext && ((header >> 12) & 7) == 0) {  // a control message on SOP
        on_sop_control(type, ((header >> 8) & 1) == 0);  // bit 8 clear: the sender is a sink
    } else if (!ext && type == kDataBatteryStatus && ((header >> 12) & 7) >= 1 && payload.size() >= 4) {
        parse_battery_status(payload.first(4), this->ext.battery_status);
    } else if (type == kDataRevision && ((header >> 12) & 7) == 1 &&
               (header & (1u << 8)) && payload.size() >= 4) {
        parse_revision(payload.first(4), this->ext.revision);
    }
}

// Control messages on SOP. Besides the Request answer tracking, a PR_Swap (type 0x0A, sent by either
// partner) is followed to its completion: Accept + PS_RDY exchange the power roles, so the per-side
// VDM records swap with them. Reject / Wait cancel it, a PS_RDY without Accept does not complete it.
// Any control message from a sink (power-role bit clear: its GoodCRC, Get_Source_Cap, Soft_Reset) is
// PD traffic from a far sink behind the K2 and sets sink_ctl_seen (the passive-load gate feeds on it).
void Engine::on_sop_control(std::uint8_t type, bool from_sink) {
    if (from_sink) sink_ctl_seen = true;
    if (type == 0x0A) {  // PR_Swap
        pr_swap_pending_ = true;
        pr_swap_accepted_ = false;
        return;
    }
    if (type == 0x03) {  // Accept
        if (pr_swap_pending_) pr_swap_accepted_ = true;
        if (contract.valid) { contract.accepted = true; contract.rejected = contract.waited = false; }
        return;
    }
    if (type == 0x04 || type == 0x0C) {  // Reject / Wait
        pr_swap_pending_ = pr_swap_accepted_ = false;
        if (contract.valid) { contract.rejected = true; contract.waited = type == 0x0C; contract.accepted = false; }
        return;
    }
    if (type == 0x06) {  // PS_RDY
        if (pr_swap_pending_ && pr_swap_accepted_) {
            std::swap(vdm, sink_vdm);  // the power roles just exchanged; the data roles did not
            pr_swap_pending_ = pr_swap_accepted_ = false;
        }
        if (contract.valid) contract.ready = true;
    }
}

void SourceReadout::keep(std::uint16_t header, std::span<const std::uint8_t> p) {
    const bool ext = header >> 15;
    if (!(header & 0x100) || (!ext && !((header >> 12) & 7))) return;   // a sink's (Port Power Role), or a control message
    if (ext) {
        if (p.size() < 2) return;
        const ExtHeader eh = decode_ext_header(k2::le::get16(&p[0]));
        if (eh.request || eh.chunk_number != 0) return;   // only chunk 0 is kept
        p = p.subspan(2, std::min<std::size_t>(p.size() - 2, eh.data_size));
    }
    const std::uint8_t key = std::uint8_t((header & 0x1F) | (ext ? 0x80 : 0));
    if (key == kDataAlert && p.size() >= 4) { alert = p[3]; if (alerts != 0xFF) alerts++; }
    for (unsigned q = 0; q < kAskCount; q++) {
        const AskSlot& s = kAskSlots[q];
        if (s.key != key) continue;
        len[q] = std::uint8_t(std::min<std::size_t>(p.size(), s.cap));
        std::copy_n(p.begin(), len[q], data.begin() + s.off);
    }
}

void Engine::reset_source() {
    const std::uint32_t rx = caps.rx_count, req = contract.requests;
    source_gen++;
    caps = {};
    epr_info = {};
    vdm = {};
    sink_vdm = {};
    ext = {};
    asked = {};
    status_rx = 0;
    mfr_target_batt = false;
    usb.on_source_reset();   // the cable's facts go with reset_cable()
    contract = {};
    caps.rx_count = rx;
    contract.requests = req;
    epr_total_ = 0;
    epr_mask_ = 0;
    pr_swap_pending_ = pr_swap_accepted_ = false;
    sink_ctl_seen = false;   // the sink-role control messages belong to the partner that is gone
}

// A Request (type 2, or EPR_Request type 9 with the RDO first) from a sink: power role bit 8 clear.
void Engine::on_request(std::uint16_t header, std::span<const std::uint8_t> payload) {
    if (((header >> 8) & 1) || payload.size() < 4) return;
    const std::uint32_t rdo = le32(payload.data());
    const unsigned pos = rdo >> 28;
    if (pos == 0) return;
    contract.valid = true;
    contract.ready = false;
    contract.accepted = false;
    contract.rejected = false;
    contract.waited = false;
    contract.epr = (header & 0x1F) == 0x09;
    contract.pos = std::uint8_t(pos);
    contract.rdo = rdo;
    contract.requests++;
    apply_rdo(rdo, pos);
}

void Engine::apply_rdo(std::uint32_t rdo, unsigned pos) {
    const Pdo* p = (caps.valid && pos >= 1 && pos <= caps.num_pdos) ? &caps.pdos[pos - 1] : nullptr;
    const Rdo d = decode_rdo(rdo, p);
    contract.flags = d.flags;   // the flag bits are layout-independent, always kept
    if (p) {
        contract.mv = d.mv;
        contract.op_ma = d.op_ma;
        contract.max_ma = d.max_ma;
    } else {
        // No PDO at that position: the fixed/PPS layout is a guess (a PPS voltage would read as a
        // max current). Unknown stays 0 until caps arrive (then apply_rdo runs again).
        contract.mv = 0;
        contract.op_ma = 0;
        contract.max_ma = 0;
    }
}

bool Engine::cable_thunderbolt() const {
    for (std::size_t i = 0; i < cable_vdm.num_svids; i++)
        if (cable_vdm.svids[i] == 0x8087) return true;
    return false;
}

// SOP' / SOP'' traffic: only VDM ACKs are kept (a cable never sends anything else we decode,
// and the source's REQs to the cable are not ours to answer).
void Engine::on_cable_message(Sop sop, std::uint16_t header, std::span<const std::uint8_t> payload) {
    if (((header >> 15) & 1) || (header & 0x1F) != kMsgVendorDefined) return;
    const unsigned ndo = std::min<std::size_t>((header >> 12) & 7, payload.size() / 4);
    if (ndo == 0) return;
    const std::uint32_t vh = k2::le::get32(&payload[0]);
    if (((vh >> 6) & 3) != 1) return;  // ACK only
    if ((vh >> 16) == 0x05AC) {  // Apple cable metadata chunk
        if (apple.chunks < AppleCable::kChunks && ndo >= 2) {
            std::uint8_t* dst = &apple.bytes[apple.chunks * 24];
            const std::size_t n = std::min<std::size_t>((ndo - 1) * 4, 24);
            for (std::size_t i = 0; i < n; i++) dst[i] = payload[4 + i];
            apple.chunks++;
        }
        return;
    }
    if (!((vh >> 15) & 1)) return;  // the rest is structured
    switch (vh & 0x1F) {
        case 1:
            cable = parse_emarker(payload, ndo);
            cable_acks++;
            cable.sop = sop == Sop::SopP ? 1 : 2;
            cable.spec_rev = (header >> 6) & 3;
            break;
        case 2:
        case 3: parse_vdm(cable_vdm, payload); break;
        default: break;
    }
}

// Small extended messages: only the first chunk is decoded (a block longer than one chunk,
// such as a full Manufacturer_Info, is decoded from what chunk 0 carries).
void Engine::on_ext_message(std::uint8_t type, std::span<const std::uint8_t> payload) {
    if (payload.size() < 2) return;
    const ExtHeader eh = decode_ext_header(k2::le::get16(&payload[0]));
    if (eh.request || (eh.chunked && eh.chunk_number != 0)) return;
    const auto data = payload.subspan(2, std::min<std::size_t>(payload.size() - 2, std::min<std::size_t>(eh.data_size, kChunkBytes)));
    switch (type) {
        case kExtSourceCapsExt: parse_source_caps_ext(data, ext.caps_ext); break;
        case kExtStatus: parse_status(data, ext.status); break;
        case kExtBatteryCaps: parse_battery_caps(data, ext.battery); break;
        case kExtManufacturerInfo:
            parse_manufacturer_info(data, mfr_target_batt ? ext.batt_mfr : ext.mfr);
            mfr_target_batt = false;
            break;
        case kExtPpsStatus: parse_pps_status(data, ext.pps); break;
        default: break;
    }
}

// EPR_Source_Capabilities is a stream of up to 11 PDOs split into 26-byte chunks; chunk 0
// holds PDOs 1..6 and half of the 7th. Chunk 0 starts a message, later chunks are placed
// by number and only counted when a message is in progress.
void Engine::on_epr_caps_chunk(std::uint16_t header, std::span<const std::uint8_t> payload,
                               std::uint8_t cc) {
    if (payload.size() < 2) return;
    const ExtHeader eh = decode_ext_header(k2::le::get16(&payload[0]));
    if (eh.request) return;  // a sink asking for a chunk: no data in it
    const std::size_t chunk = eh.chunked ? eh.chunk_number : 0;
    if (chunk * kChunkBytes >= epr_buf_.size()) return;
    SourceCaps& dst = epr_info_only ? epr_info : caps;   // an asked-for SPR-mode list never replaces the live one
    if (chunk == 0) {
        epr_total_ = std::min<std::size_t>(eh.data_size, epr_buf_.size());
        epr_mask_ = 0;
        epr_buf_.fill(0);
        dst.rx_count++;
    }
    if (epr_total_ == 0) return;  // no chunk 0 yet
    const std::size_t off = chunk * kChunkBytes;
    const std::size_t n = math::min3(payload.size() - 2, kChunkBytes, std::size_t(epr_total_) - std::min<std::size_t>(off, epr_total_));
    std::copy_n(payload.begin() + 2, n, epr_buf_.begin() + off);
    epr_mask_ |= std::uint8_t(1u << chunk);

    const std::size_t nchunks = (epr_total_ + kChunkBytes - 1) / kChunkBytes;
    const bool complete = epr_mask_ == ((1u << nchunks) - 1);
    // Bytes usable from the start: whole chunks in sequence, the last one possibly short.
    std::size_t have = 0;
    for (std::size_t c = 0; c < nchunks && (epr_mask_ >> c & 1); c++)
        have = std::min<std::size_t>(epr_total_, (c + 1) * kChunkBytes);
    const std::size_t whole = have / 4;

    dst.pdos = {};
    for (std::size_t i = 0; i < whole; i++) dst.pdos[i] = decode_pdo(le32(&epr_buf_[4 * i]));
    dst.valid = true;
    dst.epr = true;
    dst.epr_partial = !complete;
    dst.num_pdos = std::uint8_t(whole);
    dst.active_cc = cc;
    dst.spec_rev = (header >> 6) & 3;
    dst.raw_header = header;
    // The live list grew: a contract decoded while the chunks were still arriving is re-decoded.
    if (!epr_info_only && contract.valid && contract.rdo) apply_rdo(contract.rdo, contract.pos);
}

}  // namespace k2::pd
