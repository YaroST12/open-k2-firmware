// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The charger-test journal's stage: a run's /jr writes go to raw pre-erased sectors (the stage ring, flash::kStageBase) instead of
// the littlefs volume, so a run makes no erase and no littlefs commit; the volume gets them at idle (the drain). Pure logic over a
// ringlog::Ring and a k2::fs::Fs, host-tested by tests/test_journal_stage.cpp on a RAM flash that can lose power at any call.
//
// The ring holds whole-file and byte-patch records of the journal's own files (kStageFiles: the header, the five sections, the
// small records). Every record is absolute (a file's bytes, or bytes at offsets), so applying one twice changes nothing:
//   'R' RunStart  u32 run id                       a staged run begins (the log's name for it)
//   'F' File      u8 file, u8 flags (1 = removed), the whole file
//   'P' Patch     u8 file, u8 runs, u16 file size, then per run u16 offset, u16 length, the bytes (padded to even)
//   'D' Drained   (empty)                          everything before it is on the volume: ignored from here on
// A read is the merged view: the newest File of the file since the last Drained (else the volume's file), then every later Patch
// whose size matches, in order. A torn record (a power cut in its program) fails its CRC and is not applied, so a file reads as it
// was before that write or after it, as a littlefs replace would. A patch is the byte difference to the merged file before it
// (the section CRC is one of the bytes), made in the scratch arena; without the arena a write is a whole File.
//
// The drain (step()) writes each staged file's merged bytes to the volume, one file a call, then appends Drained and erases the
// sectors oldest first, one a call. Until Drained the ring is the truth, so a power cut anywhere in the drain loses nothing; after
// it the volume is. A ring short of room (low(): a long run) is drained inside the run the same way, and the rest of the run writes
// to the volume (Spent); an append that does not fit at all drains everything at once first (overflowed()).
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>

#include "k2/core/bss_zero.hpp"
#include "k2/core/fs.hpp"
#include "k2/core/ringlog.hpp"

namespace k2::charger_journal {

inline constexpr std::size_t kStageFiles = 11;
inline constexpr std::size_t kStageHeader = 0;            // /jr/h.rec: drained last
const char* stage_path(std::size_t file);
int stage_file(const char* path);                          // -1: not a staged file

class Staging {
public:
    enum class Mode : std::uint8_t {
        Off,       // not opened (no ring): every call goes to the volume
        Ready,     // nothing staged: writes go to the volume until begin()
        Staging,   // a run is staged: writes go to the ring
        Spent,     // drained (or voided): writes go to the volume; the sectors wait for their erase
    };
    enum class Step : std::uint8_t { Idle, Busy, Drained, Marked, Erased, Failed };
    static constexpr std::uint32_t kRecRun = 'R', kRecFile = 'F', kRecPatch = 'P', kRecDrained = 'D';
    static constexpr std::size_t kMaxImage = ringlog::kMaxPayload - 2;   // the largest file a File record holds
    static constexpr std::size_t kMaxRuns = 16;                          // more changed ranges than this: a whole File
    static constexpr std::uint32_t kLowWater = 1024;                     // room below this: drain inside the run
    static constexpr std::uint32_t kGrowSlack = 256;                     // a file may grow this much past the largest staged one

    Staging(ringlog::Ring& ring, fs::Fs& fs) : ring_(ring), fs_(fs) {}
    Staging(const Staging&) = delete;
    Staging& operator=(const Staging&) = delete;

    // After the ring's scan (boot): finds what is staged since the last Drained and sets the mode.
    struct Open {
        unsigned records = 0, files = 0, foreign = 0;   // staged records, files they touch, sectors not the stage's (erased at idle)
        std::uint32_t bytes = 0, run = 0;
    };
    Open open();
    Mode mode() const { return mode_; }
    bool staging() const { return mode_ == Mode::Staging; }
    // Every sector blank: a run can start staged.
    bool clean() const;
    // A new run: RunStart (the ring must be clean). False: the run writes to the volume; staged records still there are voided
    // first (Drained), so the volume's newer files are never shadowed by them.
    bool begin(std::uint32_t run_id);
    // A resumed run goes on staging: true while staging, or the ring is clean (a RunStart then).
    bool resume(std::uint32_t run_id);
    std::uint32_t run() const { return run_; }
    unsigned records() const { return records_; }
    std::uint32_t bytes() const { return bytes_; }
    std::uint32_t capacity() const { return ring_.sectors() * (ringlog::kSector - ringlog::kSectorHeader); }
    bool overflowed() const { return overflowed_; }   // the last run's appends ran out of room (drained at once, then the volume)
    bool undrained() const { return undrained_ != 0; }
    // Drain inside the run (one file a pump) once the room left may not hold the largest file staged so far plus kGrowSlack, or
    // kLowWater: the journal's next write then never meets a full ring (overflow() is the rare fallback).
    bool low() const { return staging() && !ring_.fits({low_water(), 0}); }
    std::uint32_t low_water() const {
        const std::uint32_t w = 2u + peak_ + kGrowSlack;
        return w < kLowWater ? kLowWater : w > ringlog::kMaxPayload ? ringlog::kMaxPayload : w;
    }

    // ---- the journal's file calls: staged while staging(), else the volume's
    fs::Err mkdir(const char* dir);
    fs::Err remove(const char* path);
    fs::Err write(const char* path, std::span<const std::uint8_t> data);
    fs::Err write_chunks(const char* path, std::size_t total, fs::Fs::Fill fill, void* ctx);
    // ---- merged reads: the ring over the volume
    fs::Err read_file(const char* path, std::span<std::uint8_t> out, std::size_t& n);
    fs::Err read_at(const char* path, std::uint32_t off, std::span<std::uint8_t> out, std::size_t& n);
    fs::Err size_of(const char* path, std::size_t& n);
    bool exists(const char* path);

    // One piece of maintenance, at most one flash write or erase: drain the next staged file, then mark the ring Drained, then
    // (erase) erase one sector. Idle: clean (or nothing more without erase). Busy: the scratch arena is taken, call again.
    // Failed: a file did not reach the volume (last_err()): the staged records are voided all the same (Drained) and the run
    // they held reads from the volume as far as it got.
    Step step(bool erase);
    fs::Err last_err() const { return last_err_; }
    unsigned drained_files() const { return drained_; }   // files written by the drain since the last Marked

private:
    struct View {
        bool exists = false;
        std::size_t size = 0;
    };
    // The merged file: its size and whether it exists; with `out`, the bytes from `off` (clipped to the size).
    View view(int file, std::uint32_t off, std::span<std::uint8_t> out);
    enum class Diff : std::uint8_t { Done, NoArena, NoRoom };
    Diff stage_diff(int file, std::size_t total, fs::Fs::Fill fill, void* ctx);
    bool stage_file_record(int file, bool removed, std::span<const std::uint8_t> data);
    bool append(std::uint8_t type, std::span<const std::uint8_t> head, std::span<const std::uint8_t> body);
    void noted(int file, std::uint32_t len, std::size_t size);
    bool start(std::uint32_t run_id);
    bool overflow();
    void void_records();
    Step drain_one();
    bool sweep_one();
    bool same_on_volume(const char* path, const std::uint8_t* img, std::size_t size);
    bool mark();

    ringlog::Ring& ring_;
    fs::Fs& fs_;
    Mode mode_ K2_BSS_INIT(Mode::Off);
    bool overflowed_ K2_BSS_INIT(false);
    bool armed_ K2_BSS_INIT(false);              // a RunStart since the last Drained: the drain also sweeps /jr
    std::uint16_t undrained_ K2_BSS_INIT(0);    // bit per file: staged bytes the volume does not have
    std::uint16_t drained_ K2_BSS_INIT(0);
    std::uint16_t peak_ K2_BSS_INIT(0);         // the largest file image staged in this run (sizes low())
    std::uint16_t records_ K2_BSS_INIT(0);
    std::uint32_t bytes_ K2_BSS_INIT(0);
    std::uint32_t run_ K2_BSS_INIT(0);
    std::uint32_t from_seq_ K2_BSS_INIT(0);      // records below this seq are drained (before the last Drained)
    fs::Err last_err_ K2_BSS_INIT(fs::Err::Ok);
};

}  // namespace k2::charger_journal
