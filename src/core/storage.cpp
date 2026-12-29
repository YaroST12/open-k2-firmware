// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/core/log.hpp"
#include "k2/core/storage.hpp"

#include <algorithm>
#include <array>
#include <cstring>

#include "k2/pd/emrec.hpp"
#include "k2/core/scratch.hpp"
#include "k2/drivers/flash_map.hpp"   // compile-time check that the flash regions do not overlap
#include "k2/drivers/flash.hpp"
#include "k2/drivers/fs_flash.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/drivers/usb.hpp"
#include "k2/core/strpack.hpp"
#include "k2/core/change_events.hpp"
#include "k2/core/held.hpp"
#if K2_TWIN
#include "k2/twin/twin_hw.hpp"
#endif

namespace k2::storage {
namespace {
store::RealHw g_hw;
std::uint32_t g_gen = 0;
void bump(std::uint8_t what) {   // a write the library pages show: the generation and the host's change event
    g_gen++;
    events::mark(what);
}

// Every cable save ends here: the log lines and the change event for a write.
[[gnu::noinline]] emlib::Result saved(const emlib::Result r) {
    K2LOG("[STORE] lib-save -> %s #%u%s\n", emlib::err_name(r.err), static_cast<unsigned>(r.seq),
          r.existed ? K2_P(" (already saved)") : r.updated ? K2_P(" (full read added)") : "");
    if (r.dropped != 0)
        K2LOG("[STORE] lib-save: %u of the cable's answers did not fit and were left out\n", static_cast<unsigned>(r.dropped));
    if (r.err == emlib::Err::Ok && !r.existed) bump(events::kCables);
    return r;
}

Result finish(const char* what, store::Err e, unsigned slot = 0) {
    K2LOG("[STORE] %s -> %s slot=%u bank=%u\n", what, store::err_name(e), slot, static_cast<unsigned>(flash::store_bank()));
    if (e == store::Err::Ok) bump(events::kCables);
    return {e, slot};
}

// The log snapshot: the newest kLogKeep bytes of the log ring in /log.txt. Only its length is kept in RAM.
constexpr std::size_t kLogKeep = 512;
constexpr const char* kLogPath = "/log.txt"; // k2-plain: fs path
std::size_t g_log_len = 0;
bool g_log_loaded = false;

void load_log() {
    if (g_log_loaded) return;
    g_log_loaded = true;
    g_log_len = 0;
    std::size_t n = 0;
    if (fs::instance().size_of(kLogPath, n) == fs::Err::Ok && n <= kLogKeep) g_log_len = n;
}
}  // namespace

store::Info info() {
    store::Info i = store::Store<store::RealHw>(g_hw).load();
    i.log_len = static_cast<std::uint32_t>(saved_log_len());
    return i;
}

store::Brief brief() {
    store::Brief b = store::Store<store::RealHw>(g_hw).brief();
    b.log_len = static_cast<std::uint32_t>(saved_log_len());
    return b;
}

std::size_t saved_log_len() {
    load_log();
    return g_log_len;
}

std::size_t read_log(std::uint32_t off, std::span<std::uint8_t> out) {
    std::size_t n = 0;
    return fs::instance().read_at(kLogPath, off, out, n) == fs::Err::Ok ? n : 0;
}

Result save_emarker() {
    const emlib::Result r = lib_save_current();
    store::Err e = store::Err::Ok;
    switch (r.err) {
    case emlib::Err::Ok: break;
    case emlib::Err::Full: e = store::Err::Full; break;
    case emlib::Err::Invalid: e = kNoEmarker; break;
    default: e = store::Err::FlashProgram; break;
    }
    return {e, r.seq & 0xFFu, r.dropped != 0};
}

Result save_log() {
    const auto text = usb::log_view();
    std::size_t total = text[0].size() + text[1].size();
    std::size_t skip = total > kLogKeep ? total - kLogKeep : 0;       // keep the newest text
    // Staged in the scratch arena: no RAM is kept for the text.
    const scratch::Lease lease(K2_R("storage.save_log"));
    auto& stage = scratch::as<std::array<char, kLogKeep>>();
    std::size_t n = 0;
    for (const auto part : text) {
        const std::size_t cut = std::min(skip, part.size());
        skip -= cut;
        std::memcpy(stage.data() + n, part.data() + cut, part.size() - cut);
        n += part.size() - cut;
    }
    const fs::Err e = n ? fs::instance().write_file(kLogPath, {reinterpret_cast<const std::uint8_t*>(stage.data()), n})
                        : fs::instance().remove(kLogPath);
    const bool ok = e == fs::Err::Ok || e == fs::Err::NotFound;
    g_log_loaded = ok;
    g_log_len = ok ? n : 0;
    return finish(K2_P("save-log"), ok ? store::Err::Ok : e == fs::Err::NoSpace ? store::Err::Full : store::Err::FlashProgram);
}

emlib::Result lib_save(const emrec::Record& rec, const emk_quirk::Quirks& quirks) {
    return saved(emlib::Library(fs::instance()).save(rec, quirks));
}

emlib::Result lib_save_current() {
    const pd::Emarker& em = fusb302::emarker();
    if (!em.valid || em.num_vdos < 5 || (em.spec_rev != 1 && em.spec_rev != 2)) {
        emlib::Result r;
        r.err = emlib::Err::Invalid;
        return r;
    }
    const emlib::Result r = emlib::Library(fs::instance()).save_read(emrec::make({em.raw_vdos.data(), 5}, em.spec_rev), held::cable_full_of(em));
    return saved(r);
}

[[gnu::noinline]] std::uint16_t lib_find_current() {
    const pd::Emarker& em = fusb302::emarker();
    if (!em.valid || em.num_vdos < 5 || (em.spec_rev != 1 && em.spec_rev != 2) || scratch::held()) return 0;
    const emrec::Record rec = emrec::make({em.raw_vdos.data(), 5}, em.spec_rev);
    emlib::Library lib(fs::instance());
    std::array<std::uint16_t, emlib::kCapacity> seqs{};
    const unsigned n = lib.list(seqs);
    emlib::Entry e;
    for (unsigned i = 0; i < n; ++i) {
        if (lib.get(seqs[i], e) && std::memcmp(e.rec.data() + 0x14, rec.data() + 0x14, 0x41 - 0x14) == 0)
            return seqs[i];
    }
    return 0;
}

bool volume_full() { return !fs::instance().keeps_floor(); }

unsigned lib_list(std::span<std::uint16_t> out) { return emlib::Library(fs::instance()).list(out); }

bool lib_get(std::uint16_t seq, emlib::Entry& out) { return emlib::Library(fs::instance()).get(seq, out); }

bool lib_get(std::uint16_t seq, emlib::Entry& out, emk_quirk::Quirks& quirks) {
    return emlib::Library(fs::instance()).get(seq, out, quirks);
}

std::size_t lib_record(std::uint16_t seq, std::size_t off, std::span<std::uint8_t> out, std::size_t& total) {
    return emlib::Library(fs::instance()).record(seq, off, out, total);
}

emlib::Err lib_remove(std::uint16_t seq) {
    const emlib::Err e = emlib::Library(fs::instance()).remove(seq);
    K2LOG("[STORE] lib-remove #%u -> %s\n", static_cast<unsigned>(seq), emlib::err_name(e));
    if (e == emlib::Err::Ok) bump(events::kCables);
    return e;
}

emlib::Err lib_rename(std::uint16_t seq, std::string_view name) {
    const emlib::Err e = emlib::Library(fs::instance()).rename(seq, name);
    K2LOG("[STORE] lib-rename #%u -> %s\n", static_cast<unsigned>(seq), emlib::err_name(e));
    if (e == emlib::Err::Ok) bump(events::kCables);
    return e;
}

#if K2_TWIN
unsigned twin_list(std::span<std::uint8_t> out) { return twin::Library(fs::instance()).list(out); }

bool twin_get(std::uint8_t seq, twin::Twin& out) { return twin::Library(fs::instance()).get(seq, out); }

std::uint8_t twin_find(std::uint16_t vid, std::uint16_t pid) {
    if (scratch::held()) return 0;
    return twin::Library(fs::instance()).find(vid, pid);
}

// Another twin, or none, has this number now: a live verdict was about the old one.
static void twin_changed(std::uint8_t seq) {
    twin_hw::live_forget(seq);
    bump(events::kTwins);
}

twin::Result twin_save(const twin::Twin& in) {
    const twin::Result r = twin::Library(fs::instance()).save(in);
    K2LOG("[STORE] twin-save -> %s #%u%s\n", twin::err_name(r.err), static_cast<unsigned>(r.seq),
          r.unchanged ? K2_P(" (unchanged)") : r.existed ? K2_P(" (updated)") : "");
    if (r.err == twin::Err::Ok && !r.unchanged) twin_changed(r.seq);
    return r;
}

#if K2_TWIN_IMPORT
twin::Result twin_import(const twin::Twin& in, std::uint8_t slot) {
    const twin::Result r = twin::Library(fs::instance()).import_twin(in, slot);
    K2LOG("[STORE] twin-import -> %s #%u%s\n", twin::err_name(r.err), static_cast<unsigned>(r.seq), r.existed ? K2_P(" (replaced)") : "");
    if (r.err == twin::Err::Ok) twin_changed(r.seq);
    return r;
}
#endif

twin::Err twin_remove(std::uint8_t seq) {
    const twin::Err e = twin::Library(fs::instance()).remove(seq);
    K2LOG("[STORE] twin-remove #%u -> %s\n", static_cast<unsigned>(seq), twin::err_name(e));
    if (e == twin::Err::Ok) twin_changed(seq);
    return e;
}

twin::Err twin_rename(std::uint8_t seq, std::string_view name) {
    const twin::Err e = twin::Library(fs::instance()).rename(seq, name);
    K2LOG("[STORE] twin-rename #%u -> %s\n", static_cast<unsigned>(seq), twin::err_name(e));
    if (e == twin::Err::Ok) bump(events::kTwins);
    return e;
}
#endif

std::uint8_t bank() { return flash::store_bank(); }
std::uint32_t generation() { return g_gen; }

}  // namespace k2::storage
