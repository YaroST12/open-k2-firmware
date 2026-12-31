# Coding standards

Updated 2026-12-13: prose pass.

Short rules for everyone who writes code in this repository. Design and module map: `docs/architecture/ARCHITECTURE.md`. Feature
status: `docs/ROADMAP.md`.

1. **Self-contained drivers.** One header plus one .cpp per driver, in its own `k2::` namespace. A driver owns its pins,
   registers, clocks, DMA and IRQ setup and exposes a small init/poll/read API. Other code uses only that API, and reaching into
   another driver's registers or globals is a bug. A module keeps its mutable state in one zero-initialised `constinit` struct
   (`st.x`) and avoids loose file-scope globals: the code is smaller and faster (one base register), and new state is a new member.
   Protocol and calculation logic is pure code over buffers and values.
2. **C++23 bare metal.** Flags `-std=c++23 -fno-exceptions -fno-rtti -fno-threadsafe-statics -fno-use-cxa-atexit`. No
   `new`/`delete`, no heap, no `<vector>`, `<string>`, `<iostream>`, `<format>`, `std::function`. Registers through
   `constexpr` addresses. ISRs, the vector table and meta objects keep `extern "C"` plus their `section`/`used` attributes.
   `make gate` fails on `malloc`, `operator new` or `__cxa_` in the map. Never touch SRAM above the mapped 96 KB.
3. **Unique command ids.** Remote command ids live in `include/k2/core/remote_proto.hpp`, `tools/k2_remote.py` and
   `tools/web/k2proto.js`. Take the next free id inside the subsystem range declared in `remote_proto.hpp` (core 0x01-0x1F, debug 0x20, system 0x30, pd 0x40, tools 0x50, storage 0x60, black box 0x70) and mirror it in all three. `make gate`
   (`tools/check_cmd_ids.py`) fails on a collision, a name/id mismatch or an id outside every range.
4. **Additive edits to shared files.** `src/ui/ui_pages.cpp`, the remote dispatcher, `k2_remote.py`, `k2proto.js`, `Makefile`:
   add new entries, do not reorder, rename or reformat existing ones. Keeps parallel branches mergeable.
5. **Tests first for pure logic.** Decoders, parsers, formatters and state machines get a host test under `tests/` before
   the change (`make test`: C++, Python, node). Hardware-facing code is verified on the device.
6. **`make gate-quick` once per batch of finished branches, before it reaches `main`, a K2 or a push; `make gate` about once per
   version bump.** Run the tests of what you changed before each commit. A branch is ready when those and the ARM build pass; one
   that touches PD timing, attach, Hard Reset or storage formats gets its own `gate-quick`. Its 13 steps:
   1. build with `-Werror` on our sources;
   2. section layout and four symbols;
   3. stack budget (worst call depth against the PSP, nested interrupts and the fault handler against the MSP);
   4. map (no `malloc` / `operator new` / `__cxa_` / 64-bit divmod);
   5. hot block inside the zero-wait flash window;
   6. the image boots in a CPU emulator (`tools/boot_emu.py`, `make boot-emu`): the host tests never run the ARM image;
   7. command ids;
   8. the plain string literal guard;
   9. doc links;
   10. quirk guards (`docs/features/CHARGER_QUIRKS.md` Guard cells, every test function runs);
   11. the C++ and Python host tests, with UBSan on the logic;
   12. the web tests;
   13. the size step (image free, deltas against the branch's last passing gate and HEAD~1's snapshot, `tools/size_baseline.txt` as the release reference).

   `make gate` adds the clang ASan/UBSan pass, the selftest and `K2_WEBUSB=0` images and the wide
   test sweeps ([TESTING.md](TESTING.md#the-two-gates)).

   Text growth over 1024 B since the last passing gate is a WARNING: explain it in the commit body. `make K2_NET=1 gate` /
   `make K2_SPECROWS=1 gate` add that firmware variant's build.
6b. **Commit messages.** Header `<type>(<scope>): <summary>`, at most 72 characters, imperative. Body: Summary (what
   changed), Rationale (the problem, what was measured or seen on the wire, why this change), Key Changes (register
   names, bits and formulas where they matter). Trailer: a `Co-Authored-By:` line naming the model that wrote the
   change, when one did. Stage with explicit `git add <paths>`.
6a. **Text literals are packed.** Every text literal of 5 or more characters in `src/` and `include/k2/` is `K2_P("...")`
   (`include/k2/core/strpack.hpp`, about 46 % smaller in flash, tables included). Sinks decode: `gfx_text` and the fit/width helpers,
   `StrBuf::put`, `StrBuf::fmt<"...">` (two or more pieces of one text: one call, checked at compile time), `fmt`, `K2_TPUT`, K2LOG `%s` arguments, shell output, remote wire text, `strpack::for_chars` copiers.
   A value's text is `strpack::names<"?", strpack::Of<E::A, "...">, ...>(e)`, an indexed list `strpack::texts<"...", ...>`: no switch of
   returns, no pointer array. `K2_R("...")` passes a literal to a function that takes a `strpack::detail::Ref` (`put`, `scratch::Lease`, a `%s` of
   `fmt<>`). Python tools and tests that read such a table from the source go through `tools/cxx_names.py`.
   Code that reads the bytes itself (`.size()`, `[i]`, `strlen`, `memcpy`, compares) decodes first
   (`strpack::unpack`) or keeps the literal plain with `// k2-plain: <reason>` (hot paths, typed-word compares, char-array
   initialisers). Gate step 8 (`tools/check_strings.py`) fails on any other plain literal; file-level exceptions live in
   `tools/check_strings_allow.txt` with a reason. Host tests abort with "strpack misuse" when a packed string is sliced,
   copied raw or reaches a raw seam.
7. **Hardware validation only via `make smoke`.** It is gate plus `tools/hw_smoke.py` (auto-DFU flash, ping and git hash,
   log capture, state check, every page screenshot, harmless remote exercise). Do not hand-roll flash/probe loops overnight.
8. **One owner of the K2.** Every host tool takes an exclusive lock (`tools/k2_lock.py`, flock on `/tmp/k2-device.lock`,
   wait `K2_LOCK_WAIT` s, default 120) in the shared `LinuxHidTransport` open path; `flash --auto-dfu` and
   `hw_smoke.py` hold it across the whole flash and re-enumeration. Never open the HID device by another route.
9. **Hardware safety.** Unattended runs never send a trigger (fc / pd request), Identify, DFU-failure path or fault test,
   and never do anything that changes VBUS. Smoke is read-only plus page navigation. Triggers, HV tests and flash writes
   outside the app region (e-marker library) need a human at the device and an explicit request.
