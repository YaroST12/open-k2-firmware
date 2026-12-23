// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Block device of the file system on the real flash (see include/k2/drivers/fs_flash.hpp).
#include "k2/core/hot.h"
#include "k2/core/log.hpp"
#include "k2/core/paint_meter.hpp"
#include "k2/core/pc_prof.hpp"
#include "k2/drivers/fs_flash.hpp"

#include <cstring>

#include "k2/chargertest/report_card_hw.hpp"
#include "k2/core/bbstore.hpp"
#include "k2/drivers/dpdm.hpp"
#include "k2/drivers/flash.hpp"
#include "k2/drivers/systick.hpp"
#include "k2/core/packstore.hpp"
#include "k2/pd/emlib.hpp"
#include "k2/twin/library.hpp"
#include "k2/core/scratch.hpp"
#include "k2/drivers/usb.hpp"
#include "k2/core/strpack.hpp"

namespace k2::fs {

static_assert(kFlashBlocks * kBlockSize == flash::kFsEnd - flash::kFsBase, "the volume is exactly the file system range");
static_assert(kBlockSize == flash::kSectorSize, "one block is one flash sector (flash::fs_block_addr)");

namespace {

int status_to_io(flash::Status st) {
    if (st == flash::Status::Ok) return 0;
    return st == flash::Status::VerifyFailed ? kIoCorrupt : kIoFail;   // corrupt: littlefs relocates the block
}

#ifdef __arm__
#define K2_FS_OV
#else
#define K2_FS_OV override
#endif

class FlashDevice final : public BlockDevice {
public:
    int read(std::uint32_t block, std::uint32_t off, void* buf, std::uint32_t n) K2_FS_OV {   // unused: mapped()
        if (block >= kFlashBlocks || off + n > kBlockSize) return kIoFail;
        std::memcpy(buf, flash::store_view(addr(block) + off), n);
        k2_lfs_read_bytes += n;
        return 0;
    }
    int prog(std::uint32_t block, std::uint32_t off, const void* buf, std::uint32_t n) K2_FS_OV {
        if (block >= kFlashBlocks || off + n > kBlockSize) return kIoFail;
        const std::uint32_t t0 = dpdm::cycles();
        const int rc = status_to_io(flash::store_program(addr(block) + off, {static_cast<const std::uint8_t*>(buf), n}));
        paint::meter.add_fs(dpdm::cycles() - t0);   // time inside the flash write (the main loop waits for it)
        return rc;
    }
    const std::uint8_t* mapped() K2_FS_OV { return flash::store_view(addr(0)); }
    int erase(std::uint32_t block) K2_FS_OV {
        if (block >= kFlashBlocks) return kIoFail;
        const std::uint32_t t0 = dpdm::cycles();
        const int rc = status_to_io(flash::store_erase(addr(block)));
        paint::meter.add_fs(dpdm::cycles() - t0);
        return rc;
    }

private:
    static std::uint32_t addr(std::uint32_t block) { return flash::fs_block_addr(block); }
};

class FlashIo final : public ringlog::Io {
public:
    const std::uint8_t* view(std::uint32_t a) K2_FS_OV { return flash::store_view(a); }
    bool program(std::uint32_t a, std::span<const std::uint8_t> d) K2_FS_OV {
        const std::uint32_t t0 = dpdm::cycles();
        const bool ok = flash::store_program(a, d) == flash::Status::Ok;
        paint::meter.add_fs(dpdm::cycles() - t0);
        return ok;
    }
    bool erase_sector(std::uint32_t a) K2_FS_OV {
        const std::uint32_t t0 = dpdm::cycles();
        const bool ok = flash::store_erase(a) == flash::Status::Ok;
        paint::meter.add_fs(dpdm::cycles() - t0);
        return ok;
    }
};

#ifdef __arm__
int dev_read(std::uint32_t block, std::uint32_t off, void* buf, std::uint32_t n) { return FlashDevice{}.read(block, off, buf, n); }
int dev_prog(std::uint32_t block, std::uint32_t off, const void* buf, std::uint32_t n) { return FlashDevice{}.prog(block, off, buf, n); }
int dev_erase(std::uint32_t block) { return FlashDevice{}.erase(block); }
const std::uint8_t* dev_mapped() { return FlashDevice{}.mapped(); }
const std::uint8_t* io_view(std::uint32_t a) { return FlashIo{}.view(a); }
bool io_prog(std::uint32_t a, std::span<const std::uint8_t> d) { return FlashIo{}.program(a, d); }
bool io_erase(std::uint32_t a) { return FlashIo{}.erase_sector(a); }
}  // namespace
int BlockDevice::read(std::uint32_t block, std::uint32_t off, void* buf, std::uint32_t n) { return dev_read(block, off, buf, n); }
int BlockDevice::prog(std::uint32_t block, std::uint32_t off, const void* buf, std::uint32_t n) { return dev_prog(block, off, buf, n); }
int BlockDevice::erase(std::uint32_t block) { return dev_erase(block); }
const std::uint8_t* BlockDevice::mapped() { return dev_mapped(); }
}  // namespace k2::fs
namespace k2::ringlog {
const std::uint8_t* Io::view(std::uint32_t a) { return fs::io_view(a); }
bool Io::program(std::uint32_t a, std::span<const std::uint8_t> d) { return fs::io_prog(a, d); }
bool Io::erase_sector(std::uint32_t a) { return fs::io_erase(a); }
}  // namespace k2::ringlog
namespace k2::fs {
namespace {
#endif

FlashDevice g_dev;
Fs g_fs(g_dev, kFlashBlocks);
bool g_formatted = false;
FlashIo g_io;
ringlog::RingN<flash::kBbRingSectors> g_bb(g_io, flash::kBbRingBase, bbstore::kRingKind);
ringlog::RingN<flash::kStageSectors> g_stage(g_io, flash::kStageBase, flash::kStageKind);
bool g_rings = false;
Storage g_storage;

void init_rings() {
    if (g_rings || !g_fs.ready()) return;
    g_bb.scan();
    g_stage.scan();
    g_rings = true;
    g_storage = {Rings::On, 0};
    K2LOG("[RING] debug ring: live=%u blank=%u dirty=%u", g_bb.live(), g_bb.blank(), g_bb.dirty());
}

}  // namespace

Fs& instance() { return g_fs; }
bool formatted_at_boot() { return g_formatted; }
ringlog::Ring& bb_ring() { return g_bb; }
ringlog::Ring& stage_ring() { return g_stage; }
bool rings_ready() { return g_rings; }

Err init(bool& formatted) {
    formatted = false;
    const Err e = g_fs.mount_or_format(formatted);
    g_formatted = formatted;
    if (e == Err::Ok) {
        g_fs.clean_tmp("/");
        K2LOG("[FS] mounted%s blocks=%u used=%u", formatted ? K2_P(" (formatted)") : "", unsigned(g_fs.block_count()), unsigned(g_fs.used_blocks()));
        if (formatted) K2LOG("[FS] new volume of %u blocks from 0x%08X formatted; the old volume (if any) is gone", unsigned(g_fs.block_count()),
                             unsigned(flash::kFsBase));
    } else {
        K2LOG("[FS] mount failed: %s", err_name(e));
    }
    return e;
}

Storage storage() { return g_storage; }

namespace {
// The save clock: millis() plus what masked erases hid from SysTick (flash::lost_ms), so a save's ms count its erases.
std::uint32_t ms_clock() { return systick::millis() + flash::lost_ms(); }
// A save's time split on the core cycle counter, over its timed calls (a stepped save: one a main-loop pass): flash = store erases
// and programs, read = copies out of the volume, crc = littlefs's CRC, walk = used-blocks tree walks (their reads and CRC are in
// read and crc too), other = the rest of busy (littlefs and packstore CPU). worst: the slowest call's own split.
struct Split {
    std::uint32_t cyc, flash_us, read_cyc, read_bytes, crc_cyc, crc_bytes, walk_cyc, walks;
};
struct SaveSplit {
    Split at, sum, worst;   // at: the reading at the call's start; sum, worst: the save's calls so far (kept after Done for Saved)
    std::uint16_t calls;
    bool done;              // the next Begin starts a new save
} g_split;

Split split_now() {
    const IoCount io = io_count();
    return {dpdm::cycles(), flash::busy_us(), io.read_cyc, io.read_bytes, io.crc_cyc, io.crc_bytes, io.walk_cyc, io.walks};
}

void split_call(packstore::Edge e) {
    SaveSplit& s = g_split;
    if (e == packstore::Edge::Begin) {
        if (s.done) s = {};
        s.at = split_now();
        pcprof::open(pcprof::Kind::Store);
        return;
    }
    const Split n = split_now(), a = s.at;
    pcprof::close();
    const Split d{n.cyc - a.cyc, n.flash_us - a.flash_us, n.read_cyc - a.read_cyc, n.read_bytes - a.read_bytes,
                  n.crc_cyc - a.crc_cyc, n.crc_bytes - a.crc_bytes, n.walk_cyc - a.walk_cyc, n.walks - a.walks};
    s.sum = {s.sum.cyc + d.cyc, s.sum.flash_us + d.flash_us, s.sum.read_cyc + d.read_cyc, s.sum.read_bytes + d.read_bytes,
             s.sum.crc_cyc + d.crc_cyc, s.sum.crc_bytes + d.crc_bytes, s.sum.walk_cyc + d.walk_cyc, s.sum.walks + d.walks};
    if (d.cyc >= s.worst.cyc) s.worst = d;
    ++s.calls;
    s.done = e == packstore::Edge::Done;
}

void log_split(const char* tag, const char* what, const Split& p, unsigned calls) {
    constexpr std::uint32_t per_ms = systick::kReload;   // dpdm::cycles() are nominal
    const std::uint32_t busy = p.cyc / per_ms, flash_ms = p.flash_us / 1000u, read = p.read_cyc / per_ms, crc = p.crc_cyc / per_ms;
    const std::uint32_t known = flash_ms + read + crc;
    K2LOG("[FS] write %s %s: calls=%u busy=%ums flash=%ums read=%ums/%uB crc=%ums/%uB walk=%ums/%u other=%ums", tag, what, calls,
          unsigned(busy), unsigned(flash_ms), unsigned(read), unsigned(p.read_bytes), unsigned(crc), unsigned(p.crc_bytes),
          unsigned(p.walk_cyc / per_ms), unsigned(p.walks), unsigned(busy > known ? busy - known : 0));
}

void log_save(const char* tag, const packstore::Cost& c) {
    K2LOG("[FS] write %s %u ms erases=%u bytes=%u", tag, unsigned(c.ms), unsigned(c.erases), unsigned(c.bytes));
    log_split(tag, K2_P("split"), g_split.sum, g_split.calls);
    if (g_split.calls > 1) log_split(tag, K2_P("worst"), g_split.worst, 1);
}
}  // namespace

void open_stores() {
    packstore::set_hooks(ms_clock, log_save, split_call);
    if (!g_fs.ready()) return;
    const emlib::Library::Moved m = emlib::Library(g_fs).migrate();
    if (m.files != 0 || m.err != packstore::Err::Ok)
        K2LOG("[FS] packed %u cable files: %s", m.files, packstore::err_name(m.err));
    const twin::Library::Moved tm = twin::Library(g_fs).migrate();
    if (tm.files != 0 || tm.err != packstore::Err::Ok)
        K2LOG("[FS] packed %u twin files: %s", tm.files, packstore::err_name(tm.err));
    report_card::hw::open(true);
    init_rings();
}

// Out of line, like scrub(): the store objects live on this frame, not on the remote dispatcher's, which a page change sits on.
[[gnu::noinline]] fsmaint::Check check() {
    report_card::hw::abandon();   // a stepped card write is not a damaged file (its .tmp); its owner starts it again
    const scratch::Lease lease(K2_R("fs.check"));
    const std::span<std::uint8_t> work(scratch::arena(), packstore::kWork);
    const fsmaint::Check c = fsmaint::check(g_fs, report_card::hw::store().db(), emlib::Library(g_fs).db(), work);
    K2LOG("[FS] check: ok=%u used=%u/%u floor=%u cards=%u/%u bad=%u cables=%u/%u bad=%u", c.ok, c.used, c.total, c.floor_ok,
          c.card.records, c.card.files, c.card.bad, c.emk.records, c.emk.files, c.emk.bad);
    return c;
}

[[gnu::noinline]] fsmaint::Scrub scrub() {
    report_card::hw::abandon();   // the repack moves the files a stepped card write stands on; its owner starts it again
    const scratch::Lease lease(K2_R("fs.scrub"));
    const std::span<std::uint8_t> work(scratch::arena(), packstore::kWork);
    emlib::Library lib(g_fs);
    twin::Library tlib(g_fs);
    const fsmaint::Scrub s = fsmaint::scrub(g_fs, report_card::hw::store().db(), lib.db(), work, &tlib.db());
    report_card::hw::store().invalidate();   // the card index points into files the repack moved
    K2LOG("[FS] scrub: ok=%u erased=%u merged=%u dups=%u tmps=%u used=%u/%u", s.ok, s.erased, s.merged, s.dups, s.tmps, s.used,
          s.total);
    return s;
}

namespace {
struct PreErase {
    std::uint32_t ready_version = 0;   // g_fs.version() when the target was last reached (valid with `ready`)
    std::uint32_t last_ms = 0;         // the last pre-erase (one per kPreEraseGapMs)
    bool ready = false;
};
constinit PreErase g_pre{};
}  // namespace

bool pre_erase_poll(std::uint32_t now_ms) {
    if (!g_fs.ready() || g_fs.in_flight()) return false;
    if (g_pre.ready && g_pre.ready_version == g_fs.version()) return false;   // nothing written since: no walk
    if (now_ms - g_pre.last_ms < kPreEraseGapMs) return false;
    const Err e = g_fs.pre_erase_step(kPreEraseAhead);
    if (e == Err::Again) {
        g_pre.ready = false;
        g_pre.last_ms = now_ms;
        return true;
    }
    if (e == Err::Ok) {
        if (!g_pre.ready)
            K2LOG("[FS] pre-erase ready=%u erased=%u skipped=%u", unsigned(g_fs.blank_marked()), unsigned(g_fs.pre_erases()),
                  unsigned(g_fs.erases_skipped()));
        g_pre.ready = true;
        g_pre.ready_version = g_fs.version();
        return false;
    }
    g_pre.last_ms = now_ms;   // NotReady / Invalid / an error: try again later, never every pass
    return false;
}

Bench flash_bench(bool words) {
    Bench b;
    if (!g_rings || !g_fs.ready()) { b.err = BenchErr::NotReady; return b; }
    if (g_fs.in_flight() || scratch::held()) { b.err = BenchErr::Busy; return b; }
    unsigned i = 0;
    while (i < g_bb.sectors() && g_bb.state(i) != ringlog::Sec::Blank) ++i;
    if (i >= g_bb.sectors()) { b.err = BenchErr::NoSector; return b; }
    const std::uint32_t addr = g_bb.sector_addr(i);
    if (!flash::bench_sector(addr)) { b.err = BenchErr::NoSector; return b; }
    b.sector = static_cast<std::uint8_t>(i);
    constexpr std::uint32_t per_us = systick::kSysclkHz / 1'000'000u;
    constexpr unsigned kBytes = 512;
    static_assert(kBytes <= scratch::kSize);
    const scratch::Lease lease(K2_R("flash.bench"));   // the pattern: off the stack (the remote path is deep)
    std::uint8_t* const buf = scratch::arena();
    for (unsigned k = 0; k < kBytes; ++k) buf[k] = static_cast<std::uint8_t>(0xA5 ^ k ^ (k >> 8));
    std::uint32_t c0 = dpdm::cycles();
    if (words) {
        const std::span<const std::uint32_t> w(reinterpret_cast<const std::uint32_t*>(buf), kBytes / 4);   // the arena is aligned
        b.flash = flash::bench_program_words(addr, w, b.bad);
        b.units = static_cast<std::uint16_t>(w.size());
    } else {
        b.flash = flash::store_program(addr, {buf, kBytes});
        b.units = static_cast<std::uint16_t>(kBytes / 2);
    }
    b.prog_us = (dpdm::cycles() - c0) / per_us;
    if (b.flash != flash::Status::Ok) b.err = BenchErr::Program;   // the sector is erased back below all the same
    const std::uint32_t lost0 = flash::stats().lost_ms;
    c0 = dpdm::cycles();
    const bool erased = g_bb.erase(addr);
    b.erase_us = (dpdm::cycles() - c0) / per_us;
    b.lost_ms = flash::stats().lost_ms - lost0;
    b.wait_spins = flash::last_wait_spins();
    if (!erased && b.err == BenchErr::Ok) b.err = BenchErr::Erase;
    K2LOG("[FLASH] bench %s sector=%u err=%u st=%u prog=%u us units=%u bad=%u erase=%u us spins=%u (SysTick missed %u ms)", words ? K2_P("words") : K2_P("half"),
          unsigned(i), unsigned(b.err), unsigned(b.flash), unsigned(b.prog_us), unsigned(b.units), unsigned(b.bad),
          unsigned(b.erase_us), unsigned(b.wait_spins), unsigned(b.lost_ms));
    return b;
}


IoCount io_count() { return {0, k2_lfs_read_bytes, k2_lfs_crc_cyc, k2_lfs_crc_bytes, k2_lfs_walk_cyc, k2_lfs_walks}; }

}  // namespace k2::fs
