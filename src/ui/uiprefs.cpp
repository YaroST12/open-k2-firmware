// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Remembered user preferences on the littlefs volume. See include/k2/ui/uiprefs.hpp.
#include "k2/core/log.hpp"
#include "k2/core/strpack.hpp"
#include "k2/ui/uiprefs.hpp"
#include "k2/core/change_events.hpp"

#include <cstring>

#include "k2/drivers/flash.hpp"
#include "k2/drivers/fs_flash.hpp"
#include "k2/drivers/usb.hpp"

namespace k2::uiprefs {
Prefs stored() { return load(fs::instance()); }

bool set(Prefs p) {
    const bool ok = save(fs::instance(), p);
    events::mark(events::kSettings);
    K2LOG("[PREFS] qc_after_pd=%d screenshot=%d smoothing=%s rotation=%s%u buttons=%d wake=%d hero=%u level=%u back=%u (%s)\n",
          p.qc_after_pd ? 1 : 0, p.screenshot ? 1 : 0, smoothing::name(p.smoothing), p.rotation_manual ? K2_P("manual") : "auto",
          unsigned(p.rotation) * 90, p.rotate_buttons ? 1 : 0, p.idle_wake ? 1 : 0, unsigned(p.home_hero),
          unsigned(p.ct_level), unsigned(p.long_back), ok ? K2_P("saved") : K2_P("FLASH ERROR"));
    return ok;
}

}  // namespace k2::uiprefs
