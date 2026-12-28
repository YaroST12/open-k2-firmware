// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/core/port_cable.hpp"

#include "k2/core/log.hpp"
#include "k2/core/strpack.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/drivers/systick.hpp"
#include "k2/pd/emk_quirk.hpp"
#include "k2/pd/emk_ra.hpp"
#include "k2/pd/emk_spoof.hpp"

namespace k2::port_cable {
namespace {
// The cable stays chosen over a replug or a charger's power cycle, not over a port left empty, nor with a source that only
// reaches our own Ra (a one-wire cable: it sees no Rd and never offers).
constexpr std::uint32_t kEmptyMs = 30000;   // no VBUS and no Rp on the Rd line
constexpr std::uint32_t kBehindMs = 2000;   // a level on the Ra line, nothing on the Rd line
constexpr std::int32_t kNoRpMv = 150;       // under our Rd a source's Rp reads 200 mV or more
constexpr std::int32_t kNoVbusMv = 800;     // vSafe0V

struct ModuleState {
    std::uint32_t generation = 0;   // emk_spoof's at our arm: another arm or a disarm since = not ours any more
    std::uint32_t attach_at = 0;
    std::uint32_t left_since = 0;   // the port reads empty or wrong since then, 0 = it does not
    std::uint16_t seq = 0;          // the library id of a saved clone armed here
    std::uint8_t cable = 0;         // wire byte of the identity armed here, 0 = none
    bool pending = false;           // detached, the attach comes at attach_at
    bool left_behind = false;       // left_since counts a source on the Ra, not an empty port
};
constinit ModuleState g_st;

// Why the port cable no longer belongs on this port, at most 12 characters; nullptr while its charger may still be there.
const char* port_left(std::uint32_t now) {
    const fusb302::NetLevels n = fusb302::net_levels();
    const bool nobody = fusb302::active_cc() == 0 && n.cc2 >= 0 && n.cc2 < kNoRpMv;
    const bool behind = nobody && n.cc1 >= emkra::kWireDeadMv;
    if (!behind && !(nobody && n.vbus >= 0 && n.vbus < kNoVbusMv)) {
        g_st.left_since = 0;
        return nullptr;
    }
    if (g_st.left_since == 0 || g_st.left_behind != behind) {
        g_st.left_since = now | 1u;
        g_st.left_behind = behind;
    }
    if (static_cast<std::int32_t>(now - g_st.left_since) < std::int32_t(behind ? kBehindMs : kEmptyMs)) return nullptr;
    return behind ? K2_P("source on Ra") : K2_P("port empty");
}

void release() {
    if (holds()) emk_spoof::disarm();
    g_st.cable = 0;
    g_st.pending = false;
    g_st.left_since = 0;
    // Under another identity the Ra is its owner's now; with none armed it is a leftover of ours.
    if (!emk_spoof::active() && fusb302::ra_port()) {
        fusb302::ra_set(false);
        fusb302::set_force_line(0);
    }
    fusb302::ra_port_forget();
}
}  // namespace

bool holds() { return g_st.cable != 0 && emk_spoof::active() && emk_spoof::generation() == g_st.generation; }

std::uint8_t shown() {
    if (!emk_spoof::active()) return 0;
    if (holds()) return g_st.cable == kSaved ? kOther : g_st.cable;
    for (unsigned id : emrec::kBuiltinIds)
        if (emk_spoof::record() == emrec::builtin_cable(id)) return std::uint8_t(id + 1);
    return kOther;
}

std::uint16_t saved_seq() { return holds() && g_st.cable == kSaved ? g_st.seq : 0; }

pd::Err check(std::uint8_t want) {
    if (emk_spoof::active() && !holds()) return pd::Err::SpoofArmed;
    if (want != 0 && !holds() && !fusb302::cmd_detached() && fusb302::physical_cable().observed) return pd::Err::ThroughCable;
    return pd::Err::Ok;
}

bool differs(Want want) {
    std::uint8_t c = want.cable;
    if (c != 0 && c != kSaved) c = std::uint8_t(emrec::canonical_builtin_id(c - 1u) + 1u);
    if (c != (holds() ? g_st.cable : 0)) return true;
    return c == kSaved && want.seq != g_st.seq;
}

namespace {
// The identity armed here (`cable` 0: none) and the attach put off to `at_ms`.
bool set(std::uint8_t cable, const emrec::Record* rec, const emk_quirk::Quirks* quirks, std::uint32_t at_ms) {
    if (holds()) emk_spoof::disarm();
    g_st.cable = 0;
    if (cable != 0) {
        if (emk_spoof::arm(*rec, *quirks) != emk_spoof::Err::Ok) return false;
        g_st.cable = cable;
        g_st.generation = emk_spoof::generation();
    }
    g_st.attach_at = at_ms;
    g_st.pending = true;
    K2LOG("[PD] port cable %u set\n", unsigned(g_st.cable));
    return true;
}
}  // namespace

bool change(std::uint8_t cable, std::uint32_t at_ms) {
    if (cable == 0) return set(0, nullptr, nullptr, at_ms);
    const unsigned id = emrec::canonical_builtin_id(cable - 1u);
    const emrec::Record rec = emrec::builtin_cable(id);
    emk_quirk::Quirks quirks;
    emk_quirk::builtin_quirks(id, quirks);
    return set(std::uint8_t(id + 1), &rec, &quirks, at_ms);
}

bool change_saved(std::uint16_t seq, const emrec::Record& rec, const emk_quirk::Quirks& quirks, std::uint32_t at_ms) {
    g_st.seq = seq;
    return set(kSaved, &rec, &quirks, at_ms);
}

bool pending() { return g_st.pending; }
void cancel() { g_st.pending = false; }

bool present() {
    if (!holds()) return true;
    if (!fusb302::ra_set(true)) return false;
    fusb302::ra_port_own();
    return true;
}

void clear() { release(); }

void poll(std::uint32_t now_ms, bool run_busy) {
    if (g_st.cable == 0 && !g_st.pending) return;
    if (g_st.cable != 0) {
        const char* why = nullptr;   // at most 12 characters: a logged %s is cut there
        if (!holds()) why = K2_P("other armed");
        else if (run_busy) why = K2_P("run");
        else if (fusb302::inline_mode()) why = K2_P("inline");
        else if (!fusb302::cmd_detached()) {   // attached: the Ra is up, on a port with both CC wires
            if (!fusb302::ra_port()) why = K2_P("Ra off");
            else if (fusb302::ra_one_wire() != 0) why = K2_P("one-wire");
            else why = port_left(now_ms);
        } else g_st.left_since = 0;   // `pd detach` holds the port: an empty port is what it asked for
        if (why != nullptr) {
            K2LOG("[PD] port cable %u dropped: %s\n", unsigned(g_st.cable), why);
            release();
            return;
        }
    }
    if (!g_st.pending || static_cast<std::int32_t>(now_ms - g_st.attach_at) < 0) return;
    g_st.pending = false;
    if (!fusb302::cmd_detached()) return;   // a run or a tool put the Rd back meanwhile
    if (!present()) {
        K2LOG("[PD] port cable %u: the Ra mode refused, the port stays detached\n", unsigned(g_st.cable));
        return;
    }
    fusb302::unit_attach(false);
}

}  // namespace k2::port_cable
