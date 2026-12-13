// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The share view (see ui_share.hpp).
#include "k2/ui/ui_share.hpp"

#include <algorithm>
#include <cstring>

#include "k2/core/fmt.hpp"
#include "k2/core/strpack.hpp"
#include "k2/drivers/lcd.hpp"
#include "k2/core/lz.hpp"
#include "k2/core/scratch.hpp"
#include "k2/ui/ui.hpp"
#include "k2/ui/ui_viewport.hpp"

namespace k2 {
namespace {

namespace lk = qrshare::link;

// One paint, all in the scratch arena for the paint only (no per-page workspace: the page arena is tight). The encoder takes the
// payload at the front of `temp` and uses the rest as working storage, so nothing needs `temp` once the symbol is in `code`: the
// pixel line reuses it.
//  - A link is byte mode up to the largest version the look policy shows without the hint (version 21, buffers of
//    buf_len_for(21)); its text is built straight at the front of `temp`.
//  - A K2 data frame is alphanumeric text in a buffer of its own, at most version 12.
constexpr std::size_t kLinkBuf = (qr::buf_len_for(lk::kMaxVersion) + 7) & ~std::size_t{7};
struct LinkWork {
    alignas(8) std::uint8_t code[kLinkBuf];
    union {
        std::uint8_t temp[kLinkBuf];
        std::uint16_t line[qrview::kPanelPx];
    };
};
struct FrameWork {
    char text[qrshare::kTextBuf];
    alignas(8) std::uint8_t code[qr::kBufLen];
    union {
        std::uint8_t temp[qr::kBufLen];
        std::uint16_t line[qrview::kPanelPx];
    };
};
union PaintWork {
    LinkWork link;
    FrameWork frame;
};
static_assert(sizeof(LinkWork::temp) >= sizeof(std::uint16_t) * qrview::kPanelPx, "the pixel line fits the encoder's temp");
static_assert(sizeof(FrameWork::temp) >= sizeof(std::uint16_t) * qrview::kPanelPx, "the pixel line fits the encoder's temp");
static_assert(sizeof(PaintWork) <= scratch::kSize, "one paint fits the scratch arena");

// begin(): the packed block of the record (lz::bound of the buffer).
struct PackWork {
    std::uint8_t out[lz::bound(ShareRecord::kMaxBytes)];
};

}  // namespace

bool ShareRecord::begin(qrshare::Type type, std::uint8_t schema, std::string_view title, std::size_t len, std::span<const std::uint8_t> ext,
                        std::span<const std::uint8_t> steps_blk) {
    stage(type, schema, title, len, ext, steps_blk);
    return finish();
}

void ShareRecord::stage(qrshare::Type type, std::uint8_t schema, std::string_view title, std::size_t len, std::span<const std::uint8_t> ext,
                        std::span<const std::uint8_t> steps_blk) {
    type_ = type;
    schema_ = schema;
    char dec[kTitleMax + 1];
    title = strpack::unpack(title, dec);
    title_len_ = std::min(title.size(), kTitleMax);
    std::memcpy(title_buf_.data(), title.data(), title_len_);
    title_buf_[title_len_] = '\0';
    std::uint8_t* const rec = data();
    len_ = len <= cap() ? len : 0;
    packed_ = false;
    v2_ = false;
    left_ = {};
    if (len_ != 0 && qrshare::records::has_v2(type)) {
        // the card and the cable re-pack to schema v2 in place, in the one share record buffer (never longer than the v1
        // record, and smaller than any LZ4 block of it): the link form comes out as the smaller code
        const std::size_t n = qrshare::records::pack_v2(type, {rec, len_}, {rec, cap()}, ext, steps_blk, &left_);
        if (n != 0) {
            len_ = n;
            schema_ = qrshare::records::kSchemaV2;
            v2_ = true;
        } else {
            left_ = {};
        }
    }
}

bool ShareRecord::finish() {
    std::uint8_t* const rec = data();
    if (!v2_ && len_ != 0) {   // LZ4 the record in place when that saves a quarter (the block is built in the scratch arena)
        scratch::Lease lease(K2_P("share"));
        auto &z = scratch::as<PackWork>();
        const std::size_t n = qrshare::pack({rec, len_}, z.out);
        if (n != 0) {
            std::memcpy(rec, z.out, n);
            len_ = n;
            packed_ = true;
        }
    }
    parts_ = qrshare::part_count(len_);
    if (parts_ == 0) len_ = 0;
    return parts_ != 0;
}

SharePage::~SharePage() { ctx_.ui->share_release(); }

void SharePage::show(unsigned index, uint32_t now_ms) {
    index_ = codes() ? index % codes() : 0;
    shown_ms_ = now_ms;
    painted_ = false;
}

void SharePage::enter() {
    encodes_ = paints_ = 0;
    code_n_ = 0;   // a new record: nothing in the arena is ours
    drawn_n_ = 0;
    link_ = has_link_form();
    cycling_ = !link_ && parts() > 1;
    n_ = 0;
    info_ = caption_shown_ = busy_shown_ = false;
    plan_ = {};
    look_ = {};
    show(0, ctx_.now);
}

void SharePage::wipe() {
    const qrview::Area a = area();   // an erase pass turns this into the background, whatever the white says
    lcd::fill_rect(static_cast<std::uint16_t>(a.x), static_cast<std::uint16_t>(a.y), static_cast<std::uint16_t>(a.w),
                   static_cast<std::uint16_t>(a.h), qrview::kWhite);
}

// The code, full screen and centred as the look policy of its version says (k2/ui/qrview.hpp look_for): the box alone is centred
// on the panel; the caption goes in the margin under it when that holds a line, else box and caption are centred as one block
// when both fit (qrview::caption_block_h: versions 12, 21, 22), else it is left out (the text view, Long OK, has it). A code of version 18 or more says "Preparing code..." before the encode and polls USB through it.
void SharePage::paint(bool clear) {
    ContentViewport::Pause unscaled;   // the code is drawn in panel pixels, not through the 224 x 240 mapping
    const qrview::Area a = area();
    painted_ = true;
    paints_++;
    n_ = 0;
    plan_ = {};
    look_ = {};
    caption_shown_ = busy_shown_ = false;
    const int mid = a.y + a.h / 2 - qrview::kLineH / 2;   // the one-line notices sit on the panel's middle
    if (parts() == 0) {
        wipe();
        drawn_n_ = 0;
        qrview::draw_line_in(a, mid, K2_P("Nothing to share"));
        return;
    }

    scratch::Lease lease(K2_P("share"));
    auto &k = scratch::as<PaintWork>();
    const std::uint16_t key = static_cast<std::uint16_t>((index_ & 0x7FFF) | (link_ ? 0x8000u : 0u));
    const bool kept = code_n_ != 0 && code_key_ == key && scratch::epoch() == code_epoch_ + 1;
    std::uint8_t *code;
    std::uint8_t *temp;
    std::uint16_t *line;
    std::size_t tn = 0;
    if (link_) {
        code = k.link.code;
        temp = k.link.temp;
        line = k.link.line;
        const std::span<char> text(reinterpret_cast<char *>(temp), kLinkBuf);
        if (!kept)
            tn = link_parts() > 1 ? lk::encode_part(type(), record(), packed(), v2(), index_, text)
                 : v2()           ? lk::encode_v2(type(), record(), text)
                                  : lk::encode(type(), record(), packed(), text);
    } else {
        code = k.frame.code;
        temp = k.frame.temp;
        line = k.frame.line;
        if (!kept) tn = qrshare::encode_part(type(), schema(), record(), index_, k.frame.text, packed());
    }
    if (kept) n_ = code_n_;
    else encodes_++;
    if (tn != 0) {
        if (link_ && tn > static_cast<std::size_t>(kBusyChars)) {   // the slow ones: say so before the encode
            wipe();
            qrview::draw_line_in(a, mid, kBusyText.data());
            busy_shown_ = true;
        }
        qr::set_poll(&lcd::pump);   // USB and the PD engine stay served through the eight mask candidates
        n_ = link_ ? qr::encode_placed(code, temp, tn, lk::kMaxVersion)
                   : qr::encode_text_placed(k.frame.text, code, temp, kFrameMaxVersion);
        qr::set_poll(nullptr);
    }
    code_epoch_ = scratch::epoch();
    code_key_ = key;
    code_n_ = static_cast<std::uint8_t>(n_ > 0 && n_ < 256 ? n_ : 0);
    int text_h = 0;   // the caption's line in the centred block (0: the box alone is centred)
    if (n_ > 0) {
        look_ = qrview::look_for(qrview::version_of(n_));
        plan_ = qrview::plan_in(a, n_, 0, kMinModulePx, look_.quiet, look_.px);
        // the centred box leaves no line under it (versions 21, 22): the box and the caption centred as one block, when it fits
        if (plan_.px && qrview::caption_block_h(plan_.box, kTextH)) {
            const qrview::Plan up = qrview::plan_in(a, n_, kTextH, kMinModulePx, look_.quiet, look_.px);
            if (up.px) { plan_ = up; text_h = kTextH; }
        }
    }
    if (clear || busy_shown_ || plan_.px == 0 || n_ != drawn_n_) wipe();
    drawn_n_ = n_;
    if (plan_.px == 0) {
        qrview::draw_line_in(a, mid, K2_P("Code too big for the panel"));
        return;
    }
    const int y = qrview::draw_code_raw_in(a, code, n_, text_h, kMinModulePx, line, look_.quiet, look_.px);
    caption_shown_ = text_h != 0 || qrview::caption_fits(plan_.box, kTextH);
    if (!caption_shown_) return;

    char text[qrview::kCells + 1];
    qrview::draw_line_in(a, y, caption(text, link_ ? shown_caption() : title()));
}

std::string_view SharePage::shown_caption() const {
    const qrshare::records::LeftOut &l = r_.left_out();
    return l.any() ? left_caption(l.deep, l.steps) : link_caption(type());
}

// The line that names the code on show: `shown` with " i/n" for a part of the K2 data frames, "Scan i of n: <what>" for a part of
// a two-part link (`shown` is then its "Scan: <what>" caption), `shown` alone for one code. Cut at the panel's text cells.
const char *SharePage::caption(char (&text)[qrview::kCells + 1], std::string_view shown) const {
    char head[16];
    std::size_t hl = 0, tl = 0;
    char tail[12];
    if (link_ && link_parts() > 1) {
        hl = fmt::format(head, K2_P("Scan %u of %u: "), index_ + 1, link_parts());
        shown.remove_prefix(std::min(shown.size(), kScanPrefix.size()));
    } else if (!link_ && parts() > 1) {
        tl = fmt::format(tail, K2_P(" %u/%u"), index_ + 1, parts());
    }
    const std::size_t cells = std::min<std::size_t>(qrview::kCells, static_cast<std::size_t>(area().w / 6));
    const std::size_t sn = std::min(shown.size(), cells > hl + tl ? cells - hl - tl : 0);
    std::memcpy(text, head, hl);
    std::memcpy(text + hl, shown.data(), sn);
    std::memcpy(text + hl + sn, tail, tl);
    text[hl + sn + tl] = '\0';
    return text;
}

// The text view (Long OK): what the code is and how it reads, the camera hint a wide code needs, and the keys. Text only, so
// it builds no code; the lines never overlap anything because nothing else is on the panel.
void SharePage::paint_info() {
    ContentViewport::Pause unscaled;
    const qrview::Area a = area();
    painted_ = true;
    drawn_n_ = 0;   // the panel holds no code now: the next code paint wipes the text off first
    wipe();
    char text[qrview::kCells + 1];
    constexpr int kPitch = qrview::kLineH + 4;
    int y = 16;
    qrview::draw_line_in(a, y, link_ ? title().data() : caption(text, title()));   // title() is NUL terminated (ShareRecord::begin)
    y += kPitch;
    qrview::draw_line_in(a, y, link_ ? caption(text, shown_caption()) : K2_P("K2 data code"));
    y += kPitch;
    const qrshare::records::LeftOut &l = r_.left_out();
    if (l.any()) qrview::draw_line_in(a, 16 + 4 * kPitch, left_note(l.deep, l.steps, l.busy).data());   // a fixed row, under the hint's
    if (n_ > 0) {
        fmt::format(text, K2_P("QR version %d, %d px modules"), version(), look_.px);
        qrview::draw_line_in(a, y, text);
        y += kPitch;
        const std::string_view hint = hint_for(look_);
        if (!hint.empty()) qrview::draw_line_in(a, y, hint.data());
    }
    y = a.y + a.h - 2 * kPitch;
    if (codes() > 1) qrview::draw_line_in(a, y - kPitch, K2_P("+ or -: the other part"));
    if (has_link_form()) qrview::draw_line_in(a, y, link_ ? K2_P("OK: K2 data code") : K2_P("OK: link code"));
    qrview::draw_line_in(a, y + kPitch, K2_P("BACK or long OK: the code"));
}

void SharePage::draw_static() {
    if (lcd::get_erase()) {   // the outgoing page's erase replay: the background over what was drawn, nothing is built
        wipe();
        return;
    }
    if (info_) paint_info();
    else paint(true);
}

void SharePage::update(uint32_t now_ms) {
    if (lcd::get_erase()) return;
    if (!info_ && cycling_ && parts() > 1 && now_ms - shown_ms_ >= kCycleMs) show(index_ + 1, now_ms);
    if (painted_) return;
    if (info_) paint_info();
    else paint(false);
}

bool SharePage::on_event(Event e) {
    if (e.button == Button::Ok && e.press == Press::Long) {   // the text view and back
        if (parts() == 0 && !info_) return true;               // no code, nothing to describe
        info_ = !info_;
        painted_ = false;
        update(ctx_.now);
        return true;
    }
    if (e.press != Press::Short) return false;
    if (info_) {   // any key leaves the text view for the code; BACK is only that
        info_ = false;
        painted_ = false;
        if (e.button == Button::Back) {
            update(ctx_.now);
            return true;
        }
    }
    if (e.button == Button::Ok) {
        if (has_link_form()) {   // the link and the K2 data frame: the same record, two codes
            link_ = !link_;
            index_ = 0;
            painted_ = false;
        } else if (parts() > 1) {
            cycling_ = !cycling_;
            shown_ms_ = ctx_.now;
        }
    } else if (e.button == Button::Plus || e.button == Button::Minus) {
        if (codes() > 1) {
            cycling_ = false;   // a hand on the buttons: stay on the part chosen
            show(e.button == Button::Plus ? index_ + 1 : index_ + codes() - 1, ctx_.now);
        }
    } else {
        return false;   // BACK pops the page
    }
    update(ctx_.now);   // repaints when something changed (or when the text view was just left)
    return true;
}

Strip SharePage::labels() const {
    Strip l = base_labels();
    l[Button::Ok] = l[Button::Minus] = l[Button::Plus] = sl::None;
    if (has_link_form()) l[Button::Ok] = link_ ? sl::K2Data : sl::Link;   // names the code the press switches TO
    else if (parts() > 1) l[Button::Ok] = cycling_ ? sl::Hold : sl::Auto;
    if (codes() > 1) {
        l[Button::Minus] = sl::Prev;
        l[Button::Plus] = sl::Next;
    }
    return l;
}

}  // namespace k2
