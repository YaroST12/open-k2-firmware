// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/ui/fresh_caps.hpp"

#include "k2/core/log.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/pd/emk_spoof.hpp"

namespace k2::fresh_caps {

bool cable_read(bool armed) { return armed && emk_spoof::active() && emk_spoof::requests() > 0; }

bool step(pd::CapsAsk& a, bool armed, std::uint32_t now) {
    if (!a.active() && a.end() != pd::CapsAsk::End::None) return false;
    if (!a.active()) a.begin(now);
    const pd::CapsAsk::In in{.now = now, .caps_rx = fusb302::caps_count(),
                             .ready = fusb302::sink_status().state == pd::SinkState::Ready && fusb302::caps().valid};
    if (a.due()) {
        a.sent(cable_read(armed) && fusb302::caps().valid ? fusb302::refresh_source_caps() : pd::Err::BadChoice, in);
        if (a.due()) return true;   // the sink is busy for now
        if (a.active()) {
            K2LOG("[PD] cable read: Get_Source_Cap for the cable's list (%u PDOs held)\n", unsigned(fusb302::caps().num_pdos));
            return true;
        }
    } else if (a.poll(in) == pd::CapsAsk::End::None) {
        return true;
    }
    using E = pd::CapsAsk::End;
    const E e = a.end();
    if (e != E::Skipped)
        K2LOG("[PD] cable read: Get_Source_Cap %s, %u PDOs\n",
              e == E::Fresh ? K2_P("answered") : e == E::Unanswered ? K2_P("unanswered") : K2_P("refused"), unsigned(fusb302::caps().num_pdos));
    return false;
}

}  // namespace k2::fresh_caps
