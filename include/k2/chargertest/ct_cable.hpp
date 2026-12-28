// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The cable identity a charger-test run presents ("Cable identity" dialog at START, Cmd::ChargerCable): pure values,
// shared by the page, the remote protocol and the host tests.
//
// Off          no spoof and no Ra: today's behaviour, a spoof the user armed elsewhere stays as it is.
// Builtin      a built-in passive cable, `seq` = its emrec::builtin_cable() id (1, 2, 4 or 8..11, see kDialogIds), answered on SOP'.
//              Seq 0 is the older spelling of the default built-in (kBuiltinKind), seq 3 the retired "OnePlus 100W (mag)"
//              (now id 4), seq 5, 6 and 7 removed identities (now the default); canonical() maps them all.
// Saved        a clone from the e-marker library (`seq` = its library id).
// Any identity but Off also turns the Ra mode on for the run (PC13 high = an Ra on CC1, Rd on CC2 alone, k2/pd/emk_ra.hpp).
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

#include "k2/pd/emrec.hpp"

namespace k2::ctcable {

enum class Kind : uint8_t { Off = 0, Builtin = 1, Saved = 2 };

constexpr unsigned kBuiltinKind = 1;                       // the default built-in: the hardware-proven EPR 50 V / 5 A cable
// The dialog / Spoof list shows built-in ids 1, 2, 4 and 8..11 (id 0, generic, is remote only; 3 and 5..7 are retired, see emrec.hpp).
constexpr unsigned kDialogBuiltins = 7;
constexpr unsigned kDialogIds[kDialogBuiltins] = {emrec::kEprId, emrec::kXiaomi6aId, emrec::kOnePlusId, emrec::kLenovoId,
                                                  emrec::kLenovo140Id, emrec::kLenovo150Id, emrec::kLenovo170Id};
static_assert(kDialogBuiltins == emrec::kBuiltinIds.size() - 1);   // every table row but 0 (generic, remote-only)
constexpr unsigned dialog_id(unsigned row) { return kDialogIds[row < kDialogBuiltins ? row : 0]; }   // built-in id of dialog row `row` (0-based)
constexpr int dialog_row(unsigned id) {   // 0-based dialog row of built-in `id` (a retired id reads as its successor); not in the list: row 0
    id = emrec::canonical_builtin_id(id);
    for (unsigned r = 0; r < kDialogBuiltins; ++r) if (kDialogIds[r] == id) return static_cast<int>(r);
    return 0;
}
constexpr size_t kNameLen = 24;                            // name field of the remote reply (NUL padded)

struct Choice {
    Kind kind = Kind::Off;
    uint16_t seq = 0;   // library id, Saved only
    [[gnu::noinline]] bool operator==(const Choice& o) const { return kind == o.kind && seq == o.seq; }
};

// What the dialog and the Spoof list select while nothing was ever chosen (no /cable.cfg record): the EPR 50 V / 5 A cable, so the
// charger test of a source whose PDO 1 carries the EPR bit can enter EPR mode and run its EPR and AVS levels (decision 2026-11-17).
constexpr Choice kDefaultChoice{Kind::Builtin, static_cast<uint16_t>(kBuiltinKind)};

constexpr bool valid(Choice c) {
    if (c.kind == Kind::Builtin) return emrec::builtin_id_known(c.seq);
    return c.kind == Kind::Off ? c.seq == 0 : c.kind == Kind::Saved && c.seq != 0;
}
constexpr Choice canonical(Choice c) {
    if (c.kind == Kind::Builtin && c.seq == 0) c.seq = kBuiltinKind;
    // stored / remote 3 = OnePlus 100W; the removed ids 6 and 7 = the default EPR cable (emrec.hpp)
    if (c.kind == Kind::Builtin) c.seq = static_cast<uint16_t>(emrec::canonical_builtin_id(c.seq));
    return c;
}

// What the report card records of the identity a run presented: the e-marker's VID / PID (ID header VDO bits 15:0,
// product VDO bits 31:16) and the limits its cable VDO claims (current bits 6:5: 1 = 3 A, 2 = 5 A; voltage bits 10:9: 11b =
// 50 V on an SVDM 2.x answer, every other code 20 V (01b / 10b are the deprecated 30 / 40 V); an unknown code counts as 3 A / 20 V).
struct Facts {
    uint16_t vid = 0, pid = 0, max_mv = 20000, max_ma = 3000;
    uint16_t fixed_ma = 0;   // what this identity opens on a fixed offer above max_ma, 0 = nothing
    uint16_t over5_ma = 0;   // OEM PPS / unlocked-mode allowance above a 5 A VDO, 0 = none
};
// Lenovo's identities whose brick offers more on a fixed level than the cable VDO's 5 A, told apart by PID and cable VDO (ids 8
// and 9 share the PID). 6.75 A is seen on a C135; the others are their bricks' figures, not verified.
struct Opens { uint32_t cable; uint16_t pid, fixed_ma; };
inline constexpr Opens kLenovoOpens[] = {{0x00084040u, emrec::kSlimTipPid, 6750}, {0x000AEE40u, emrec::kSlimTipPid, 7000},
                                         {0x000A4640u, 0xA721, 7000}, {0x000A4640u, 0xA574, 8500}};
constexpr uint16_t lenovo_fixed_ma(uint16_t vid, uint16_t pid, uint32_t cable_vdo) {
    if (vid == emrec::kLenovoVid)
        for (const Opens& o : kLenovoOpens)
            if (o.pid == pid && o.cable == cable_vdo) return o.fixed_ma;
    return 0;
}
// A gate only, never a current that is asked: a row above 5 A asks what the offer lists, when the figure here lets it go (a
// Xiaomi mode must fit under it; a PPS offer needs it above 5 A). OnePlus / Motorola 6500 mA is assumed, not measured; see ROADMAP.
constexpr uint16_t vendor_over5_ma(uint16_t vid, uint16_t max_ma) {
    if (max_ma < 5000) return 0;
    if (vid == emrec::kXiaomiVid) return 6000;
    if (vid == emrec::kOnePlusVid || vid == emrec::kMotorolaVid) return 6500;
    return 0;
}
inline Facts facts(const emrec::Record& rec) {
    Facts f;
    f.vid = static_cast<uint16_t>(emrec::vdo(rec, 1) & 0xFFFF);
    f.pid = static_cast<uint16_t>(emrec::vdo(rec, 3) >> 16);
    const uint32_t cable = emrec::vdo(rec, 4);
    const bool svdm2 = ((emrec::vdo(rec, 0) >> 13) & 3) != 0;   // as pd.cpp parse_emarker: an SVDM 1.0 answer reads 20 V
    f.max_mv = svdm2 && ((cable >> 9) & 3) == 3 ? 50000 : 20000;
    f.max_ma = ((cable >> 5) & 3) == 2 ? 5000 : 3000;
    f.fixed_ma = lenovo_fixed_ma(f.vid, f.pid, cable);
    f.over5_ma = vendor_over5_ma(f.vid, f.max_ma);
    return f;
}

// Cmd::ChargerCable reply: the choice the next START dialog starts on, the identity of the current / last run, and that
// identity's name (empty for Off).
struct Info {
    Choice choice, run;
    std::array<char, kNameLen> run_name{};
};

}  // namespace k2::ctcable
