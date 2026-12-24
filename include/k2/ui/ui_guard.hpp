// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Tools > Bench supply, Fuse and Charge limit: one page class over the guard service (k2/guard/guard.hpp), one Kind per row.
// Two 48 px readouts with the state word beside them, one status line, then a RowList: the action first (Turn on, Arm, Start; a
// second OK where the service asks for a confirm), the settings under it. OK opens a setting, - / + step it, a second OK goes to the
// fine step, the next one closes. The guard runs whether or not the page is shown; the page only reads it and gives it orders.
// BACK reads Stop while the supply is on (the first press turns it off).
#pragma once
#include <cstdint>

#include "k2/guard/guard.hpp"
#include "k2/ui/kit.hpp"
#include "k2/ui/ui_pages.hpp"

namespace k2 {

class GuardPage final : public PageBase {
public:
    enum class Kind : uint8_t { Supply, Fuse, Limit };
    GuardPage(UiContext &c, Kind k);
    void draw_static() override;
    void update(uint32_t now_ms) override;
    bool on_event(Event e) override;
    Strip labels() const override;
    void invalidate() override;
    void enter() override;
    const ListState &list_state() const { return ctx_.rows.state(); }
    std::string_view status() const { return line_.view(); }
    std::string_view word() const { return word_.view(); }
    int selected() const { return sel_; }
    bool armed() const { return armed_until_ != 0; }
    bool editing() const { return edit_; }

private:
    enum Id : uint8_t { On, Off, Apply, Arm, Disarm, Reset, Start, EndRun,                     // actions
                        Volts, Amps, Ov, Uv, Oc, Op, Delay, Curve, Blank, Retries, Inline,   // settings
                        Wh, Mah, Time, Tail, TailS, StartA, Temp, kIds };
    static void row_fn(void *self, int index, bool focused, kit::RowSpec &out);
    [[gnu::noinline]] void value_text(Id id);
    void build();                        // ids_ for the state, the cursor kept on its row
    uint32_t live_sig() const;           // this kind's settings in the service, as a word
    void load();                         // the working copy from the service
    void sync();                         // ... again when someone else wrote them
    int32_t value(Id id) const;
    void put(Id id, int32_t v);
    void step(int dir);
    void act(bool confirm);
    void say(guard::Res r);
    bool locked() const;                 // the settings belong to an armed fuse or a running limit
    void compose();                      // the readouts, the word and the line
    Id cur() const { return static_cast<Id>(ids_[sel_]); }

    Kind kind_;
    uint16_t ink_ K2_BSS_INIT(0);
    bool edit_ K2_BSS_INIT(false), fine_ K2_BSS_INIT(false), full_ = true;
    uint16_t mv_ K2_BSS_INIT(0), ma_ K2_BSS_INIT(0);
    guard::FuseCfg f_;
    StrBuf<36> line_;
    guard::LimitCfg l_;
    uint32_t armed_until_ K2_BSS_INIT(0), drawn_at_ K2_BSS_INIT(0), sig_ K2_BSS_INIT(0), seen_ K2_BSS_INIT(0);
    int n_ K2_BSS_INIT(0), sel_ K2_BSS_INIT(0);
    Field hero_[2];
    StrBuf<8> top_, low_, word_;
    StrBuf<24> text_;
    StrBuf<12> tail_;
    StrBuf<32> note_;
    uint8_t ids_[16] K2_BSS_ZERO;
};

}  // namespace k2
