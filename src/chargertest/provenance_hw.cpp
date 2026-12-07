// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/chargertest/provenance.hpp"

#include <array>

#include "k2/core/version.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/pd/emk_spoof.hpp"
#include "k2/pd/emrec.hpp"

namespace k2::provenance {

[[gnu::noinline]] void capture(bool spoof_run, std::uint8_t builtin, std::uint16_t seq, std::span<std::uint8_t, kBytes> out,
                               std::uint16_t kept_mv, std::uint16_t kept_ma) {
    Facts f;
    f.kept_mv = kept_mv; f.kept_ma = kept_ma;
    f.spoof_run = spoof_run;
    f.asked = emk_spoof::requests();
    f.answered = emk_spoof::replies();
    f.builtin = builtin;
    f.seq = seq;
    pd::Emarker spoof;
    if (spoof_run) {   // the armed record as the charger read it: its five VDOs parsed like a real answer
        const emrec::Record& rec = emk_spoof::record();
        std::array<std::uint8_t, 20> raw{};
        for (unsigned i = 0; i < 5; ++i)
            for (unsigned b = 0; b < 4; ++b) raw[4 * i + b] = std::uint8_t(emrec::vdo(rec, i) >> (8 * b));
        spoof = pd::parse_emarker(raw, 5);
        f.spoof = &spoof;
    }
    f.real = &fusb302::emarker();
    encode(classify(f, kFwId), out);
}

}  // namespace k2::provenance
