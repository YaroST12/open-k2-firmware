#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
# Static analysis over the firmware sources (src/, include/; never third_party). Report only:
# it always exits 0 unless a tool itself fails to start, so it can run as a non-blocking step.
#
#   tools/static_check.sh [tidy|gcc|cppcheck|sanitize|all]     (default: all = tidy, gcc, cppcheck)
#
# Results land in build/static/: tidy.log, gcc.log (ARM g++ -fanalyzer + extra warnings, run in
# the open-k2-builder image), cppcheck.log (cppcheck installed into a throwaway container), and summary.txt with counts
# per tool. Needs build/gen (run `make docker-build` once first). Checks and suppressions: .clang-tidy, tools/cppcheck.supp.
#
# `sanitize` is the one mode that is also a default step of `make gate` (tools/gate.py step_sanitize): every host test
# built and run under sanitizers in the open-k2-builder image (as the host uid), once with g++ and once with clang, each
# in its own build directory (build/san-gcc, build/san-clang; incremental, so a warm run only rebuilds what changed) with
# its own log (build/static/sanitize-gcc.log, sanitize-clang.log). The sets:
#   g++    address, undefined, float-divide-by-zero, float-cast-overflow (leak detection is on)
#   clang  the same plus local-bounds and implicit-integer-sign-change (a negative value reaching an unsigned type).
#          Left out on purpose: unsigned-integer-overflow (the firmware wraps millisecond counters and hashes on
#          purpose: thousands of reports) and implicit-conversion's truncation checks (every narrow ++ and masked store
#          reports). third_party and system headers are exempt from sign-change through tools/sanitize_ignorelist.txt.
# Every check is fatal (-fno-sanitize-recover=all): a report aborts its test, which fails the gate.
set -u
root=$(cd "$(dirname "$0")/.." && pwd)
out="$root/build/static"
mkdir -p "$out"
what=${1:-all}
img=open-k2-builder:latest
inc=(-Iinclude -isystem third_party/tinyusb/src -DCFG_TUSB_MCU=OPT_MCU_AT32F403A_407
     -Ithird_party/lwip/src/include -Ithird_party/tinyusb/lib/networking -Ithird_party/littlefs
     -Ibuild/gen)

run_tidy() {
    python3 "$root/tools/gen_compdb.py" >/dev/null
    (cd "$root" && run-clang-tidy -p build -j "${K2_J:-4}" -quiet 'src/') >"$out/tidy.log" 2>&1
}

run_gcc() {
    local flags
    flags="-mcpu=cortex-m4 -mthumb -mfloat-abi=hard -mfpu=fpv4-sp-d16 -Os -std=c++23"
    flags+=" -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit -Wno-volatile"
    flags+=" -Wall -Wextra -Wshadow -Wconversion -Wnull-dereference -Wduplicated-cond -Wlogical-op"
    flags+=" -Wcast-align -fanalyzer ${inc[*]}"
    docker run --rm --init -v "$root":/workspace -w /workspace "$img" sh -c \
        "find src -name '*.cpp' | sort | xargs -P ${K2_J:-4} -I{} sh -c 'arm-none-eabi-g++ $flags -c {} -o /dev/null 2>&1'" \
        >"$out/gcc.log" 2>&1
}

run_cppcheck() {
    docker run --rm --init -v "$root":/workspace -w /workspace "$img" sh -c \
        "(apt-get update -qq && apt-get install -y -qq cppcheck) >/dev/null 2>&1;
         cppcheck --enable=all --std=c++20 --language=c++ -j ${K2_J:-4} --inline-suppr \
           --suppressions-list=tools/cppcheck.supp --template='{file}:{line}: {severity}: {message} [{id}]' \
           -Iinclude -D__GNUC__ -DCFG_TUSB_MCU=OPT_MCU_AT32F403A_407 src include/k2 2>&1" \
        >"$out/cppcheck.log" 2>&1
}

# One sanitizer pass: $1 = name (build dir and log), $2 = C++ compiler command, $3 = C compiler command, $4 = flags,
# $5 = the K2_<FLAG>=1 host pass it runs. The plain host pass (make test-host) has these flags off, as in the shipping image, so
# the tests that need one run here and take no object directory of their own (FLAG_PASSES in tools/gate.py).
sanitize_pass() {
    local flags="$4 -fno-sanitize-recover=all -fno-omit-frame-pointer"
    # The Makefile's own flag stamp (HOST_STAMP) does not see a new compiler image: stamp that too, and start clean on a change.
    local dir="$root/build/san-$1" stamp
    # $5 changes struct layouts: it is part of the stamp, so a flip starts clean.
    stamp="$2 $3 $flags $5 $(docker image inspect -f '{{.Id}}' "$img" 2>/dev/null)"
    [ "$(cat "$dir/.stamp" 2>/dev/null)" = "$stamp" ] || rm -rf "$dir"
    mkdir -p "$dir" && printf '%s' "$stamp" >"$dir/.stamp"
    # --init so the container stops with this script (see the trap below); timeout: the whole pass's hang guard, which also
    # ends a container whose docker client was SIGKILLed (no signal reaches it then).
    docker run --rm --init --name "k2-san-$1-$$" --user "$(id -u):$(id -g)" -e UBSAN_OPTIONS=print_stacktrace=1 \
        -v "$root":/workspace -w /workspace "$img" \
        timeout -k 30 "${K2_SAN_TIMEOUT:-3600}" make -k -j"${K2_J:-4}" test-run "HOST_$5" HOST_UBSAN=0 HOST_DIR="build/san-$1" HOST_CXX="$2 $flags" HOST_CC="$3 $flags" \
        >"$out/sanitize-$1.log" 2>&1
    local rc=$?
    # The closing line the gate reads: an incremental run re-runs only the changed tests, so the log alone cannot say that
    # the whole suite passed; the per-test stamps (one per passed binary) can.
    echo "[sanitize] $1: docker exit $rc, $(find "$dir/run" -name '*.ok' 2>/dev/null | wc -l) tests passed" >>"$out/sanitize-$1.log"
}

# Stopping this script (the gate cancelled, a shell timeout) stops both sanitizer containers too; docker kill reaches a
# container even when its client was already gone.
stop_sanitize() {
    trap - INT TERM HUP
    docker kill "k2-san-gcc-$$" "k2-san-clang-$$" >/dev/null 2>&1
    kill $(jobs -p) 2>/dev/null
    exit 130
}

run_sanitize() {
    trap stop_sanitize INT TERM HUP
    local base="-fsanitize=address,undefined,float-divide-by-zero,float-cast-overflow"
    sanitize_pass gcc g++ gcc "$base" K2_SPECROWS=1 &
    sanitize_pass clang clang++ clang \
        "$base,local-bounds,implicit-integer-sign-change -fsanitize-ignorelist=tools/sanitize_ignorelist.txt" K2_OPPO_PROBE=1 &
    wait
}

run_sanitize_one() {
    trap stop_sanitize INT TERM HUP
    local base="-fsanitize=address,undefined,float-divide-by-zero,float-cast-overflow"
    if [ "$1" = "gcc" ]; then
        sanitize_pass gcc g++ gcc "$base" K2_SPECROWS=1
    else
        sanitize_pass clang clang++ clang \
            "$base,local-bounds,implicit-integer-sign-change -fsanitize-ignorelist=tools/sanitize_ignorelist.txt" K2_OPPO_PROBE=1
    fi
}

case "$what" in
    tidy) run_tidy ;;
    gcc) run_gcc ;;
    cppcheck) run_cppcheck ;;
    sanitize) run_sanitize ;;
    sanitize-clang) run_sanitize_one clang ;;
    sanitize-gcc) run_sanitize_one gcc ;;
    all) run_tidy & run_gcc & run_cppcheck & wait ;;
    *) echo "usage: $0 [tidy|gcc|cppcheck|sanitize|sanitize-clang|sanitize-gcc|all]" >&2; exit 2 ;;
esac

{
    for f in tidy gcc cppcheck; do
        [ -f "$out/$f.log" ] || continue
        printf '%-9s %5d warnings\n' "$f" "$(grep -cE ': (warning|error|style|performance|portability):' "$out/$f.log")"
        grep -oE '\[[-A-Za-z0-9.=,]+\]$' "$out/$f.log" | sort | uniq -c | sort -rn | head -15 | sed 's/^/          /'
    done
    for f in gcc clang; do
        [ -f "$out/sanitize-$f.log" ] || continue
        printf '%-9s %5d reports outside third_party, %d failed tests\n' "sanitize-$f" \
            "$(grep -E 'runtime error|AddressSanitizer' "$out/sanitize-$f.log" | grep -vc third_party)" \
            "$(grep -c '^make: \*\*\*' "$out/sanitize-$f.log")"
    done
} | tee "$out/summary.txt"
exit 0
