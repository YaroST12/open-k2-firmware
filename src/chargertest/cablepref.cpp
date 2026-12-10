// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The remembered cable identity on the littlefs volume. See include/k2/chargertest/cablepref.hpp.
#include "k2/chargertest/cablepref.hpp"

#include "k2/core/change_events.hpp"
#include "k2/drivers/fs_flash.hpp"
#include "k2/core/log.hpp"
#include "k2/core/strpack.hpp"

namespace k2::cablepref {

std::optional<ctcable::Choice> stored() { return load(fs::instance()); }

bool set(ctcable::Choice c) {
    const bool ok = save(fs::instance(), c);
    events::mark(events::kSettings);
    K2LOG("[CABLE] selection kind=%u seq=%u (%s)\n", unsigned(c.kind), unsigned(c.seq), ok ? K2_P("saved") : K2_P("FLASH ERROR"));
    return ok;
}

bool clear() {
    const bool ok = clear(fs::instance());
    K2LOG("[CABLE] selection cleared (%s)\n", ok ? K2_P("default again") : K2_P("FLASH ERROR"));
    return ok;
}

}  // namespace k2::cablepref
